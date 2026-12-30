"""The launcher's compiling-shaders screen (platform/android/README.md, In-game notices; PrepareScreen.java with app/src/jvmtest's PrepareScreenJvmTest): the host's boot
hold status "<checked> <total> <seconds left or -1> <step> <builds being finished>" (vka_pso.c nxhost_pso_prepare_status), the words shown, and the wiring from the host to the launcher, including this
fork's choices: the hold waits at the first submission (mtl_prepare, outside the graphics gate) and has no time limit by default. The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src
from tools.parts import whole

REPO = Path(__file__).resolve().parents[2]
SRC = launcher_src.APP / 'main/java/dev/nxnative/android/PrepareScreen.java'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/PrepareScreenJvmTest.java'
WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text, compiled with them


class Wiring(unittest.TestCase):

    def test_no_time_limit_by_default(self):
        # the owner's decision (upstream's default is 90 s): play never starts with the prewarm list unfinished unless a limit is set
        pso = whole(REPO / 'runtime/vulkan/vka_pso.c')
        self.assertIn('VKA_ENV("DM_VK_PREPARE_MAX_S", 0)', pso)
        self.assertNotIn('VKA_ENV("DM_VK_PREPARE_MAX_S", 9', pso)
        row = [l for l in (REPO / 'docs/env_switches.tsv').read_text(encoding='utf-8').split('\n') if l.startswith('DM_VK_PREPARE_MAX_S\t')][0]
        self.assertIn('0 = no limit', row); self.assertIn('upstream', row.lower())

    def test_the_status_format_matches(self):
        # the host writes five numbers; PrepareScreen.parse takes three (an older host) or five
        self.assertIn('"%u %u %d %d %d"', whole(REPO / 'runtime/vulkan/vka_pso.c'))

    def test_every_title_language_has_the_new_words(self):
        res = REPO / 'app/src/main/res'
        for f in sorted(res.glob('values*/strings.xml')):
            t = f.read_text(encoding='utf-8')
            if 'name="boot_hold_title"' not in t: continue
            for k in ('boot_hold_step_recorded', 'boot_hold_step_compute', 'boot_hold_finishing', 'boot_hold_start_now'):
                self.assertIn('name="%s"' % k, t, f)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Screen(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='preparescreen_'))
        subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(cls.tmp / 'classes'), str(WORDS), str(SRC), str(TEST)], check=True, capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def java(self, *a):
        r = subprocess.run(['java', '-Dstdout.encoding=UTF-8', '-cp', str(self.tmp / 'classes'), 'dev.nxnative.android.PrepareScreenJvmTest', *map(str, a)],
                           capture_output=True, text=True, encoding='utf-8')
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.rstrip('\n').split(' ', 1)[1]

    def test_parse(self):
        self.assertEqual(self.java('parse', '812 1875 41'), '812 1875 41 0 0')
        self.assertEqual(self.java('parse', '3 1875 -1'), '3 1875 -1 0 0')
        self.assertEqual(self.java('parse', '1900 1875 0'), '1875 1875 0 0 0')   # more taken than listed (the threads count as they take): capped
        self.assertEqual(self.java('parse', '900 1875 30 1 4'), '900 1875 30 1 4')
        self.assertEqual(self.java('parse', '900 1875 30 0 0'), '900 1875 30 0 0')
        self.assertEqual(self.java('parse', '900 1875 30 7 0'), '900 1875 30 1 0')   # an unknown step: the last one
        for s in ('-', '', '812 1875', 'a b c', '5 0 3', '1 2 3 4', '1 2 3 4 5 6'):
            self.assertEqual(self.java('parse', s if s else '-'), 'null', s)

    def test_words(self):
        self.assertEqual(self.java('show', '812 1875 41'), '812 of 1,875|43%|About 45 s left|0.433')
        self.assertEqual(self.java('show', '12 1875 -1'), '12 of 1,875|0%|Estimating time left|0.006')
        self.assertEqual(self.java('show', '1800 1875 4'), '1,800 of 1,875|96%|Almost done|0.960')
        self.assertEqual(self.java('show', '100 1875 150'), '100 of 1,875|5%|About 3 min left|0.053')
        self.assertEqual(self.java('show', '100 1875 89'), '100 of 1,875|5%|About 1 min left|0.053')
        self.assertEqual(self.java('show', '900 1875 30 1 4'), '900 of 1,875|48%|Finishing work in progress|0.480')

    def test_one_title_a_step_line_and_two_step_skip(self):
        # one title throughout, the step as a line under the count; a first Skip while builds run turns the button into Start now (vka_pso.c nxhost_pso_prepare_skip)
        self.assertEqual(self.java('words', '812 1875 41'), 'Preparing graphics|Graphics used before|Skip')
        self.assertEqual(self.java('words', '812 1875 41 0 0'), 'Preparing graphics|Graphics used before|Skip')
        self.assertEqual(self.java('words', '900 1875 30 1 0'), 'Preparing graphics|Graphics calculations|Skip')
        self.assertEqual(self.java('words', '900 1875 30 1 4'), 'Preparing graphics|Graphics calculations|Start now')


if __name__ == '__main__':
    unittest.main()
