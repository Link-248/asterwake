"""The Prepare job's card is shown only in its sheet (Ondevice.sheet), never on Home: the source checks (no JVM, no phone)."""
import unittest
import launcher_src

J = launcher_src.APP
GRID = (J / 'main/java/dev/nxnative/android/GameGrid.java').read_text()
MAIN = (J / 'main/java/dev/nxnative/android/MainActivity.java').read_text()


class PrepareSheet(unittest.TestCase):

    def test_no_text_under_the_tall_tile(self):
        self.assertNotIn('portraitName', MAIN + GRID)


if __name__ == '__main__':
    unittest.main()
