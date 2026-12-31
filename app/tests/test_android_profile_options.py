"""Profile option rows and environment variable generation (Profile.java with app/src/jvmtest's
ProfileOptionsJvmTest, and build.gradle's optionsOf). The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

REPO = Path(__file__).resolve().parents[2]
WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
SRC = launcher_src.APP / 'main/java/dev/nxnative/android/Profile.java'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/ProfileOptionsJvmTest.java'
OOT_TSV = REPO / 'titles/0400486024DEC000/game.tsv'

STUB = '''package dev.nxnative.android;
public final class BuildConfig {
    public static final String NX_FPS_PLANS = "";
    public static final String NX_PROFILES = "";
}
'''


class OptionTsv(unittest.TestCase):
    def test_oot_options_in_game_tsv(self):
        rows = [line.split('\t') for line in OOT_TSV.read_text(encoding='utf-8').splitlines() if line.startswith('option\t')]
        self.assertEqual(len(rows), 19)   # (Textures in storage removed 2026-12-08: the default for every game now)
        occ = next(r for r in rows if r[1] == 'DM_VK_OCCLUSION')
        self.assertIn('value=0', occ[4:])   # on writes 0: samples-passed reports not counted (Turnip recommendation)
        envs = [r[1].strip() for r in rows]
        self.assertEqual(envs[:4], ['DM_OOT_MAX_RESOLUTION', 'DM_OOT_TEXTURE_POOL_X2', 'DM_OOT_FPS_UNLOCK', 'DM_VK_OQ_SPLIT_PASS'])
        labels = [r[2].strip() for r in rows]
        self.assertEqual(labels[:4], ['Max resolution', 'Texture pool ×2', 'Unlocked frame rate', 'Keep cave walls (Qualcomm)'])
        # Check attributes
        max_res_attrs = [tok for col in rows[0][4:] for tok in col.split()]
        self.assertIn('restart', max_res_attrs)
        self.assertIn('implies=DM_OOT_TEXTURE_POOL_X2', max_res_attrs)
        self.assertIn('needs=OOT_PATCHES', max_res_attrs)

        # The in-game panel sends live options to the running game.
        cave = [tok for col in rows[3][4:] for tok in col.split()]
        self.assertIn('live', cave)
        self.assertNotIn('restart', cave)
        self.assertEqual([r[1] for r in rows if 'live' in ' '.join(r[4:]).split()], ['DM_VK_OQ_SPLIT_PASS', 'DM_VK_PUSH_DELTA'])

        pool_attrs = [tok for col in rows[1][4:] for tok in col.split()]
        self.assertIn('restart', pool_attrs)
        self.assertIn('needs=OOT_PATCHES', pool_attrs)

        fps_attrs = [tok for col in rows[2][4:] for tok in col.split()]
        self.assertIn('restart', fps_attrs)
        self.assertIn('needs=OOT_PATCHES', fps_attrs)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class ProfileOptionsJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            stub = Path(d) / 'BuildConfig.java'
            stub.write_text(STUB)
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(WORDS), str(SRC.with_name('Frontend.java')), str(SRC), str(SRC.with_name('VersionExtras.java')), str(SRC.with_name('Streams.java')), str(TEST), str(stub)],
                           check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.ProfileOptionsJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
