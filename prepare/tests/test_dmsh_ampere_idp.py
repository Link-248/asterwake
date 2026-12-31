"""Packed integer dot products from Ampere register, uniform and constant operands."""
from dataclasses import dataclass
import itertools
from pathlib import Path
import re
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_maxwell_video as video

fixture = video.fixture
RZ = fixture.RZ
INPUTS = video.INPUTS + [
    (0x01020304, 0x0a0b0c0d, 0xfffffffe),
    (0x0080ff80, 0xffff0080, 0),
    (0x80008000, 0x12348080, 0x7fffffff),
    (0xffffffff, 0xffffffff, 0xfffffffe),
    (0x80808080, 0x80808080, 0x7fffffff),
    (0xffff8000, 0xffff0000, 7),
] + [(0x80 << (8*i), 0x01020304, 0x12345678) for i in range(4)]


def sample(word, *args):
    hi, lo = word
    return hi << 64 | lo, *args


# SM86 samples with decoded operands, including aliases.
RECORDED = (
    sample((0x00000000000016ff, 0x0000002231317226), 2, True, True, 49, 49, 34, RZ),
    sample((0x0000000000000609, 0x000000170a097226), 4, True, True, 9, 10, 23, 9),
    sample((0x0000000000001012, 0x0000001309097226), 2, False, False, 9, 9, 19, 18),
    sample((0x0000000000000010, 0x0000001b1b107226), 4, False, False, 16, 27, 27, 16),
    sample((0x140000000000100d, 0x0000000a0b097226), 2, False, False, 9, 11, 10, 13),
)


# The sm_86 form with B at c[bank][byte offset].
CONSTANT = (
    sample((0x0000000000000615, 0x00800000142e7a26), 4, True, True, 46, 20, (2, 0), 21),
    sample((0x00000000000006ff, 0x00800000284b7a26), 4, True, True, 75, 40, (2, 0), RZ),
    sample((0x00000000000006ff, 0x008002004c4c7a26), 4, True, True, 76, 76, (2, 8), RZ),
    sample((0x00000000000002ff, 0x0080010037377a26), 4, True, False, 55, 55, (2, 4), RZ),
    sample((0x00000000000002ff, 0x008001002e2e7a26), 4, True, False, 46, 46, (2, 4), RZ),
    sample((0x0000000000000657, 0x008003003c577a26), 4, True, True, 87, 60, (2, 12), 87),
    sample((0x000000000000161b, 0x008009003a1b7a26), 2, True, True, 27, 58, (2, 36), 27),
    sample((0x0400000000001612, 0x0080090033127a26), 2, True, True, 18, 51, (2, 36), 18),
    sample((0x000000000000040f, 0x008000000e237a26), 4, False, True, 35, 14, (2, 0), 15),
    sample((0x0000000000001420, 0x0080090013207a26), 2, False, True, 32, 19, (2, 36), 32),
    sample((0x1000000000001014, 0x0080000006077a26), 2, False, False, 7, 6, (2, 0), 20),
)


def constants(words, ins, n, sa, sb, d, a, b, c, inv=False):
    bank, offset = b
    if bank > 24:
        offset += (bank - 24) * 256
        bank = 24
    data = {('%fp_c3', 0): words[0], ('%fp_c3', 8): words[2]}
    assert (f'%fp_c{bank}', offset) not in data
    data[f'%fp_c{bank}', offset] = words[1]
    return data


@dataclass(frozen=True)
class Uniform:
    index: int


URZ = Uniform(63)


def encode(n, sa, sb, d=0, a=4, b=5, c=6, inv=False):
    if isinstance(b, Uniform):
        source = 0xc26 | b.index << 32 | 1 << 91
    elif isinstance(b, tuple):
        source = 0xa26 | b[0] << 54 | b[1] << 38
    else:
        source = 0x226 | b << 32
    ins = (source | 7 << 12 | inv << 15 | d << 16 | a << 24 | c << 64 |
           sa << 73 | sb << 74 | (n == 2) << 76)
    return ins, n, sa, sb, d, a, b, c, inv


def pixel(ins, n, sa, sb, d, a, b, c, inv=False):
    header = bytearray(0x80)
    struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    inst = fixture.ampere_inst
    code = []
    for i, reg in enumerate((a, b, c)):
        if isinstance(reg, int) and reg != RZ and reg not in (a, b, c)[:i]:
            code.append(inst(0xab9, rd=4+i, fields=((38, 16, 4*i), (54, 5, 3), (73, 3, 4))))
            code.append(inst(0xc02, rd=reg, fields=((32, 6, 4+i),)))
    # Populate B last. The GPR setup above uses UR4 and UR6 as scratch.
    if isinstance(b, Uniform) and b != URZ:
        code.append(inst(0xab9, rd=b.index, fields=((38, 16, 4), (54, 5, 3), (73, 3, 4))))
    code.append((ins | fixture.AMPERE_CTL).to_bytes(16, 'little'))
    if d:
        code.append(inst(0x202, rd=0, fields=((32, 8, d), (72, 4, 15))))
    code.append(inst(0x94d, fields=((87, 3, 7),)))
    return bytes(header) + b''.join(code)


def expected(words, ins, n, sa, sb, d, a, b, c, inv=False):
    registers = {RZ: 0, URZ: 0}
    for r, w in zip((a, b, c), words):
        registers.setdefault(r, w)
    if inv or d == RZ:
        return registers[d]

    def lanes(reg, count, signed):
        fmt = 'b' if count == 4 else 'h'
        return struct.unpack('<' + str(count) + (fmt if signed else fmt.upper()), registers[reg].to_bytes(4, 'little'))

    dot = sum(x*y for x, y in zip(lanes(a, n, sa), lanes(b, 4, sb)))
    return (registers[c] + dot) & video.MASK


def negative():
    word, *args = encode(4, False, False)
    for bit in (*range(40, 64), 72, 75, *range(77, 105)):
        yield (word | (1 << bit), *args), 'Ampere 226 at 0x60: IDP modifier'
    for form in (0, 2, 3, 7):
        opcode = form << 9 | 0x26
        yield ((word & ~0xfff) | opcode, *args), f'Ampere instruction {opcode:03x} at '


def invalid_constant():
    word, *args = encode(4, False, False, b=(2, 0))
    prefix = 'Ampere a26 at 0x40: '
    for bit in (*range(32, 38), *range(59, 64), 72, 75, *range(77, 105)):
        yield (word | (1 << bit), *args), prefix + 'IDP modifier'
    for offset in (1, 2, 3, 0xffff):
        yield encode(2, False, True, b=(2, offset)), prefix + 'unaligned constant buffer operand'
    yield encode(4, True, False, b=(28, 0)), prefix + 'constant bank c[28]'
    yield encode(4, True, True, b=(29, 256)), prefix + 'stage buffer bank c[29]'


def invalid_uniform():
    word, *args = encode(4, False, False, b=Uniform(5))
    for bit in (*range(38, 64), 72, 75, *range(77, 105)):
        # Bit 91 must be present. Other bits here must be clear.
        yield (word ^ (1 << bit), *args), 'Ampere c26 at 0x50: IDP modifier'


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Dot(unittest.TestCase):
    def test_idp(self):
        items = [(case, None) for case in RECORDED]
        for n, sa, sb in itertools.product((2, 4), (False, True), (False, True)):
            for d, a, b, c, inv in ((0, 4, 5, 6, False), (4, 4, 5, 6, False),
                                     (5, 4, 5, RZ, False), (6, 4, 5, 6, True)):
                items.append((encode(n, sa, sb, d, a, b, c, inv), None))
        video.Video.batch(self, items, pixel, expected, INPUTS, 'sm86')

    def test_constant(self):
        items = [(case, None) for case in CONSTANT]
        for n, sa, sb in itertools.product((2, 4), (False, True), (False, True)):
            for d, b, c in ((0, (7, 0xfffc), 6), (4, (3, 4), RZ),
                            (6, (2, 0x8000), 6), (0, (29, 0xfc), 4)):
                items.append((encode(n, sa, sb, d, 4, b, c), None))
        video.Video.batch(self, items, pixel, expected, INPUTS, 'sm86', constants, stage_bank=29)

    def test_uniform(self):
        # Fixed vector from the byte dot product and ALU field definitions.
        # IDP.4A.S8.S8 R4, R4, UR4, R6.
        items = [(sample((0x0000000008000606, 0x0000000404047c26), 4, True, True, 4, 4, Uniform(4), 6), None)]
        for sa, sb in itertools.product((False, True), repeat=2):
            for d, a, b, c in ((0, 4, 0, 6), (4, 4, 4, RZ), (6, 4, 6, 6),
                               (0, 4, 62, 4), (0, 63, 63, 6)):
                items.append((encode(4, sa, sb, d, a, Uniform(b), c), None))
        video.Video.batch(self, items, pixel, expected, INPUTS, 'sm86')

    def test_invalid_uniform(self):
        video.Video.batch(self, list(invalid_uniform()), pixel, expected, INPUTS, 'sm86')

    def test_invalid_constant(self):
        video.Video.batch(self, list(invalid_constant()), pixel, expected, INPUTS, 'sm86', constants, stage_bank=29)

    def test_indexed_bank(self):
        # IDP writes RZ. Only LDC.IS can make the bank named by IDP live.
        inst = fixture.ampere_inst
        ldc = inst(0xb82, rd=0, ra=4, fields=((73, 3, 4), (78, 2, 2)))
        for b, bank in (((7, 8), 7), (5, None), (Uniform(7), None)):
            code = pixel(*encode(4, True, True, RZ, 4, b, 6))
            code = code[:-32] + ldc + code[-16:]
            asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
            banks = re.findall(r'OpAccessChain \S+ %fp_c(\d+) %int_0 %\d+ %\d+', asm)
            self.assertIn('1', banks)
            self.assertEqual('7' in banks, bank == 7)

    def test_unsupported(self):
        video.Video.batch(self, list(negative()), pixel, expected, INPUTS, 'sm86')


if __name__ == '__main__':
    unittest.main()
