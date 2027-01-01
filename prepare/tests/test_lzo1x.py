"""Raw LZO1X blocks, assembled by hand. No encoder or game files required."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)

END = b'\x11\0\0'


def extension(n):
    zeros, last = divmod(n - 1, 255)
    return bytes(zeros) + bytes([last + 1])


def literals(data):
    return b'\0' + extension(len(data) - 18) + data


def streams():
    yield END, b''
    yield b'\x12a\0\0' + END, b'aaa'                     # first short literal, overlapping M1
    yield b'\x14abc\x09\0d' + END, b'abcabd'             # M1 at distance 3, one trailing literal
    yield b'\x15abcd\x4f\0XYZ\x08\0' + END, b'abcdabcXYZXY'  # M2, three literals switch 08 to M1
    yield b'\x13xy\xe6\0UV' + END, b'xy' * 5 + b'UV'     # M2 length 8, two trailing literals
    yield b'\x01abcd\x21\x0c\0\x02hello' + END, b'abcdabchello'  # ordinary literal runs, M3
    yield b'\x12K\x20\0\x01\0\0' + END, b'K' * 290       # M3 length 33 + 255 + 1
    history = bytes(range(251)) * 196
    yield literals(history[:2049]) + b'\0\0' + END, history[:2049] + history[:3]  # after a long literal
    yield literals(history[:2048]) + b'\xfc\xff' + END, history[:2048] + history[:8]
    yield literals(history[:16384]) + b'\x3f\xfc\xff' + END, history[:16384] + history[:33]
    yield literals(history[:16385]) + b'\x11\x05\0!' + END, history[:16385] + history[:3] + b'!'  # near M4
    yield literals(history[:49151]) + b'\x18\0\x02\xfc\xff' + END, history[:49151] + history[:266]  # far M4


class Lzo1x(unittest.TestCase):
    def test_instructions(self):
        import lzo1x
        for data, raw in streams():
            with self.subTest(size=len(raw)):
                self.assertEqual(lzo1x.decompress(data, len(raw)), raw)

    def test_exact_input_and_output(self):
        import lzo1x
        for data, raw in streams():
            with self.subTest(size=len(raw)):
                for cut in {*range(min(8, len(data))), *range(max(0, len(data) - 10), len(data))}:
                    with self.assertRaises(ValueError): lzo1x.decompress(data[:cut], len(raw))
                with self.assertRaises(ValueError): lzo1x.decompress(data + b'x', len(raw))
                with self.assertRaises(ValueError): lzo1x.decompress(data, len(raw) + 1)
                if raw:
                    with self.assertRaises(ValueError): lzo1x.decompress(data, len(raw) - 1)

    def test_distance_before_output(self):
        import lzo1x
        for bad, length in ((b'\x12x\x04\0', 3), (b'\x15abcd\0\0', 7), (b'\x12x\x44\0', 4),
                            (b'\x12x\x21\x04\0', 4), (b'\x12x\x11\x04\0', 4)):
            with self.subTest(bad=bad), self.assertRaises(ValueError): lzo1x.decompress(bad + END, length)

    def test_invalid_lengths_and_marker(self):
        import lzo1x
        for bad in (b'\x12x\x18', b'\x12x\x20\0\0', b'\x12x\x10\0\0',
                    b'\x12x\x11\x01\0', b'\x12x\x11\0', b'\x12x\x21\x01\0', b'\0' * 512):
            with self.subTest(bad=bad[:10]), self.assertRaises(ValueError): lzo1x.decompress(bad, 1)


if __name__ == '__main__':
    unittest.main()
