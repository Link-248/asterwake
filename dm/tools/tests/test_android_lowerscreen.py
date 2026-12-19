"""Which devices have a lower screen (LowerScreenDevice.java with android/app/src/jvmtest's LowerScreenDeviceJvmTest): the Thor's lower screen is the display named Screen-2.
The Pocket DS flags both panels as presentation displays under one translated name, so its lower screen is the non-default display that carries the top screen's name;
an external or cast display has another name. ThorLowerScreen passes the model, the device and the names Android reports. The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
JAVA = REPO / 'android/app/src/main/java/dev/nxnative/android'
SRC = JAVA / 'LowerScreenDevice.java'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/LowerScreenDeviceJvmTest.java'
SCREEN = JAVA / 'ThorLowerScreen.java'


class Wiring(unittest.TestCase):
    def test_thor_lower_screen_asks_the_device_class(self):
        t = SCREEN.read_text(encoding='utf-8')
        self.assertIn('LowerScreenDevice.supported(Build.MODEL, Build.DEVICE)', t)
        self.assertIn('LowerScreenDevice.lowerScreen(Build.MODEL, Build.DEVICE, d.getDisplayId(), d.getName(), top == null ? null : top.getName())', t)
        self.assertIn('manager.getDisplay(Display.DEFAULT_DISPLAY)', t)   # the top screen's name comes from the default display
        self.assertNotIn('"AYN Thor"', t)                                  # no device is named here any more

    def test_every_lower_screen_lookup_goes_through_it(self):
        t = SCREEN.read_text(encoding='utf-8')
        self.assertIn('if (lowerScreen(manager, display)) return display;', t)            # the companion's and the cover's display
        self.assertIn('return d != null && lowerScreen(a.getSystemService(DisplayManager.class), d);', t)   # the activity's own display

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
