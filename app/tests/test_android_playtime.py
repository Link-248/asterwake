"""Foreground play time and the final partial interval on pause. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

APP = launcher_src.APP
SRC = APP / 'main/java/dev/nxnative/android/PlayTime.java'
TEST = APP / 'jvmtest/java/dev/nxnative/android/PlayTimeJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class PlayTimeJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, SRC, TEST], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.PlayTimeJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
