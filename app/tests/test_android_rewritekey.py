"""The key of a module's rewritten code: pack_android.py's rewrite_key and the launcher's RewriteKey.java (on the JVM with app/src/jvmtest's RewriteKeyJvmTest)
give the same one, so Home shows no "other tools" chip on a fresh pack. It covers the code version (versions.h), the module, the profile's patches.py and the rows of
game.tsv the rewriter reads. The JVM part is skipped without a JDK."""
import shutil
import subprocess
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest.mock import patch
import launcher_src

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'app/tests')]; import prepare  # noqa: F401 (its folders)
import pack_android  # noqa: E402

SRC = launcher_src.APP / 'main/java/dev/nxnative/android/RewriteKey.java'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/RewriteKeyJvmTest.java'
PROFILE = 'name\tTest\nbuild\tv1\t1.0.0\tmain=aa\tsdk=bb\nmodules\tmain sdk\ngpu_timestamps\tsegment\n'


class Key(unittest.TestCase):
    def setUp(self):
        self.t = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.gdir = self.t / 'game'; self.gdir.mkdir()
        (self.gdir / 'game.tsv').write_text(PROFILE); (self.gdir / 'patches.py').write_text('# patches\n')
        self.mod = self.t / 'main'; self.mod.write_bytes(bytes(range(256)) * 300)

    def key(self, gdir=None): return pack_android.rewrite_key(self.mod, types.SimpleNamespace(dir=gdir or self.gdir))

    def java(self, apk, profile='-'):
        classes = self.t / 'classes'
        if not classes.is_dir(): subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', classes, SRC, TEST], check=True)
        return subprocess.run(['java', '-cp', classes, 'dev.nxnative.android.RewriteKeyJvmTest', pack_android.versions.CODE, self.mod, apk, profile],
                              check=True, capture_output=True, text=True).stdout.strip()

    def test_build_rows(self):
        self.assertEqual(pack_android.build_rows(b'# c\nbuild \t v1\t1.0.0 \tmain=aa\r\nname\tX\nbuilds\tno\n'), b'build\tv1\t1.0.0\tmain=aa\n')
        self.assertEqual(pack_android.build_rows(b'fps_decouple\tsead \nfps_limit\t30\n'), b'fps_decouple\tsead\n')

    def test_what_changes_the_key(self):
        k = self.key()
        (self.gdir / 'game.tsv').write_text(PROFILE + 'android_window\t1280x720\n')
        self.assertEqual(self.key(), k, 'a row only the host reads')
        (self.gdir / 'game.tsv').write_text(PROFILE.replace('main=aa', 'main=ac'))
        self.assertNotEqual(self.key(), k)
        (self.gdir / 'game.tsv').write_text(PROFILE)
        with patch.object(pack_android.versions, 'CODE', 'another'): self.assertNotEqual(self.key(), k)
        (self.gdir / 'patches.py').write_text('# other\n'); self.assertNotEqual(self.key(), k)
        (self.gdir / 'patches.py').write_text('# patches\n'); self.assertEqual(self.key(), k)
        self.mod.write_bytes(b'another module'); self.assertNotEqual(self.key(), k)

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_launcher_has_the_same_key(self):
        self.assertEqual(self.java(self.gdir), self.key())
        # an imported build's generated profile replaces the APK's of that title, also where only one of the two has a patches.py
        own = self.t / 'generated'; own.mkdir()
        (own / 'game.tsv').write_text('# Provisional game profile\n' + PROFILE + 'provisional\t1\n')
        self.assertEqual(self.java(self.gdir, own), self.key(own))
        (own / 'patches.py').write_text('# its own patches\n')
        self.assertEqual(self.java(self.gdir, own), self.key(own))


if __name__ == '__main__':
    unittest.main()
