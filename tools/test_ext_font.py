"""The generated type 5 shared font, using the same letters as the APK."""
import importlib.util
from pathlib import Path
import tempfile
import unittest


class ExtensionFont(unittest.TestCase):
    @unittest.skipUnless(importlib.util.find_spec('fontTools'), 'building the extension font needs fontTools')
    def test_extension_block(self):
        from fontTools.ttLib import TTFont
        from make_ext_font import build

        letters = Path(__file__).resolve().parents[1] / 'third_party/fonts/NotoSans-Regular-subset.ttf'
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / 'nintendo_ext.ttf'
            build(path, letters)
            with TTFont(path) as font:
                cmap = font.getBestCmap()
                self.assertEqual(sorted(cmap), list(range(0xE000, 0xE153)))
                neutral = cmap[0xE000]
                self.assertGreater(font.getGlyphID(neutral), 0)
                self.assertGreater(font['glyf'][neutral].numberOfContours, 0)
                self.assertGreater(font['hmtx'][neutral][0], 0)
                icons = {c: g for c, g in cmap.items() if g != neutral}
                self.assertEqual(len(icons), 46)
                self.assertEqual(len(set(icons.values())), 28)
                self.assertEqual(icons[0xE0A0], 'btnA')
                self.assertEqual(icons[0xE0E0], 'btnA')
                self.assertEqual(icons[0xE102], 'stickR')
                self.assertEqual(font['maxp'].numGlyphs, 30)  # .notdef, 28 icons, one shared outline
            self.assertLess(path.stat().st_size + 8, 8 * 1024)  # including the BFTTF header


if __name__ == '__main__':
    unittest.main()
