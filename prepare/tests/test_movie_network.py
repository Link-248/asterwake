"""The film enhancement network's list of film sizes (prepare/rewrite/movie_network.py) on synthetic code, no game files: emptied where the function returns the pack's record count, left alone in
the library's other reader of the header and without the library, refused with a red reason when the place is missing or there are two."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import movie_network

NOP, RET = 0xD503201F, 0xD65F03C0


def magic(d): return [0x528889C0 | d, 0x72A8AAC0 | d]                       # mov wD, #0x444e; movk wD, #0x4556, lsl #16
def cbz(r, words): return 0x34000000 | words << 5 | r


def sizes(r=21, d=9):
    """ldr count; ...; cbz count, end; its loop; end: a restore, mov w0, count, ret"""
    return magic(d) + [0x6B09011F, 0xB9401400 | 19 << 5 | r, NOP, cbz(r, 4), NOP, NOP, NOP, 0x6D4D23E9, 0x2A0003E0 | r << 16, RET]


def create(): return magic(10) + [0x6B0A013F, 0xB9401509, cbz(9, 3), NOP, NOP, 0xB9801ECA, RET]   # reads the count and skips its loop, returns something else


def find(*seqs):
    words = [w for s in seqs for w in s]
    img = struct.pack(f'<{len(words)}I', *words)
    cuts, why = movie_network.find(img, len(img))
    return [(o, a, b) for o, a, b, _ in cuts], why, img


class MovieNetwork(unittest.TestCase):
    def test_the_list_is_empty(self):
        for r in (8, 21):
            cuts, why, img = find([NOP] * 3, create(), sizes(r))
            base = 4 * (3 + len(create()))
            self.assertEqual([o for o, _, _ in cuts], [base + 20, base + 40], why)
            for o, a, _ in cuts: self.assertEqual(img[o:o + 4].hex(), a)
            self.assertEqual([struct.unpack('<I', bytes.fromhex(b))[0] for _, _, b in cuts], [0x14000004, 0x2A1F03E0])   # b to the same end; mov w0, wzr

    def test_no_library(self):
        for code in ([NOP, RET], [0x528889C9, NOP, NOP, NOP, NOP, 0x72A8AAC9], sizes()[2:]):   # nothing; the constants too far apart; the shape without the magic
            cuts, why, _ = find(code)
            self.assertEqual(cuts, []); self.assertNotIn('[RED]', why)

    def test_refused(self):
        for seqs in ((create(),), (sizes(), sizes(8))):
            cuts, why, _ = find(*seqs)
            self.assertEqual(cuts, []); self.assertTrue(why.startswith('[RED] '), why)


if __name__ == '__main__':
    unittest.main()
