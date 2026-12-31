"""Game icons that come with round corners drawn on black (IconCorners) on the JVM: found and filled, every other icon untouched. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

APP = launcher_src.APP
JAVA = 'java/dev/nxnative/android'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class IconCornersJvm(unittest.TestCase):
    def test_corners(self):
        with tempfile.TemporaryDirectory(prefix='iconcorners_') as tmp:
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', tmp, str(APP / 'main' / JAVA / 'IconCorners.java'), str(APP / 'jvmtest' / JAVA / 'IconCornersJvmTest.java')],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', tmp, 'dev.nxnative.android.IconCornersJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertRegex(r.stdout, r'^ok \d+')


if __name__ == '__main__':
    unittest.main()
