"""Home's words about a game's update and its "Getting ready" page agree (PRAGMATA, 2026-12-24: "Updating in the background" on its card, and not on the page). HomeWork on
the JVM, with the job's states read from Ondevice, and a source check that the page and the words both ask it. Skipped without a JDK (the JVM part)."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

APP = launcher_src.APP
SRC = APP / 'main/java/dev/nxnative/android'
STATES = re.compile(r'static final int TILE_RUNNING = [^;]*;')


class HomeWork(unittest.TestCase):
    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_words_and_page_agree(self):
        states = STATES.search((APP / 'ondevice/java/dev/nxnative/android/Ondevice.java').read_text()).group(0)
        with tempfile.TemporaryDirectory(prefix='homework_') as tmp:
            stub = Path(tmp) / 'Ondevice.java'
            stub.write_text('package dev.nxnative.android;\nfinal class Ondevice { %s }\n' % states)
            test = APP / 'jvmtest/java/dev/nxnative/android/HomeWorkJvmTest.java'
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', tmp, str(stub), str(SRC / 'HomeWork.java'), str(SRC / 'SkyPace.java'), str(test)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', tmp, 'dev.nxnative.android.HomeWorkJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertRegex(r.stdout, r'^ok \d+')

    def test_every_language_says_the_same_things(self):
        keys = ['state_play', 'state_update_paused', 'state_soon', 'state_after_game', 'state_tap', 'state_offer']
        files = [f for f in (APP / 'main/res').glob('values*/strings.xml')]
        self.assertGreater(len(files), 16)
        for f in files:
            text = f.read_text(encoding='utf-8')
            have = {k: re.search(r'<string name="%s">(.+?)</string>' % k, text) for k in keys}
            self.assertEqual([k for k in keys if not have[k]], [], f)
            self.assertIn('%1$s', have['state_update_paused'].group(1), f)
            older = re.search(r'<string name="prepare_ready_u00b7_older_shaders">(.+?)</string>', text).group(1)
            self.assertTrue(older.startswith(have['state_play'].group(1) + ' '), f)   # a state that is one whole text begins with the same words


if __name__ == '__main__':
    unittest.main()
