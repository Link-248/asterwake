"""The launcher's global Settings page keeps the truly global rows and the input rows at top level and folds the defaults every game inherits into one closed
"Defaults for all games" group; each input row also has a per-game twin that resolves game value, else the main screen's, else the built-in one.
Source checks (the look and the pad focus are checked on the phone)."""
from pathlib import Path
import unittest
from pathlib import Path
import javatext
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'


def settings_body():
    t = (SRC / 'SettingsPage.java').read_text(encoding='utf-8')
    return t[t.index('void buildSettings('):t.index('private LinearLayout defaultsGroup(')]


class Grouping(unittest.TestCase):

    def test_top_level_rows(self):
        b = settings_body()
        for row in ('"Check for updates"', '"Asterwake on GitHub"', '"Discord"', '"Folders"', '"Free up space"', 'Setting.KEEP_SCREEN_ON.', 'Setting.GPU_DRIVER.', '"All switches"',
                    '"Can this phone run it?"', '"Test the graphics"', '"Share a log"', 'Setting.TESTER_ROWS.', 'Setting.ADB_CONTROL.', 'Setting.TIME_OF_DAY.', 'Setting.FRAME_GENERATION.'):
            self.assertIn(row, b)
        for row in ('ctl.addView(Setting.RUMBLE.', 'ctl.addView(xbox.view)', 'ctl.addView(padMap.view)', 'ctl.addView(touch.view)', 'ctl.addView(padPanel.view)', 'play.addView(rot.view)'):
            self.assertIn(row, b)


class PerGameInput(unittest.TestCase):

    def test_game_start_reads_game_value(self):
        a = (SRC / 'GameActivity.java').read_text(encoding='utf-8')
        a += (SRC / 'GamePads.java').read_text(encoding='utf-8')
        for c in ('Setting.PANEL_BUTTON.get(act, id)', 'Setting.TOUCH_CONTROLS.get(this, id)', 'Setting.ROTATION.get(this, titleId())', 'Setting.XBOX_LABELS.get(act, id)', 'Setting.BUTTON_MAP.get(act, id)'):
            self.assertIn(c, a)


def setUpModule():
    javatext.install()   # the launcher text is in strings.xml: this module reads the Java source with its English


def tearDownModule():
    javatext.uninstall()


if __name__ == '__main__':
    unittest.main()
