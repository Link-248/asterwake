"""The game window on large screens and under rounded corners (GameOrientation.java, OverlayInset.java with app/src/jvmtest's GameOrientationJvmTest): no fixed
orientation on a large screen, where the system letterboxes a landscape-locked window; the overlay's blocks inset by the window's rounded corners (issue #105).
The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
import javatext
import launcher_src

JAVA = launcher_src.APP / 'main/java/dev/nxnative/android'
TESTS = launcher_src.APP / 'jvmtest/java/dev/nxnative/android'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class ScreenFitJvm(unittest.TestCase):
    def run_jvm(self, src, test, name):
        with tempfile.TemporaryDirectory() as d:
            c = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(JAVA / src), str(TESTS / test)], capture_output=True, text=True)
            self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.' + name], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')

    def test_orientation(self): self.run_jvm('GameOrientation.java', 'GameOrientationJvmTest.java', 'GameOrientationJvmTest')
    def test_screen_shape(self):
        with tempfile.TemporaryDirectory() as d:
            c = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(JAVA / 'ScreenShape.java'), str(JAVA / 'GameOrientation.java'),
                                str(TESTS / 'ScreenShapeJvmTest.java')], capture_output=True, text=True)
            self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.ScreenShapeJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')

    def test_overlay_inset(self): self.run_jvm('OverlayInset.java', 'OverlayInsetJvmTest.java', 'OverlayInsetJvmTest')


def setUpModule():
    javatext.install()   # the launcher text is in strings.xml: this module reads the Java source with its English


def tearDownModule():
    javatext.uninstall()


if __name__ == '__main__':
    unittest.main()
