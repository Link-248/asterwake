"""Scalar Maxwell VADD and VABSDIFF, checked at the fragment output."""
import itertools
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_indexed_interp as fixture
from spv_mesh_run import ext1, float_bits, r32

LANES = (*range(7), *range(8, 15))
INPUTS = [(0x807f8021, 0x6ac5abed, 0x4687d561), (0x7fee4567, 0x4f273105, 0xaa440127),
          (0xffffffff, 0xffffffff, 0xffffffff), (0x80000000, 0xffffffff, 0x7fffffff),
          (0xffffffff, 0x80000000, 0x80000000), (0x7fffffff, 1, 0xffffffff),
          (0x80000000, 0x80000000, 0x80000000), (0xffffffff, 1, 0),
          (0x7f, 1, 0x87654321), (0x7fff, 1, 0x87654321), (0, 0, 0x12345678)]
MASK = 0xffffffff


def pixel(diff, a, b, op, signed, sat, imm=None, neg=0, cc=False):
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    operand = (1 << 50 | (b & 7) << 28 | 5 << 20) if imm is None else imm << 20
    word = ((0x54 if diff else 0x20 | neg) << 56 | sat << 55 | signed << 54 | op << 51 |
            (b >> 3) << 49 | (a >> 3) << 48 | cc << 47 | 6 << 39 | (a & 7) << 36 |
            operand | 7 << 16 | 4 << 8)
    mov = fixture.maxwell_mov_c
    return bytes(header) + fixture.maxwell_pack([
        mov(4, 3, 0), mov(5, 3, 1), mov(6, 3, 2), word, 0xe30000000007000f])


def expected(words, diff, a, b, op, signed, sat, imm=None):
    def lane(word, n):
        data = word.to_bytes(4, 'little')
        i = n % 8
        part = data[i:i+1] if i < 4 else data[(i-4)*2:(i-3)*2] if i < 6 else data
        return int.from_bytes(part, 'little', signed=n >= 8)

    x, y, c = words
    x = lane(x, a)
    y = lane(y, b) if imm is None else int.from_bytes(imm.to_bytes(2, 'little'), 'little', signed=b >= 8)
    value = abs(x - y) if diff else x + y
    bits = 16 if op < 2 else 8 if op < 4 else 32
    if sat:
        bound = 1 << (bits - signed)
        value = min(bound - 1, max(-bound if signed else 0, value))
    elif op in (5, 6):
        # PTX passes the low signed 33 bits to the secondary comparison.
        value = (value + (1 << 32)) % (1 << 33) - (1 << 32)
    if op < 4:
        data = bytearray(c.to_bytes(4, 'little'))
        pos = (2, 0, 0, 2)[op]
        data[pos:pos + bits//8] = (value & MASK).to_bytes(4, 'little')[:bits//8]
        return int.from_bytes(data, 'little')
    c = lane(c, 14 if signed else 6)
    return (value + c, min(value, c), max(value, c), value)[op-4] & MASK


def cases(full=False):
    for diff, a, b in itertools.product((False, True), LANES, (*LANES, None, -1)):
        imm = 0x8001 if b is None or b == -1 else None
        if imm is not None:
            b = 0 if b is None else 8
        if full:
            for op, signed, sat in itertools.product(range(8), range(2), range(2)):
                yield diff, a, b, op, signed, sat, imm
        else:
            yield diff, a, b, 4, 0, 0, imm
    if not full:
        for diff, (a, b), op, signed, sat in itertools.product(
                (False, True), ((6, 6), (6, 14), (14, 6), (14, 14), (12, 1)), range(8), range(2), range(2)):
            yield diff, a, b, op, signed, sat


def negative():
    for diff in (False, True):
        yield (diff, 6, 6, 4, 0, 0, None, 0, True), 'condition codes'
        for bad in (7, 15):
            yield (diff, bad, 6, 4, 0, 0), 'lane selector'
            yield (diff, 6, bad, 4, 0, 0), 'lane selector'
            yield (diff, bad, 6, 4, 0, 0, 0xffff), 'lane selector'
    for neg in range(1, 4):
        yield (False, 6, 6, 4, 0, 0, None, neg), 'arithmetic modifier'


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Video(unittest.TestCase):
    def batch(self, items, encode=pixel, reference=expected, inputs=INPUTS, arch=None,
              constants=None, stage_bank=None, uint_output=False, *, precision_loss=None):
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)
            jobs = []
            for i, (case, _) in enumerate(items):
                name = f'k{i}'
                path = p/f'{name}.bin'
                path.write_bytes(encode(*case))
                jobs.append(dict(key=name, stage='ps', code=str(path), tex={}, img={}, attr={},
                                 fout={'0': 'uint'} if uint_output else {}, debug=False, ssbo_align=64))
                if stage_bank is not None:
                    jobs[-1]['stage_bank'] = stage_bank
                if arch:
                    jobs[-1]['arch'] = arch
            (p/'jobs.json').write_text(json.dumps(jobs))
            run = subprocess.run([fixture.XLATE, str(p/'jobs.json'), directory], capture_output=True, text=True)
            for i, (case, reason) in enumerate(items):
                with self.subTest(inputs=case):
                    path = p/f'k{i}.spv'
                    if reason:
                        self.assertFalse(path.exists())
                        detail = reason if arch else f'Video {reason}'
                        self.assertIn(f'[RED] k{i}: NotSupportedException: {detail}', run.stderr)
                        continue
                    self.assertTrue(path.exists(), run.stderr)
                    subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', str(path)], check=True)
                    asm = subprocess.check_output([fixture.DIS, str(path)], text=True)
                    self.assertNotIn('OpCapability Int64', asm)
                    if uint_output:
                        self.assertIn('%_ptr_Output_uint', asm)
                    for words in inputs:
                        data = constants(words, *case) if constants else words
                        self.assertEqual(red_bits(asm, data, precision_loss=precision_loss), reference(words, *case), words)

    def test_secondary_width(self):
        # Both inputs produce exactly 2**32 before optional saturation.
        for diff, b, words in ((False, 6, (MASK, 1, 1)), (True, 14, (MASK, MASK, 1))):
            def reference(_, diff, a, b, op, signed, sat):
                if sat:
                    return 1 if op == 5 else (0x7fffffff if signed else MASK)
                return 0 if op == 5 else 1

            items = [((diff, 6, b, op, signed, sat), None)
                     for op, signed, sat in itertools.product((5, 6), (0, 1), (0, 1))]
            self.batch(items, reference=reference, inputs=[words])

    def test_video(self):
        items = [(case, None) for case in cases()] + list(negative())
        for i in range(0, len(items), 96):
            self.batch(items[i:i+96])


def red_bits(asm, words, *, flush_compare=False, precision_loss=None):
    """Evaluate the straight-line SPIR-V, independent of the selector decoder."""
    def signed(n):
        return n if n < 0x80000000 else n - (1 << 32)

    def finite(bits):
        value, = struct.unpack('<f', bits.to_bytes(4, 'little'))
        assert math.isfinite(value)
        return value

    values = {}
    out = None
    for line in asm.splitlines():
        fields = line.split()
        if fields[:1] == ['OpStore']:
            values[fields[1]] = values[fields[2]]
        if fields[1:2] != ['=']:
            continue
        dest, _, op, *args = fields
        if op == 'OpConstant':
            if args[0] == '%float':
                values[dest] = float_bits(args[1])
            else:
                values[dest] = int(args[1]) & 0xffffffff
        elif op in ('OpConstantTrue', 'OpConstantFalse'):
            values[dest] = op == 'OpConstantTrue'
        elif op == 'OpLogicalNot':
            values[dest] = not values[args[1]]
        elif op == 'OpNot':
            values[dest] = ~values[args[1]] & MASK
        elif op in ('OpSLessThan', 'OpULessThan', 'OpSLessThanEqual', 'OpULessThanEqual',
                    'OpSGreaterThan', 'OpUGreaterThan', 'OpSGreaterThanEqual', 'OpUGreaterThanEqual'):
            x, y = (values[v] for v in args[1:])
            if op.startswith('OpS'):
                x, y = signed(x), signed(y)
            values[dest] = {'LessThan': x < y, 'LessThanEqual': x <= y,
                            'GreaterThan': x > y, 'GreaterThanEqual': x >= y}[op[3:]]
        elif op == 'OpAccessChain':
            if args[0] in ('%_ptr_Output_float', '%_ptr_Output_uint'):
                out = dest
            elif isinstance(words, dict):
                assert len(args) == 5 and values[args[2]] == 0
                offset = 16*values[args[3]] + 4*values[args[4]]
                values[dest] = words[args[1], offset]
            else:
                assert args[1] == '%fp_c3' and all(values[x] == 0 for x in args[2:-1])
                values[dest] = words[values[args[-1]]]
        elif op in ('OpLoad', 'OpBitcast'):
            values[dest] = values[args[1]]
        elif op in ('OpConvertFToS', 'OpConvertFToU'):
            assert args[0] in ('%int', '%uint')
            n = math.trunc(finite(values[args[1]]))
            lo = -(1 << 31) if op == 'OpConvertFToS' else 0
            assert lo <= n <= lo + MASK, (op, n, 'out of range')
            values[dest] = n & MASK
        elif op in ('OpConvertSToF', 'OpConvertUToF'):
            assert args[0] == '%float'
            x = values[args[1]]
            if op == 'OpConvertSToF':
                x = signed(x)
            values[dest] = int.from_bytes(struct.pack('<f', x), 'little')
        elif op in ('OpBitFieldSExtract', 'OpBitFieldUExtract'):
            src, start, count = (values[x] for x in args[1:])
            assert 0 <= start <= 32 and 0 <= count <= 32 - start
            v = (src >> start) & ((1 << count) - 1)
            if op == 'OpBitFieldSExtract' and count and v & (1 << (count - 1)):
                v -= 1 << count
            values[dest] = v & 0xffffffff
        elif op in ('OpSMulExtended', 'OpUMulExtended'):
            x, y = (values[v] for v in args[1:])
            if op == 'OpSMulExtended':
                x, y = signed(x), signed(y)
            product = x * y
            values[dest] = product & MASK, (product >> 32) & MASK
        elif op == 'OpIsNan':
            values[dest] = (values[args[1]] & 0x7fffffff) > 0x7f800000
        elif op == 'OpFNegate':
            values[dest] = values[args[1]] ^ 0x80000000
        elif op.startswith(('OpFOrd', 'OpFUnord')):
            def decode(bits):
                if flush_compare and bits & 0x7fffffff < 0x00800000:
                    bits &= 0x80000000
                return struct.unpack('<f', bits.to_bytes(4, 'little'))[0]

            x, y = (decode(values[v]) for v in args[1:])
            if math.isnan(x) or math.isnan(y):
                values[dest] = op.startswith('OpFUnord')
            else:
                suffix = op.removeprefix('OpFOrd').removeprefix('OpFUnord')
                values[dest] = {'Equal': x == y, 'NotEqual': x != y, 'LessThan': x < y,
                                'GreaterThan': x > y, 'LessThanEqual': x <= y,
                                'GreaterThanEqual': x >= y}[suffix]
        elif op == 'OpCompositeConstruct':
            assert args[0] == '%v2float' and len(args) == 3
            values[dest] = tuple(values[v] for v in args[1:])
        elif op == 'OpCompositeExtract':
            pair = values[args[1]]
            assert isinstance(pair, tuple) and len(args) == 3 and args[2] in ('0', '1')
            values[dest] = pair[int(args[2])]
        elif op in ('OpFAdd', 'OpFMul'):
            x, y = (struct.unpack('<f', values[v].to_bytes(4, 'little'))[0] for v in args[1:])
            values[dest] = r32(x + y if op == 'OpFAdd' else x * y)
        elif op == 'OpBitReverse':
            values[dest] = int(f'{values[args[1]]:032b}'[::-1], 2)
        elif op == 'OpBitFieldInsert':
            base, val, offset, count = (values[x] for x in args[1:])
            assert 0 <= offset <= 32 and 0 <= count <= 32 - offset
            mask = ((1 << count) - 1) << offset
            values[dest] = (base & ~mask) | ((val << offset) & mask)
        elif op == 'OpSelect':
            values[dest] = values[args[2] if values[args[1]] else args[3]]
        elif op == 'OpSNegate':
            values[dest] = -values[args[1]] & MASK
        elif op == 'OpExtInst':
            mode = args[2]
            if mode == 'PackHalf2x16':
                assert args[0] == '%uint'
                halves = (finite(v) for v in values[args[3]])
                if precision_loss == 'pack':
                    # Model truncating normal half packs near integer boundaries.
                    halves = (finite(v & ~0x1fff) for v in values[args[3]])
                values[dest] = int.from_bytes(struct.pack('<ee', *halves), 'little')
                continue
            if mode == 'UnpackHalf2x16':
                assert args[0] == '%v2float'
                halves = struct.unpack('<ee', values[args[3]].to_bytes(4, 'little'))
                values[dest] = tuple(int.from_bytes(struct.pack('<f', x), 'little') for x in halves)
                continue
            if mode == 'FAbs':
                values[dest] = values[args[3]] & 0x7fffffff
                if precision_loss == 'single' and values[dest] < 0x00800000:
                    values[dest] = 0
                continue
            if mode in ('FindILsb', 'FindSMsb', 'FindUMsb'):
                x = values[args[3]]
                if mode == 'FindILsb':
                    x &= -x
                elif mode == 'FindSMsb' and x >> 31:
                    x ^= MASK
                values[dest] = (x.bit_length() - 1) & MASK
                continue
            if mode in ('RoundEven', 'Floor', 'Ceil', 'Trunc', 'FMax'):
                assert args[0] == '%float'
                x, *rest = (finite(values[v]) for v in args[3:])
                if precision_loss == 'half' and mode in ('Floor', 'Ceil') and abs(x) < 2**-14:
                    x = 0
                if mode == 'FMax':
                    result = max(x, rest[0])
                else:
                    result = {'RoundEven': round, 'Floor': math.floor, 'Ceil': math.ceil, 'Trunc': math.trunc}[mode](x)
                values[dest] = int.from_bytes(struct.pack('<f', result), 'little')
                continue
            if mode in ('Fma', 'FClamp'):   # the chain makes FClamp NaN-exact (spv_caps.py precise_minmax)
                values[dest] = ext1(mode, [values[v] for v in args[3:]])
                continue
            if mode == 'SAbs':
                values[dest] = abs(signed(values[args[3]]))
                continue
            if mode in ('SClamp', 'UClamp'):
                x, lo, hi = (values[v] for v in args[3:])
                if mode == 'SClamp':
                    x, lo, hi = signed(x), signed(lo), signed(hi)
                assert lo <= hi
                values[dest] = (lo if x < lo else hi if x > hi else x) & MASK
                continue
            assert mode in ('UMin', 'UMax', 'SMin', 'SMax')
            x, y = (values[v] for v in args[3:])
            if mode.startswith('S'):
                x, y = signed(x), signed(y)
            values[dest] = (min if mode.endswith('Min') else max)(x, y) & MASK
        elif op in ('OpIAdd', 'OpIMul', 'OpISub', 'OpBitwiseAnd', 'OpLogicalAnd', 'OpLogicalOr',
                    'OpShiftLeftLogical', 'OpShiftRightArithmetic', 'OpShiftRightLogical', 'OpINotEqual',
                    'OpBitwiseXor', 'OpBitwiseOr', 'OpLogicalNotEqual', 'OpIEqual'):
            x, y = (values[v] for v in args[1:])
            if op.startswith('OpShift'):
                assert 0 <= y < 32
            match op:
                case 'OpShiftLeftLogical': r = x << y
                case 'OpIAdd': r = x + y
                case 'OpIMul': r = x * y
                case 'OpISub': r = x - y
                case 'OpBitwiseAnd' | 'OpLogicalAnd': r = x & y
                case 'OpLogicalOr' | 'OpBitwiseOr': r = x | y
                case 'OpBitwiseXor': r = x ^ y
                case 'OpShiftRightArithmetic': r = signed(x) >> y
                case 'OpShiftRightLogical': r = x >> y
                case 'OpINotEqual' | 'OpLogicalNotEqual': r = x != y
                case 'OpIEqual': r = x == y
            values[dest] = r & MASK
    return values[out]


if __name__ == "__main__":
    unittest.main()
