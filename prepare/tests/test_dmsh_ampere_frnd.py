"""SM86 single precision integral rounding with and without FTZ."""
import math
import struct
import unittest
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_frnd64 as pair

fixture = pair.fixture
SIGN, MIN, ONE, INF = 0x80000000, 0x00800000, 0x3f800000, 0x7f800000


def encode(d, b, mode, ftz, pred=7, *, sm=86):
    if sm != 86 or not 0 <= mode < 4 or not 0 <= pred < 16:
        raise ValueError
    op = pair.encode(d, b, mode) ^ (0x313 ^ 0x307) ^ (1 << 75) ^ (1 << 84)
    return op ^ (7 ^ pred) << 12 | ftz << 80


def pixel(word, active=True):
    inst = fixture.ampere_inst
    d, b, pred = word >> 16 & 255, word >> 32 & 255, word >> 12 & 15
    code = [pair.dp.fragment.pixel_header()]
    if word & 4095 == 0x307 and b != 255:
        code.append(inst(0xa02, rd=b, fields=((54, 5, 3), (72, 4, 15))))
    if pred & 7 != 7:
        code.append(pair.dp.set_predicate(pred & 7, active != bool(pred & 8)))
    code += [word.to_bytes(16, 'little'), inst(0x202, rd=0, fields=((32, 8, d), (72, 4, 15))),
             inst(0x94d, fields=((87, 3, 7),))]
    return b''.join(code)


def expected(bits, mode, ftz):
    sign, mag = bits & SIGN, bits & ~SIGN
    if ftz and mag < MIN:
        return sign
    if not mag or mag >= 0x4b000000:
        return bits
    directed = mode == (1 if sign else 2)
    if mag < ONE:
        return sign | (ONE if directed or mode == 0 and mag > 0x3f000000 else 0)
    step = 1 << (150 - (mag >> 23))
    base = mag & -step
    tail = mag - base
    nearest = tail * 2 > step or tail * 2 == step and base & step
    return sign | (base + step if tail and (directed or mode == 0 and nearest) else base)


def execute(asm, bits, *, host_ftz=False):
    values = {}
    out = target = None
    for line in asm.splitlines():
        f = line.split()
        if target:
            if f != [target, '=', 'OpLabel']:
                continue
            target = None
        if f[:1] == ['OpBranchConditional']:
            target = f[2] if values[f[1]] else f[3]
        elif f[:1] == ['OpBranch']:
            target = f[1]
        if f[:1] == ['OpStore']:
            values[f[1]] = values[f[2]]
        if f[1:2] != ['='] or len(f) < 4:
            continue
        name, _, op, ty, *args = f
        if op == 'OpConstant':
            values[name] = int(args[0]) & 0xffffffff
        elif op in ('OpConstantTrue', 'OpConstantFalse'):
            values[name] = op == 'OpConstantTrue'
        elif op == 'OpLogicalNot':
            values[name] = not values[args[0]]
        elif op == 'OpAccessChain':
            if ty in ('%_ptr_Output_float', '%_ptr_Output_uint'):
                out = name
            else:
                assert args[0] == '%fp_c3' and all(values[a] == 0 for a in args[1:])
                values[name] = bits
        elif op in ('OpLoad', 'OpBitcast', 'OpCopyObject'):
            values[name] = values[args[0]]
        elif op == 'OpExtInst':
            fn = {'RoundEven': round, 'Floor': math.floor, 'Ceil': math.ceil, 'Trunc': math.trunc}[args[1]]
            raw = values[args[2]]
            if host_ftz and raw & ~SIGN < MIN:
                raw &= SIGN
            x = struct.unpack('<f', raw.to_bytes(4, 'little'))[0]
            y = math.copysign(fn(x), x) if math.isfinite(x) else x
            values[name] = int.from_bytes(struct.pack('<f', y), 'little')
        elif op == 'OpSelect':
            values[name] = values[args[1] if values[args[0]] else args[2]]
        elif op == 'OpIAdd':
            values[name] = (values[args[0]] + values[args[1]]) & 0xffffffff
        elif op == 'OpBitwiseXor':
            values[name] = values[args[0]] ^ values[args[1]]
        elif op == 'OpULessThan':
            values[name] = values[args[0]] < values[args[1]]
        elif op != 'OpLabel' and not op.startswith(('OpType', 'OpVariable', 'OpExtInstImport', 'OpFunction')):
            raise AssertionError(line)
    return values[out]


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class IntegralSingle(unittest.TestCase):
    def test_words(self):
        cases = (((20, 27, 1, True, 0), 0x00000000002150000000001b00140307),
                 ((16, 23, 2, False), 0x00000000002090000000001700107307),
                 ((4, (0, 0x18c), 1, False, 1), 0x00000000002050000000630000041b07))
        for args, word in cases:
            self.assertEqual(encode(*args), word | fixture.AMPERE_CTL)
        for sm in (53, 80, 90):
            with self.assertRaises(ValueError):
                encode(4, 4, 1, True, sm=sm)

    def test_inactive_alias(self):
        for mode in (1, 2):
            code = pixel(encode(7, 7, mode, True, 8), active=False)
            asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
            for bits in (1, SIGN | 1, ONE + 1):
                self.assertEqual(execute(asm, bits), bits)

    def test_directed_on_flushing_host(self):
        for mode in (1, 2):
            for ftz in (False, True):
                for source in (8, (3, 0)):
                    with self.subTest(mode=mode, ftz=ftz, source=source):
                        code = pixel(encode(8, source, mode, ftz))
                        asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
                        for mag in (0, 1, 2, 0x400000, MIN-1, MIN, MIN+1, ONE-1, ONE):
                            for val in (mag, mag | SIGN):
                                self.assertEqual(execute(asm, val, host_ftz=True), expected(val, mode, ftz), hex(val))

    def test_round(self):
        for mode in range(4):
            for ftz in (True, False):
                for args in ((20, 27, mode, ftz, 0), (8, 8, mode, ftz), (4, (3, 0), mode, ftz)):
                    with self.subTest(args=args):
                        code = pixel(encode(*args))
                        asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
                        for mag in (0, 1, MIN-1, MIN, MIN+1, 0x3f000000, ONE-1, ONE, 0x40200000, INF):
                            for val in (mag, mag | SIGN):
                                self.assertEqual(execute(asm, val), expected(val, mode, ftz), hex(val))
                        for nan in (0x7f800001, 0xffc01234):
                            self.assertGreater(execute(asm, nan) & ~SIGN, INF)
