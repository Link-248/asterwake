"""Maxwell packed byte absolute differences with lane merges and accumulation."""
import itertools
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_maxwell_video as video

fixture = video.fixture
A = dict(enumerate(('0000', '1111', '2222', '3333', '3210', None, '5432', '6543',
                    '3201', '3012', '0213', '3120', '1230', '2310')))
B = dict(enumerate(('4444', '5555', '6666', '7777', '7654', None, '5432', '4321', '4567', '6745')))
WORDS = video.INPUTS + [
    (0x01020304, 0x10203040, 0xdeadbeef), (0x80808080, 0xffffffff, 0),
    (0xffffffff, 0x80808080, 0xfffffff0), (0x7f7f7f7f, 0x80808080, 0xfffffe00),
    (0xff807f00, 0x007f80ff, 0xabcdef01), (0xffffffff, 0, 0xffffff00),
] + [(0xff << (8*i), 0, 0x12345678) for i in range(4)]


def program(ops):
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    return bytes(header) + fixture.maxwell_pack(ops + [0xe30000000007000f])


def pixel(a, b, mask, signs, acc, sat, cc=0):
    # Mask here is in output byte order, low to high. Hardware splits X/Y and Z/W.
    ins = (0x50 << 56 | acc << 53 | (mask & 3) << 51 | sat << 50 | (signs & 3) << 48 |
           cc << 47 | 6 << 39 | (signs >> 2) << 38 | (mask >> 2) << 36 | a << 32 | b << 28 |
           5 << 20 | 7 << 16 | 4 << 8)
    mov = fixture.maxwell_mov_c
    return program([mov(4, 3, 0), mov(5, 3, 1), mov(6, 3, 2), ins])


def expected(words, a, b, mask, signs, acc, sat):
    raw = struct.pack('<II', *words[:2])
    data = bytearray(words[2].to_bytes(4, 'little'))
    total = words[2]
    for i, (x, y) in enumerate(zip(reversed(A[a]), reversed(B[b]))):
        if mask & (1 << i):
            u = struct.unpack_from('b' if signs & 1 else 'B', raw, int(x))[0]
            v = struct.unpack_from('b' if signs & 2 else 'B', raw, int(y))[0]
            diff = abs(u - v)
            total += diff
            data[i] = min(127 if signs & 4 else 255, diff) if sat else diff % 256
    return total & video.MASK if acc else int.from_bytes(data, 'little')


def cases(full=False):
    for a, b in itertools.product(A, B):
        if A[a] is None or B[b] is None:
            continue
        if full or (a, b) == (4, 4):
            for mask, signs, (acc, sat) in itertools.product(range(1, 16), range(8), ((0, 0), (0, 1), (1, 0))):
                yield a, b, mask, signs, acc, sat
        else:
            yield a, b, 15, 1, 0, 0
            yield a, b, 15, 2, 1, 0


def negative():
    yield (4, 4, 15, 0, 0, 0, 1), 'condition codes'
    yield (4, 4, 0, 0, 0, 0), 'lane mask'
    for red in (2, 3):
        yield (4, 4, 15, 0, red, 0), 'reduction'
    for signs in range(8):
        yield (4, 4, 15, signs, 1, 1), 'saturated accumulation'
    for n in range(16):
        if not A.get(n):
            yield (n, 4, 15, 0, 0, 0), 'packed A selector'
        if not B.get(n):
            yield (4, n, 15, 0, 1, 0), 'packed B selector'


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class AbsDiff4(unittest.TestCase):
    def test_recorded(self):
        # SM61 instruction records 0x230 and 0x178, destination aliases B and A respectively.
        def encode(acc):
            mov = fixture.maxwell_mov_c
            if acc:
                mov_out = (0x5c98 << 48) | (0xf << 39) | (18 << 20) | (7 << 16)
                return program([mov(8, 3, 0), mov(18, 3, 1), 0x50387fb441270812, mov_out])
            return program([mov(0, 3, 0), mov(2, 3, 1), 0x50187fb440270000])

        def reference(words, acc):
            diffs = bytes(abs(a - b) for a, b in zip(words[0].to_bytes(4, 'little'), words[1].to_bytes(4, 'little')))
            return sum(diffs) if acc else int.from_bytes(diffs, 'little')

        video.Video.batch(self, [((True,), None), ((False,), None)], encode, reference, WORDS)

    def test_packed(self):
        items = [(case, None) for case in cases()] + list(negative())
        for i in range(0, len(items), 96):
            video.Video.batch(self, items[i:i+96], pixel, expected, WORDS)


if __name__ == '__main__':
    unittest.main()
