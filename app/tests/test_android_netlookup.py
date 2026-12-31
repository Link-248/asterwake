"""A game's missing picture and name from the internet (NetLookup) on the JVM, against a server on this computer: what is sent, kept, refused and asked for again.
Also a source check: the game's own files come first, and the addresses are in NetLookup alone. Skipped without a JDK (the JVM part)."""
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/NetLookupJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class NetLookupJvm(unittest.TestCase):
    def test_lookup(self):
        with tempfile.TemporaryDirectory(prefix='netlookup_') as tmp:
            r = subprocess.run(['javac', '-d', tmp, *(str(SRC / f'{c}.java') for c in ('NetLookup', 'Nacp', 'GameNames')), str(TEST)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', tmp, 'dev.nxnative.android.NetLookupJvmTest', tmp], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertRegex(r.stdout, r'^ok \d+')


class NetLookupSource(unittest.TestCase):

    def test_one_place_for_the_sources(self):
        for host in ('tinfoil.media', 'nlib.cc', 'igdb.com'):
            self.assertEqual(['NetLookup.java'], [f.name for f in SRC.glob('*.java') if host in f.read_text()])


if __name__ == '__main__':
    unittest.main()
