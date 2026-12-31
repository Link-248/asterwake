"""Which devices have a lower screen (LowerScreenDevice.java with app/src/jvmtest's LowerScreenDeviceJvmTest): the Thor's lower screen is the display named Screen-2.
The Pocket DS flags both panels as presentation displays under one translated name, so its lower screen is the non-default display that carries the top screen's name;
an external or cast display has another name. ThorLowerScreen passes the model, the device and the names Android reports. The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

JAVA = launcher_src.APP / 'main/java/dev/nxnative/android'
SRC = JAVA / 'LowerScreenDevice.java'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/LowerScreenDeviceJvmTest.java'


class Wiring(unittest.TestCase):

    def test_constants_match_android(self):
        # Display.DEFAULT_DISPLAY
        self.assertIn('DEFAULT_DISPLAY = 0;', SRC.read_text(encoding='utf-8'))


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class LowerScreenDeviceJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            c = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(SRC), str(TEST)], capture_output=True, text=True)
            self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.LowerScreenDeviceJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
