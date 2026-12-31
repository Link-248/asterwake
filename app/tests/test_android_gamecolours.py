"""The colours a game's cover gives the screens (GameColours.java with app/src/jvmtest's GameColoursJvmTest): the mood of the whole cover, and readable for any
cover. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/GameColoursJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class GameColoursJvm(unittest.TestCase):
    def test_colours(self):
        tmp = Path(tempfile.mkdtemp(prefix='gamecolours_'))
        try:
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', str(tmp), str(SRC / 'GameColours.java'), str(TEST)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', str(tmp), 'dev.nxnative.android.GameColoursJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('GameColoursJvmTest ok', r.stdout)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    unittest.main()
