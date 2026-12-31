"""Scalar Maxwell video shifts with unsigned immediate counts."""
import itertools
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_maxwell_video as video

fixture = video.fixture
WORDS = video.INPUTS + [(1, 0, 0), (0x40000000, 0, 0xffffffff),
                        (0x01010101, 0, 0x7fffffff), (0x81818181, 0, 0x80000000)]


def pixel(right, a, mode, signed, sat, wrap, count, reg=False, cc=False):
    ins = ((0x56 if right else 0x57) << 56 | sat << 55 | signed << 54 | mode << 51 |
           reg << 50 | wrap << 49 | (a >> 3) << 48 | cc << 47 | 6 << 39 | (a & 7) << 36 |
           count << 20 | 7 << 16 | 4 << 8)
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    mov = fixture.maxwell_mov_c
    return bytes(header) + fixture.maxwell_pack([
        mov(4, 3, 0), mov(5, 3, 1), mov(6, 3, 2), ins, 0xe30000000007000f])


def expected(words, right, a, mode, signed, sat, wrap, count):
    raw = words[0].to_bytes(4, 'little')
    i = a % 8
    part = raw[i:i+1] if i < 4 else raw[(i-4)*2:(i-3)*2] if i < 6 else raw
    x = int.from_bytes(part, 'little', signed=a >= 8)
    n = count % 32 if wrap else min(count, 32)
    val = x >> n if right else x << n
    bits = 16 if mode < 2 else 8 if mode < 4 else 32
    if sat:
        bound = 1 << (bits - signed)
        val = min(bound - 1, max(-bound if signed else 0, val))
    data = bytearray(words[2].to_bytes(4, 'little'))
    if mode < 4:
        off = (2, 0, 0, 2)[mode]
        data[off:off+bits//8] = (val & video.MASK).to_bytes(4, 'little')[:bits//8]
        return int.from_bytes(data, 'little')
    c = int.from_bytes(data, 'little', signed=bool(signed))
    return (val + c, min(val, c), max(val, c), val)[mode-4] & video.MASK


def limit(a, sat):
    # Largest safe count given the input range and the signed 34 or 33 bit intermediate.
    size = (8, 8, 8, 8, 16, 16, 32)[a % 8]
    return (33 if sat else 32) - size + (a >= 8)


def cases(full=False):
    for r, a, mode, sign, sat, wrap in itertools.product(
            (False, True), video.LANES, range(8), (0, 1), (0, 1), (0, 1)):
        if not full and a not in (6, 14, 8, 5):
            continue
        wide = not r and (sat or mode in (5, 6))
        max_count = limit(a, sat) if wide else 32
        values = {max_count}
        if full:
            values.update([0, 1, 5, 15, 31, 32, 33, 0xffff])
        for n in sorted(values):
            if not wide or (n % 32 if wrap else min(n, 32)) <= max_count:
                yield r, a, mode, sign, sat, wrap, n


def negative():
    for r in (False, True):
        yield (r, 6, 7, 0, 0, 0, 1, False, True), 'condition codes'
        for b in range(8):
            yield (r, 6, 7, 0, 0, 0, 5 | b << 8, True), 'register shift'
        for bad in (7, 15):
            yield (r, bad, 7, 0, 0, 0, 1), 'lane selector'
    for a, sat, wrap in itertools.product(video.LANES, range(2), range(2)):
        yield (False, a, 5 if not sat else 7, 0, sat, wrap, limit(a, sat) + 1), 'left shift'


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Shift(unittest.TestCase):
    def batch(self, items):
        video.Video.batch(self, items, pixel, expected, WORDS)

    def test_recorded_shift(self):
        # SM61 instruction records at 0x3d28. VSHR.UD.U32.U16.ACC R32, R24, 5, R24
        def encoded():
            header = pixel(True, 6, 4, 0, 0, 0, 5)[:0x50]
            mov_out = (0x5c98 << 48) | (0xf << 39) | (32 << 20) | (7 << 16)
            return header + fixture.maxwell_pack([
                fixture.maxwell_mov_c(24, 3, 0), 0x56200c6000571820, mov_out, 0xe30000000007000f])

        def result(words):
            return (words[0] + (words[0] >> 5)) & video.MASK

        video.Video.batch(self, [((), None)], encoded, result, WORDS)

    def test_shift(self):
        items = [(case, None) for case in cases()] + list(negative())
        for i in range(0, len(items), 96):
            self.batch(items[i:i+96])


if __name__ == '__main__':
    unittest.main()
