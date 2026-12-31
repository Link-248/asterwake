"""The launcher's fix finder (FixFinder.java with app/src/jvmtest's FixFinderJvmTest; FixOffer.java puts it on the exit notice): tools/advanced_fix.tsv parsed by the
app's own parser, the pick (the first row of the end's rule that is still Auto for the game, settable, and not offered before), the texts, and the wiring (the APK takes the table,
the exit notice and its What it means page show the offer). The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import javatext
import launcher_src

REPO = Path(__file__).resolve().parents[2]
JAVA = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/FixFinderJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Finder(unittest.TestCase):
    def test_finder_on_the_jvm(self):
        with tempfile.TemporaryDirectory(prefix='fixfinder_') as t:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', t, str(JAVA / 'AdvancedTable.java'), str(JAVA / 'FixFinder.java'), str(TEST)],
                           check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', t, 'dev.nxnative.android.FixFinderJvmTest', str(REPO / 'docs/advanced_settings.tsv'), str(REPO / 'tools/advanced_fix.tsv')],
                               capture_output=True, text=True)
            self.assertEqual(r.stdout.strip(), 'ok', r.stdout + r.stderr)


def setUpModule():
    javatext.install()   # the launcher text is in strings.xml: this module reads the Java source with its English


def tearDownModule():
    javatext.uninstall()


if __name__ == '__main__':
    unittest.main()
