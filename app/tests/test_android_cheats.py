"""The launcher's cheats (Cheats.java with app/src/jvmtest's CheatsJvmTest): the parse against the host's rules, the Game settings › Cheats switch (off: no
DM_CHEATS, no panel rows), the import's build gate, the merge's naming, a start's merged folder, the export / import zip; and the wiring from the panel to the host
(Native.cheatSet → nxlaunch.c → hle_cheats.c nxhost_cheat_set). The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

REPO = Path(__file__).resolve().parents[2]
SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/CheatsJvmTest.java'
OOT = REPO / 'titles/0400486024DEC000/cheats/E0F3CCFAF50065AE.txt'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Jvm(unittest.TestCase):
    def test_cheats(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(d / 'classes'), str(SRC / 'Cheats.java'), str(SRC / 'Streams.java'), str(SRC / 'Json.java'), str(TEST)],
                           check=True, capture_output=True, text=True)
            (d / 'work').mkdir()
            r = subprocess.run(['java', '-cp', str(d / 'classes'), 'dev.nxnative.android.CheatsJvmTest', str(d / 'work'), str(OOT)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
