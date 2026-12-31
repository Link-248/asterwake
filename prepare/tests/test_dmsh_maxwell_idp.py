"""Packed integer dot products in the 64-bit decoder, including the SM61 extension."""
import itertools
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import dmsh_sm50 as sm50
import test_dmsh_maxwell_video as video

fixture = video.fixture
RZ = sm50.RZ
INPUTS = video.INPUTS + [
    (0x80017fff, 0x837f04ff, 0xfffffffe), (0x00030002, 0x0b070503, 0),
    (0xff80fe7f, 0xfe807f01, 0x7ffffffe), (0xffff0000, 0x80ff0000, 0x80000001),
]
# Fixed SM61 words and their operands. A tuple for B names a bank and byte offset.
REGISTER = (
    (0x53fbff800277291f, '2lo', True, True, 31, 41, 39, RZ),
    (0x53fa800001771600, '4', True, True, 0, 22, 23, 0),
    (0x53f9048002872609, '2lo', False, False, 9, 38, 40, 9),
    (0x53f8048000f70f09, '4', False, False, 9, 15, 15, 9),
)
CONSTANT = (
    (0x53da7f8800175757, '4', True, False, 87, 87, (2, 4), RZ),
    (0x53db910800973522, '2lo', True, True, 34, 53, (2, 36), 34),
    (0x53d8890800070d18, '4', False, True, 24, 13, (2, 0), 18),
    (0x53d9948800973029, '2lo', False, True, 41, 48, (2, 36), 41),
)


def encode(mode, sa, sb, d=0, a=4, b=5, c=6, skip=False, *, sm=61):
    if sm not in (61, 62):
        raise ValueError('IDP requires SM61 or SM62 on this decoder')
    if mode not in ('4', '2lo', '2hi'):
        raise ValueError('invalid dot product mode')
    opcode = 0x53d8 if isinstance(b, tuple) else 0x53f8
    word = sm50.instruction(sm, opcode, d, a, c, invert=skip) | sm50.operand_b(b)
    word |= (mode == '2hi') << 50 | sa << 49 | (mode != '4') << 48 | sb << 47
    return word, mode, sa, sb, d, a, b, c, skip


def pixel(word, mode, sa, sb, d, a, b, c, skip=False):
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    code = []
    for i, reg in enumerate((a, b, c)):
        if isinstance(reg, int) and reg != RZ and reg not in (a, b, c)[:i]:
            code.append(fixture.maxwell_mov_c(reg, 3, i))
    code.append(word)
    if d:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return bytes(header) + fixture.maxwell_pack([*code, 0xe30000000007000f])


def constants(words, word, mode, sa, sb, d, a, b, c, skip=False):
    data = {('%fp_c3', 0): words[0], ('%fp_c3', 8): words[2]}
    if isinstance(b, tuple):
        assert (f'%fp_c{b[0]}', b[1]) not in data
        data[f'%fp_c{b[0]}', b[1]] = words[1]
    else:
        data['%fp_c3', 4] = words[1]
    return data


def expected(words, word, mode, sa, sb, d, a, b, c, skip=False):
    values = {RZ: 0}
    for name, value in zip((a, b, c), words):
        values.setdefault(name, value)
    if skip or d == RZ:
        return values[d]
    fmt = '4b' if mode == '4' else '2h'
    xs = struct.unpack('<' + (fmt if sa else fmt.upper()), values[a].to_bytes(4, 'little'))
    ys = struct.unpack('<4b' if sb else '<4B', values[b].to_bytes(4, 'little'))
    if mode == '2hi':
        ys = ys[2:]
    return (values[c] + sum(x * y for x, y in zip(xs, ys))) & video.MASK


def modes():
    return itertools.product(('4', '2lo', '2hi'), (False, True), (False, True))


def invalid():
    for bit in range(28, 39):
        word, *args = encode('2lo', True, True)
        yield (word | (1 << bit), *args), 'IDP register modifier'
    for b, sa, sb in itertools.product((5, (2, 4)), (False, True), (False, True)):
        word, *args = encode('4', sa, sb, b=b)
        yield (word | (1 << 50), *args), 'IDP.4A high selector'
    for bank in range(18, 32):
        yield encode('4', True, True, b=(bank, 0)), 'IDP constant bank'


class Encoding(unittest.TestCase):
    def test_fixed_words(self):
        for word, *args in (*REGISTER, *CONSTANT):
            for sm in (61, 62):
                self.assertEqual(encode(*args, sm=sm)[0], word)

    def test_model_and_operands(self):
        for sm in (50, 52, 53, 60, 70, 86):
            with self.assertRaises(ValueError):
                encode('4', True, False, sm=sm)
        for b in (-1, 256, (32, 0), (3, 65536), (2, -4), (2, 2)):
            with self.assertRaises(ValueError):
                encode('2hi', False, True, b=b)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Dot(unittest.TestCase):
    def check(self, items):
        video.Video.batch(self, items, pixel, expected, INPUTS, 'sm61', constants)

    def test_register(self):
        items = [(case, None) for case in REGISTER]
        for mode, sa, sb in modes():
            for d, a, b, c in ((0, 4, 5, 6), (4, 4, 5, 6), (5, 4, 5, RZ), (6, 4, 5, 6), (0, RZ, 5, 6),
                               (0, 4, RZ, 6), (RZ, 4, 5, 6)):
                items.append((encode(mode, sa, sb, d, a, b, c), None))
            items.append((encode(mode, sa, sb, d=4, skip=True), None))
        self.check(items)

    def test_constant(self):
        items = [(case, None) for case in CONSTANT]
        for mode, sa, sb in modes():
            for d, b, c in ((0, (17, 0xfffc), 6), (4, (3, 4), RZ), (6, (2, 0x8000), 6), (0, (7, 0), 4)):
                items.append((encode(mode, sa, sb, d, 4, b, c), None))
            items.append((encode(mode, sa, sb, d=4, b=(2, 4), skip=True), None))
        self.check(items)

    def test_mixed_inputs(self):
        items = [(encode(mode, sa, sb, b=b), None)
                 for mode, sa, sb in modes() for b in (5, (7, 16))]
        inputs = sm50.integer_vectors(3, seed=0x53f8)
        video.Video.batch(self, items, pixel, expected, inputs, 'sm61', constants)

    def test_unsupported(self):
        self.check(list(invalid()))


if __name__ == '__main__':
    unittest.main()
