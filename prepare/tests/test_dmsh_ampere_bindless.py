"""A bindless constant handle limits every word, even when adjacent data exists."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_indexed_interp as fixture


def pixel_header(pair=False):
    header = bytearray(0x80)
    struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 3 if pair else 1)
    return bytes(header)


def pixel(kind, offset, size=4, *, ur=4, high=False, indexed=False, deferred=False, pair=False):
    inst = fixture.ampere_inst
    code = []
    if ur != 63:
        code.append(inst(0xab9, rd=ur, fields=((38, 16, 0), (54, 5, 3), (73, 3, 5))))
    fields = ((38, 16, offset), (91, 1, 1))
    if kind == 'mov':
        code.append(inst(0xa02, rd=0, fields=fields + ((32, 6, ur), (72, 4, 15))))
    elif kind == 'uldc':
        code.append(inst(0xab9, rd=8, ra=ur, fields=fields + ((73, 3, size),)))
        code.append(inst(0xc02, rd=0, fields=((32, 6, 8 + high),)))
    else:
        if indexed:
            code.append(inst(0xa02, rd=6, fields=((38, 16, 8), (54, 5, 3), (72, 4, 15))))
        code.append(inst(0x582, rd=0, ra=ur, fields=fields + ((64, 8, 6 if indexed else 255), (73, 3, size))))
        if high:
            code.append(inst(0x202, rd=0, fields=((32, 8, 1), (72, 4, 15))))
    if pair and kind == 'uldc':
        code.append(inst(0xc02, rd=1, fields=((32, 6, 9),)))
    code.append(inst(0x94d, fields=((87, 3, 7),)))
    if deferred:
        i = 1 + int(indexed)
        code[i] = (int.from_bytes(code[i], 'little') & ~(7 << 110)).to_bytes(16, 'little')
        code[i+1] = (int.from_bytes(code[i+1], 'little') | 1 << 116).to_bytes(16, 'little')
    return pixel_header(pair) + b''.join(code)


def dot_pixel(offset, sa, sb, *, ur=4, d=4, a=4, c=6, flip=0):
    inst = fixture.ampere_inst
    code = []
    if ur != 63:
        code.append(inst(0xab9, rd=ur, fields=((54, 5, 3), (73, 3, 5))))
    for i, reg in enumerate((a, c)):
        if reg != 255 and (i == 0 or reg != a):
            code.append(inst(0xa02, rd=reg, fields=((38, 16, 8 + i * 4), (54, 5, 3), (72, 4, 15))))
    dot = inst(0xa26, rd=d, ra=a, fields=((32, 6, ur), (38, 16, offset), (64, 8, c),
                                          (73, 1, sa), (74, 1, sb), (91, 1, 1)))
    code.append((int.from_bytes(dot, 'little') ^ flip).to_bytes(16, 'little'))
    if d:
        code.append(inst(0x202, rd=0, fields=((32, 8, d), (72, 4, 15))))
    code.append(inst(0x94d, fields=((87, 3, 7),)))
    return pixel_header() + b''.join(code)


def translate(*args, **kwargs):
    return fixture.IndexedFragmentInterpolation.translate(
        unittest.TestCase(), pixel(*args, **kwargs), 'sm86')


def contents(offset):
    return 0x8fabcdef if offset & 4 else 0x98765432


def evaluate(asm, base, length, index=0, *, accumulator=0, word=None):
    # Interpret just the generated fragment entry. The existing raw-load helper
    # is the boundary. A read past the handle's size is made and its word dropped:
    # a synthetic nonzero adjacent word detects one that is kept, and only the
    # reads inside the handle are returned.
    mask = 0xffffffff
    handle = (base >> 4) | (length >> 4) << 45
    uniform = [handle & mask, handle >> 32, index & mask, accumulator]
    value, calls = evaluate_fragment(asm, uniform, base, word)
    return value, [k for k in calls if 0 <= k - base < length]


def evaluate_fragment(asm, uniform, base=None, word=None):
    mask = 0xffffffff
    values = {}
    memory = {}
    calls = []
    outputs = []
    skip = current = previous = None
    for line in asm.split('OpFunctionEnd')[0].splitlines():
        t = line.split()
        if not t:
            continue
        dest = None
        if t[0].startswith('%'):
            dest = t[0]
            t = t[2:]
        op = t[0]
        if op == 'OpLabel' and skip == dest:
            skip = None
        if skip:
            continue
        if op == 'OpLabel':
            previous, current = current, dest
        elif op == 'OpPhi':
            inputs = dict(zip(t[3::2], t[2::2]))
            values[dest] = values[inputs[previous]]
        elif op == 'OpConstant' and t[1] in ('%int', '%uint'):
            values[dest] = int(t[2]) & mask
        elif op == 'OpConstant' and t[1] == '%float':
            # Preserve all bits of a folded output, including a NaN payload.
            literal = t[2]
            if literal.endswith('p+128'):
                significand = literal.lstrip('-').split('p')[0]
                fraction = int((float.fromhex(significand) - 1) * (1 << 23))
                values[dest] = (int(literal.startswith('-')) << 31) | 0x7f800000 | fraction
            else:
                value = float.fromhex(literal) if '0x' in literal else float(literal)
                values[dest] = struct.unpack('<I', struct.pack('<f', value))[0]
        elif op == 'OpAccessChain':
            if t[1] == '%_ptr_Uniform_float':
                assert t[2] == '%fp_c3' and values[t[4]] == 0
                memory[dest] = uniform[values[t[5]]]
            else:
                assert t[1] == '%_ptr_Output_float'
                assert values[t[3]] == len(outputs)
                outputs.append(dest)
        elif op == 'OpLoad':
            values[dest] = memory[t[2]]
        elif op == 'OpStore':
            memory[t[1]] = values[t[2]]
        elif op == 'OpFunctionCall':
            assert base is not None and len(t) == 5 and 'OpConvertUToPtr' in asm
            lo, hi = (memory[k] if k in memory else values[k] for k in t[3:])
            calls.append(lo | (hi << 32))
            values[dest] = contents(calls[-1] - base) if word is None else word
        elif op in ('OpConstantFalse', 'OpConstantTrue'):
            values[dest] = op == 'OpConstantTrue'
        elif op == 'OpLogicalNot':
            values[dest] = not values[t[2]]
        elif op == 'OpBranchConditional':
            skip = t[2] if values[t[1]] else t[3]
        elif op == 'OpBranch':
            skip = t[1]
        elif op == 'OpBitcast':
            values[dest] = values[t[2]]
        elif op == 'OpExtInst' and t[3] == 'UMin':
            values[dest] = min(values[t[4]], values[t[5]])
        elif op == 'OpExtInst' and t[3] == 'SAbs':
            v = values[t[4]]
            values[dest] = abs(v - (1 << 32) if v >= 1 << 31 else v)
        elif op == 'OpSNegate':
            values[dest] = -values[t[2]] & mask
        elif op == 'OpNot':
            values[dest] = ~values[t[2]] & mask
        elif op == 'OpSelect':
            values[dest] = values[t[3] if values[t[2]] else t[4]]
        elif op in ('OpBitFieldSExtract', 'OpBitFieldUExtract'):
            word, shift, width = (values[k] for k in t[2:])
            value = (word >> shift) & ((1 << width) - 1)
            if op == 'OpBitFieldSExtract' and value >> (width - 1):
                value -= 1 << width
            values[dest] = value & mask
        elif op in ('OpIAdd', 'OpIMul', 'OpShiftLeftLogical', 'OpShiftRightLogical', 'OpULessThan',
                    'OpBitwiseAnd', 'OpBitwiseOr', 'OpUGreaterThan', 'OpUGreaterThanEqual',
                    'OpLogicalOr', 'OpIEqual', 'OpINotEqual', 'OpSLessThan', 'OpLogicalAnd',
                    'OpLogicalNotEqual', 'OpBitwiseXor', 'OpISub', 'OpShiftRightArithmetic'):
            a, b = (values[k] for k in t[2:])
            if op.startswith('OpShift'):
                assert b < 32, (op, b)
            if op == 'OpISub':
                value = a - b
            elif op == 'OpShiftRightArithmetic':
                value = ((a ^ 0x80000000) - 0x80000000) >> b
            elif op == 'OpIAdd':
                value = a + b
            elif op == 'OpIMul':
                value = a * b
            elif op == 'OpShiftLeftLogical':
                value = a << b
            elif op == 'OpShiftRightLogical':
                value = a >> b
            elif op == 'OpULessThan':
                value = a < b
            elif op == 'OpUGreaterThan':
                value = a > b
            elif op == 'OpUGreaterThanEqual':
                value = a >= b
            elif op == 'OpIEqual':
                value = a == b
            elif op == 'OpSLessThan':
                value = (a ^ 0x80000000) < (b ^ 0x80000000)
            elif op in ('OpINotEqual', 'OpLogicalNotEqual'):
                value = a != b
            elif op == 'OpBitwiseXor':
                value = a ^ b
            elif op in ('OpBitwiseAnd', 'OpLogicalAnd'):
                value = a & b
            else:
                value = a | b
            values[dest] = value & mask
        elif op == 'OpReturn':
            result = tuple(memory[k] for k in outputs)
            return (result[0] if len(result) == 1 else result), calls
    raise AssertionError('no fragment return')


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires translator and shader tools')
class BindlessConstants(unittest.TestCase):
    def test_dot_encoding(self):
        # IDP.4A.S8.U8 R4, R4, cx[UR4][12], R6.
        hi, lo = (0x000fea0008000206, 0x0000030404047a26)
        self.assertEqual(dot_pixel(12, True, False)[-48:-32], struct.pack('<QQ', lo, hi))

    def test_dot(self):
        base = 0x1abcdfffffff0
        for sa, sb in ((False, False), (False, True), (True, False), (True, True)):
            for offset, ur, d, c in ((0, 0, 0, 6), (12, 4, 4, 6), (16, 6, 6, 6),
                                     (0x8000, 60, 4, 4), (0xfffc, 4, 4, 255),
                                     (0, 62, 0, 6), (0, 63, 0, 6)):
                with self.subTest(sa=sa, sb=sb, offset=offset, ur=ur):
                    code = dot_pixel(offset, sa, sb, ur=ur, d=d, c=c)
                    asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
                    for a, b, acc in ((0xff00807f, 0x7f80ff01, 0xfffffffe),
                                      (0xffffffff, 0xffffffff, 0xfffffffe),
                                      (0x80808080, 0x80808080, 0x7fffffff),
                                      (0x7fc00001, 0xff800000, 0x80000000)):
                        x = struct.unpack('<4b' if sa else '<4B', a.to_bytes(4, 'little'))
                        y = struct.unpack('<4b' if sb else '<4B', b.to_bytes(4, 'little'))
                        add = {4: a, 6: acc, 255: 0}[c]
                        dot = sum(i * j for i, j in zip(x, y))
                        for length in (0, (offset & ~15) or 32, (offset & ~15) + 16, 0x7ffff0):
                            valid = ur < 62 and offset < length
                            want = ((add + dot) & 0xffffffff, [base + offset]) if valid else (add, [])
                            got = evaluate(asm, base, length, a, accumulator=acc, word=b)
                            self.assertEqual(got, want)

    def test_predicated_dot(self):
        def set_predicate(uniform, value):
            zero = 63 if uniform else 255
            return fixture.ampere_inst(0x28c if uniform else 0x20c, ra=zero,
                                       fields=((32, 8, zero), (68, 3, 7), (76, 3, 7 * value),
                                               (84, 3, 7), (87, 3, 7), (91, 1, uniform)))

        # P0 and UP0 disagree. The per-thread guard must skip the entire read.
        base = 0x1abcdfffffff0
        for pred, inv in ((False, False), (False, True), (True, False), (True, True)):
            code = dot_pixel(16, True, False, flip=(7 << 12) | (inv << 15))
            code = code[:-48] + set_predicate(False, pred) + set_predicate(True, not pred) + code[-48:]
            asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
            for length in (16, 32):
                with self.subTest(pred=pred, inv=inv, length=length):
                    got = evaluate(asm, base, length, 0xffffffff, accumulator=9, word=0x01010101)
                    want = (5, [base + 16]) if length == 32 else (9, [])
                    self.assertEqual(got, want if pred != inv else (0xffffffff, []))

    def test_dot_halves(self):
        # .2A: -2 and 3 times the low (1, 2) or, with .H1, the high (4, -1) bytes
        base = 0x1abcdfffffff0
        for high, want in ((0, 9), (1, 0xfffffffa)):
            asm = fixture.IndexedFragmentInterpolation.translate(self, dot_pixel(12, True, True, flip=1 << 76 | high << 77), 'sm86')
            for length in (0, 16):
                self.assertEqual(evaluate(asm, base, length, 0x0003fffe, accumulator=5, word=0xff040201), (want, [base + 12]) if length else (5, []))

    def test_invalid_dot(self):
        for bit in (38, 39, *range(54, 64), 72, 75, *range(77, 105)):
            with self.subTest(bit=bit):
                code = dot_pixel(0, False, False, flip=1 << bit)
                with self.assertRaisesRegex(AssertionError, 'Ampere a26 .*IDP modifier'):
                    fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')

    def test_word_boundary(self):
        for kind in ('mov', 'uldc', 'ldc'):
            for offset in (0, 12, 16, 28, 32):
                asm = translate(kind, offset)
                for base in (0x1234567890, 0x1abcdfffffff0):
                    for length in (0, 16, 32, 48):
                        with self.subTest(kind=kind, offset=offset, base=base, length=length):
                            word = contents(offset)
                            expected = (word, [base + offset]) if offset < length else (0, [])
                            self.assertEqual(evaluate(asm, base, length), expected)

    def test_indexed_encoding(self):
        # LDC R0, cx[UR4][R6 - 4] with a 32-bit destination.
        hi, lo = (0x000fea0008000806, 0x003fff0004007582)
        code = pixel('ldc', -4, indexed=True)
        self.assertEqual(code[-32:-16], struct.pack('<QQ', lo, hi))

    def test_both_words(self):
        base = 0x1abcdfffffff0
        for kind in ('ldc', 'uldc'):
            for deferred in (False, True):
                for offset in (8, 16):
                    asm = translate(kind, offset, 5, ur=8, pair=True, deferred=deferred)
                    with self.subTest(kind=kind, offset=offset, deferred=deferred):
                        self.assertEqual(evaluate(asm, base, 32),
                                         ((0x98765432, 0x8fabcdef), [base + offset, base + offset + 4]))
                        self.assertEqual(evaluate(asm, base, 0), ((0, 0), []))

    def test_pair_alias_and_deferred_writes(self):
        base = 0x1abcdfffffff0
        for ur in (4, 8):
            for deferred in (False, True):
                for offset in (8, 16):
                    asm = translate('uldc', offset, 5, ur=ur, high=True, deferred=deferred)
                    with self.subTest(ur=ur, offset=offset, deferred=deferred):
                        value, calls = evaluate(asm, base, 32)
                        self.assertEqual(calls[-1], base + offset + 4)
                        self.assertEqual(value, contents(offset + 4))
                        self.assertEqual(evaluate(asm, base, offset if offset == 16 else 0), (0, []))

    def test_indexed_word(self):
        base = 0x1abcdfffffff0
        for offset in (-32768, -4, 0, 32764):
            asm = translate('ldc', offset, indexed=True)
            for length in (0, 16, 32, 0x400000, 0x7ffff0):
                for index in (0, 4, 16, 0x80000000, 0xffffffff, length-4-offset, length-offset):
                    with self.subTest(index=index, offset=offset, length=length):
                        addr = (index + offset) & 0xfffffffc
                        word = contents(addr)
                        expected = (word, [base + addr]) if addr < length else (0, [])
                        self.assertEqual(evaluate(asm, base, length, index), expected)

    def test_subwords(self):
        base = 0x1234567890
        for kind in ('uldc', 'ldc'):
            for size, offset, want in ((0, 15, 0x8f), (1, 15, 0xffffff8f),
                                      (2, 14, 0x8fab), (3, 14, 0xffff8fab)):
                indexed = kind == 'ldc'
                asm = translate(kind, offset, size, indexed=indexed)
                with self.subTest(kind=kind, size=size):
                    self.assertEqual(evaluate(asm, base, 16), (want, [base + 12]))
                    self.assertEqual(evaluate(asm, base, 0), (0, []))
                    outside = translate(kind, offset + 4, size, indexed=indexed)
                    self.assertEqual(evaluate(outside, base, 16), (0, []))

    def test_zero_register(self):
        for kind in ('mov', 'ldc', 'uldc'):
            for ur in (62, 63):
                with self.subTest(kind=kind, ur=ur):
                    asm = translate(kind, 0, ur=ur)
                    self.assertEqual(evaluate(asm, 0x1234567890, 16), (0, []))


if __name__ == '__main__':
    unittest.main()
