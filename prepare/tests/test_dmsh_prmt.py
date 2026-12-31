"""PRMT pixel output from each source arrangement and byte selection mode."""
import struct
import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_indexed_interp as fixture


def pixel(form, mode, imm=0xf180):
    # c[3][0], c[3][1] are the two input words. c[3][2] is a dynamic selector.
    header = bytearray(0x50 if form.startswith('M') else 0x80)
    struct.pack_into('<I', header, 0, 2 | ((3 if form.startswith('M') else 4) << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    if form.startswith('M'):
        mov = fixture.maxwell_mov_c
        opcode = {
            'MR': 0x5bc0000000000000 | (6 << 20) | (5 << 39),
            'MI': 0x36c0000000000000 | (imm << 20) | (5 << 39),
            'MC': 0x4bc0000000000000 | (3 << 34) | (2 << 20) | (5 << 39),
            'MRc': 0x53c0000000000000 | (3 << 34) | (1 << 20) | (6 << 39),
        }[form]
        return bytes(header) + fixture.maxwell_pack([
            mov(4, 3, 0), mov(5, 3, 1), mov(6, 3, 2),
            opcode | (mode << 48) | (7 << 16) | (4 << 8), 0xe30000000007000f])
    inst = fixture.ampere_inst
    code = [inst(0xab9, rd=4+i, fields=((38, 16, 4*i), (54, 5, 3), (73, 3, 4))) for i in range(3)]
    uniform = form.startswith('U')
    if not uniform:
        code += [inst(0xc02, rd=i, fields=((32, 6, i),)) for i in range(4, 7)]
    immediate = form.endswith('I')
    opcode = (0x816 if immediate else 0x216) | (0x80 if uniform else 0)
    code.append(inst(opcode, rd=0, ra=4, fields=((32, 32, imm if immediate else 6), (64, 8, 5), (72, 3, mode))))
    if uniform:
        code.append(inst(0xc02, rd=0, fields=((32, 6, 0),)))
    code.append(inst(0x94d, fields=((87, 3, 7),)))
    return bytes(header) + b''.join(code)


def red_bits(text, words):
    """Evaluate the straight-line integer operations between c[3] and the red output."""
    values = {}
    red = None
    started = False
    for line in text.splitlines():
        tok = line.split()
        if 'OpConstant' in tok:
            values[tok[0]] = int(tok[4]) & 0xffffffff
        if 'OpLabel' in tok:
            started = True
        if not started or 'OpLabel' in tok or 'OpVariable' in tok:
            continue
        if tok[0] == 'OpStore':
            values[tok[1]] = values[tok[2]]
            continue
        if tok[0] == 'OpReturn':
            return values[red]
        dest, _, op, kind, *args = tok
        if op == 'OpAccessChain':
            if kind == '%_ptr_Output_float':
                red = dest
            else:
                assert args[0] == '%fp_c3' and all(values[x] == 0 for x in args[1:-1])
                values[dest] = words[values[args[-1]]]
            continue
        if op == 'OpExtInst':
            op, args = args[1], args[2:]
        a, b, c = ([values[x] for x in args] + [None, None])[:3]
        match op:
            case 'OpLoad' | 'OpBitcast': v = a
            case 'OpBitFieldUExtract':
                assert b + c <= 32
                v = (a >> b) & ((1 << c) - 1)
            case 'OpShiftLeftLogical':
                assert b < 32
                v = a << b
            case 'OpShiftRightArithmetic':
                assert b < 32
                v = (a - ((a >> 31) << 32)) >> b
            case 'OpBitwiseAnd': v = a & b
            case 'OpBitwiseOr': v = a | b
            case 'OpINotEqual': v = a != b
            case 'OpSelect': v = b if a else c
            case 'OpIAdd': v = a + b
            case 'OpISub': v = a - b
            case 'OpIMul': v = a * b
            case 'UMax': v = max(a, b)
            case 'UMin': v = min(a, b)
            case _: raise AssertionError(line)
        values[dest] = v & 0xffffffff
    raise AssertionError('missing return')


# PTX prmt.b32 selectors, highest destination byte first.
MODES = (
    (),
    (0x3210, 0x4321, 0x5432, 0x6543),
    (0x5670, 0x6701, 0x7012, 0x0123),
    (0, 0x1111, 0x2222, 0x3333),
    (0x3210, 0x3211, 0x3222, 0x3333),
    (0, 0x1110, 0x2210, 0x3210),
    (0x1010, 0x3232, 0x1010, 0x3232),
)


def expected(a, b, selector, mode):
    control = MODES[mode][selector & 3] if mode else selector
    data = struct.pack('<II', a, b)
    result = bytearray()
    for i in range(4):
        index = (control >> (4*i)) & 15
        value = data[index & 7]
        result.append(255 * (value >> 7) if index >= 8 else value)
    return int.from_bytes(result, 'little')


@unittest.skipUnless(fixture.XLATE and fixture.DIS and fixture.VAL, 'requires DMSH_TEST_XLATE and SPIRV-Tools')
class Permute(unittest.TestCase):
    def check_form(self, form):
        arch = None if form.startswith('M') else 'sm86'
        for mode in range(7):
            with self.subTest(form=form, mode=mode):
                imm = 0xf180 | (mode & 3)
                asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(form, mode, imm), arch)
                for sel in [0x3210, 0x7654, 0xba98, 0xfedc, 0xcafe0001, 0xcafe0002, 0xcafe0003]:
                    for a, b in [(0x8102c304, 0x458627a8), (0x7e9d3cdb, 0xba298857)]:
                        want = expected(a, b, imm if form.endswith('I') else sel, mode)
                        self.assertEqual(red_bits(asm, [a, b, sel]), want, (form, mode, hex(sel)))

    def test_reserved_mode(self):
        for form, mode in [('MR', 7), ('MI', 8), ('AR', 7), ('UR', 7)]:
            arch = None if form.startswith('M') else 'sm86'
            with self.subTest(form=form, mode=mode), self.assertRaisesRegex(AssertionError, f'PRMT mode {mode}'):
                fixture.IndexedFragmentInterpolation.translate(self, pixel(form, mode), arch)

    def test_maxwell(self):
        for form in ('MR', 'MI', 'MC', 'MRc'):
            self.check_form(form)

    def test_ampere(self):
        for form in ('AR', 'AI', 'UR', 'UI'):
            self.check_form(form)


if __name__ == '__main__':
    unittest.main()
