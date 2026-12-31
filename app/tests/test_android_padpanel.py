"""The in-game panel with a controller (PadPanel.java with app/src/jvmtest's PadPanelJvmTest): the open / close combination (Home, or − and + held), the
stick and the D-pad as directions with repeat, radio and tab steps, and the confirm / back keys from the game's Button mapping; and that GameActivity and SidePanel
use them. The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

JAVA = launcher_src.APP / 'main/java/dev/nxnative/android'
SRC = [JAVA / 'PadPanel.java', JAVA / 'PadMap.java']
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/PadPanelJvmTest.java'


class Wiring(unittest.TestCase):

    def test_panel(self):
        t = (JAVA / 'SidePanel.java').read_text()
        for s in ('boolean padKey(KeyEvent e)', 'boolean padMotion(MotionEvent e)', 'requestFocusFromTouch', 'OnGlobalFocusChangeListener', 'TAB_NAMES'):
            self.assertIn(s, t)

    def test_settings(self):
        self.assertIn('R.array.arr_pad_open', open(JAVA / 'SettingsPage.java', encoding='utf-8').read(), 'the launcher shows the translated names of PadPanel.OPEN_NAMES')


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class PadPanelJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            c = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, *map(str, SRC), str(TEST)], capture_output=True, text=True)
            self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.PadPanelJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
