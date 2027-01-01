"""The launcher's shader states (platform/android/SHADERS.md "Launcher states for shaders"): why the shader layer does not let a game with no library play now (ShaderState.layerOff),
the "Shaders needed" words with the player's way forward for each cause (ShaderState.neededText), the layer's folder check (ShaderLibs.layerWritable: no folder, no layer, so the
game is not treated as one that builds its shaders as it plays), and Import a library's check of a picked dmsh_vk.lib (ShaderLibs.importProblem), on the JVM with
app/src/jvmtest's ShaderStateJvmTest; and LibraryUpdateTest for unfinished updates. No game files; the JVM part is skipped without a JDK."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
import launcher_src
sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'app/tests')]; import prepare  # noqa: F401 (its folders)
from shader_split import SOURCE_PAIRS_RULE  # noqa: E402

WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
import shader_library as delta   # noqa: E402
import versions   # noqa: E402
from test_shader_library import spirv, write_lib   # noqa: E402

J = launcher_src.APP
MAIN = J / 'main/java/dev/nxnative/android'
SRC = [MAIN / f'{n}.java' for n in ('ShaderState', 'ShaderLibs', 'Pace')]
TEST = J / 'jvmtest/java/dev/nxnative/android/ShaderStateJvmTest.java'
GAME = '040074A01BF12000'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Jvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(cls.tmp / 'classes'), str(WORDS), *map(str, SRC), str(TEST)], check=True, capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def java(self, *a):
        return subprocess.run(['java', '-cp', str(self.tmp / 'classes'), 'dev.nxnative.android.ShaderStateJvmTest', *map(str, a)], check=True, capture_output=True, text=True).stdout.strip()

    def test_stage_search_only_for_libraries_with_those_stages(self):
        lib = self.tmp / 'pairs/dmsh_vk.lib'
        rule = lib.with_name('source-programs.rule')
        write_lib(lib, 'abcdef012345', shaders=[(f'{i:016x}', [spirv(10, 1)], b'') for i in range(1, 6)], codec=0)
        data = bytearray(lib.read_bytes())
        self.assertEqual(self.java('pairs', lib), 'true')   # no rule, as before
        for old in ('3', 'broken'):
            rule.write_text(old + '\n')
            self.assertEqual(self.java('pairs', lib), 'true')
        rule.write_text('4\n')
        for stage in (0, 4, 5, 6, 7, 1, 2, 3):
            with self.subTest(stage=stage):
                data[128 + 4 * delta.ENTRY.size + 16] = stage
                lib.write_bytes(data)
                self.assertEqual(self.java('pairs', lib), str(stage in (1, 2, 3)).lower())
                self.assertEqual(lib.read_bytes(), data)
        self.assertEqual(int(self.java('rule')), SOURCE_PAIRS_RULE)
        for current in ('5', '6'):
            rule.write_text(current + '\n')
            self.assertEqual(self.java('pairs', lib), 'false')
        rule.write_text('4\n')
        lib.write_bytes(data[:-1])
        self.assertEqual(self.java('pairs', lib), 'false')

    def test_layer_off(self):
        self.assertEqual(self.java('off', GAME, 1, '-', 1), 'off NONE')
        self.assertEqual(self.java('off', '0100000000010000', 1, '-', 1), 'off NONE', 'Maxwell shaders can be built while playing')
        self.assertEqual(self.java('off', '0200000000010000', 1, '-', 1), 'off PLATFORM')
        self.assertEqual(self.java('off', GAME, 0, 'DM_VK_LAYER=0', 0), 'off SWITCH', 'the switch first: the page shows it')
        self.assertEqual(self.java('off', GAME, 1, 'DM_X=1\\nDM_VK_LAYER=0', 1), 'off ENV')
        self.assertEqual(self.java('off', GAME, 1, 'DM_VK_LAYER=1', 0), 'off UNWRITABLE')

    def test_needed_text(self):
        """Every cause names what the player can do: the switch's path, the line's, the folder; then Prepare shaders for a dump, Import a library for any other file"""
        t = self.java('needed', 'SWITCH', 0, 1)
        self.assertIn('Shaders while playing is off', t); self.assertIn('the game page › Performance › Advanced › Shaders while playing', t)
        self.assertIn('Prepare shaders makes them from your dump (about 9-40 minutes)', t)
        t = self.java('needed', 'ENV', 0, 0)
        self.assertIn('DM_VK_LAYER=0', t); self.assertIn('Extra environment', t); self.assertIn('Import a library', t); self.assertNotIn('Prepare shaders', t)
        t = self.java('needed', 'UNWRITABLE', 0, 1)
        self.assertIn('can be written', t); self.assertIn('Files and mods › Folders', t)
        t = self.java('needed', 'SWITCH', 1, 1)
        self.assertIn('need making again', t); self.assertNotIn('Shaders while playing', t, 'the layer cannot fill a library of this version: the switch is no way forward')
        t = self.java('needed', 'NONE', 0, 0)
        self.assertIn('prepare/pack/pack_android.py', t); self.assertIn('Files and mods › Import pack', t)

    def test_on_demand_text(self):
        row, note = self.java('ondemand', 1).split('\t')
        self.assertIn('Build all', row); self.assertIn('Settings › Free up space', row); self.assertIn('Build all', note); self.assertNotIn('Prepare again', row + note)
        row, note = self.java('ondemand', 0).split('\t')
        self.assertNotIn('Build all', row + note, 'not a dump: no Build all on its page'); self.assertIn('Import a library', row); self.assertIn('Import a library', note)

    def test_need(self):
        """Shaders are the player's choice whenever the game plays without them; required only when nothing plays (no library the host plays, the layer does not cover it).
        The trigger (2026-11-21): a code update of Fire Emblem Fortune's Weave (`04007EF01F8AE000`) whose pack held only older libraries translated all 16,888 shaders"""
        n = lambda covered, older, code, shaders: self.java('need', covered, older, code, shaders)
        for c in (0, 1):
            for o in (0, 1):
                self.assertEqual(n(c, o, 0, 0), 'need NOTHING')
                self.assertEqual(n(c, o, 1, 0), 'need CODE_ONLY')
        self.assertEqual(n(1, 0, 1, 1), 'need CODE_SHADERS_OPTIONAL', 'covered, no library: code only, shaders offered')
        self.assertEqual(n(0, 1, 1, 1), 'need CODE_SHADERS_OPTIONAL', 'an older library plays: a code update keeps it (the bug)')
        self.assertEqual(n(1, 1, 1, 1), 'need CODE_SHADERS_OPTIONAL')
        self.assertEqual(n(1, 0, 0, 1), 'need SHADERS_OPTIONAL')
        self.assertEqual(n(0, 1, 0, 1), 'need SHADERS_OPTIONAL')
        self.assertEqual(n(0, 0, 1, 1), 'need CODE_AND_SHADERS', 'nothing plays: the shaders are required')
        self.assertEqual(n(0, 0, 0, 1), 'need SHADERS')

    def test_skip_shaders(self):
        """Finish without shaders: when the game plays without the set and the job makes something the pack lacks"""
        k = lambda c, o, r, p: self.java('skip', c, o, r, p)
        self.assertEqual(k(1, 0, 1, 0), 'skip true', 'a whole Prepare of a covered game')
        self.assertEqual(k(0, 1, 1, 1), 'skip true', 'a code update of a pack with an older library')
        self.assertEqual(k(1, 1, 0, 1), 'skip false', 'a shaders-only update of a pack that plays: just pause it')
        self.assertEqual(k(1, 0, 0, 0), 'skip true', 'covered, the pack does not play yet')
        self.assertEqual(k(0, 0, 1, 0), 'skip false', 'nothing plays without the shaders')

    def test_start_before_the_whole_set(self):
        """A game with no bundled profile starts after its shader scan when its set is large, as a bundled one does; the layer needs what the scan published"""
        e = lambda c, f, n: self.java('early', c, f, n)
        self.assertEqual(e(1, 1, 259989), 'early true', 'Metroid Prime 4: more than ten hours of translation')
        self.assertEqual(e(1, 1, 3001), 'early true'); self.assertEqual(e(1, 1, 3000), 'early false', 'minutes: the whole set, no pop-in')
        self.assertEqual(e(0, 1, 259989), 'early false', 'the layer is off: nothing would build them')
        self.assertEqual(e(1, 0, 259989), 'early false', 'Build all from the game page: what the player asked for')
        i = lambda g, s: self.java('inputs', g, s)
        self.assertEqual(i(0, '-'), 'inputs true'); self.assertEqual(i(1, 'a1b2'), 'inputs true')
        self.assertEqual(i(1, 'empty'), 'inputs false', 'before the scan'); self.assertEqual(i(1, '-'), 'inputs false')

    def test_layer_writable(self):
        """The pack's shaders/layer, else the temporary folder's shader_layer; nothing is made by the check"""
        d = self.tmp / 'w'; pack = d / 'pack'; temp = d / 'temp/' / GAME
        pack.mkdir(parents=True)
        self.assertEqual(self.java('writable', pack, temp), 'writable true')
        self.assertFalse((pack / 'shaders').exists(), 'the check makes nothing')
        if os.geteuid() != 0:
            pack.chmod(0o555)
            try:
                self.assertEqual(self.java('writable', pack, temp), 'writable true', 'the temporary folder takes it')
                self.assertEqual(self.java('writable', pack, '-'), 'writable true', 'the temporary folder not known: the host\'s own fallback')
                d.chmod(0o555)
                try:
                    self.assertEqual(self.java('writable', pack, temp), 'writable false', 'neither can be written: the host would have no layer')
                finally:
                    d.chmod(0o755)
                (pack.parent / 'temp').mkdir(exist_ok=True)
                (pack.parent / 'temp').chmod(0o555)
                self.assertEqual(self.java('writable', pack, temp), 'writable false')
                (pack.parent / 'temp').chmod(0o755)
            finally:
                pack.chmod(0o755)
        (pack / 'shaders').write_text('a file, not a folder')
        self.assertEqual(self.java('writable', pack, temp), 'writable true', 'the temporary folder still takes it')

    def test_sample_declined(self):
        """The played older library is known stale only when this version's sample result declined that very library"""
        pack = self.tmp / 'dec'; old = pack / 'shaders/v-19662e4c4a25/dmsh_vk.lib'; cur = '5059bb97119b'
        old.parent.mkdir(parents=True); old.write_bytes(b'x')
        self.assertEqual(self.java('declined', pack, old, cur), 'declined false', 'no sample ran')
        res = pack / f'shaders/.sample-{cur}.json'
        res.write_text('{"accepted": false, "mismatches": 42, "old": "19662e4c4a25", "version": "5059bb97119b"}')
        self.assertEqual(self.java('declined', pack, old, cur), 'declined true')
        self.assertEqual(self.java('declined', pack, '-', cur), 'declined false', 'no older library plays')
        self.assertEqual(self.java('declined', pack, old, 'aaaaaaaaaaaa'), 'declined false', 'a result of another version')
        res.write_text('{"accepted": false, "old": "65883461079b"}')
        self.assertEqual(self.java('declined', pack, old, cur), 'declined false', 'the sample declined another library')
        res.write_text('{"accepted": true, "old": "19662e4c4a25"}')
        self.assertEqual(self.java('declined', pack, old, cur), 'declined false', 'accepted')

    def test_import_problem(self):
        d = self.tmp / 'imp'; abi = versions.LIBRARY; cur = '76b097613f15'; inp = '5dd843bed8d1'
        sh = [('00000000000000aa', [spirv(10, 1)], b'')]
        def lib(name, version, **k):
            p = d / name / 'dmsh_vk.lib'; write_lib(p, version, shaders=k.pop('shaders', sh), codec=0, **k); return p
        self.assertEqual(self.java('import', lib('own', cur, abi=abi), GAME, cur, abi, inp), f'import ok v-{cur}')
        self.assertEqual(self.java('import', lib('older', '111111111111', abi=abi), GAME, cur, abi, inp), 'import ok v-111111111111', 'an older version of this ABI plays')
        lib('compat', '674db0a4ff79', abi='674db0a4ff79')
        self.assertIn('cannot play', self.java('import', d / 'compat/dmsh_vk.lib', GAME, cur, abi, inp), 'another library version')
        self.assertIn('another game', self.java('import', lib('other', cur, abi=abi, game='0400000000001000'), GAME, cur, abi, inp))
        self.assertIn('before versioned', self.java('import', lib('legacy', '444444444444', abi=''), GAME, cur, abi, inp))
        self.assertIn('other shader tables', self.java('import', lib('inputs', cur, abi=abi, inputs='aaaaaaaaaaaa'), GAME, cur, abi, inp))
        self.assertEqual(self.java('import', d / 'inputs/dmsh_vk.lib', GAME, cur, abi, '-'), f'import ok v-{cur}', 'inputs not known: not refused for them')
        self.assertIn('no shaders', self.java('import', lib('empty', cur, abi=abi, shaders=()), GAME, cur, abi, inp))
        whole = lib('cut', cur, abi=abi).read_bytes()
        (d / 'cut/dmsh_vk.lib').write_bytes(whole[:len(whole) - 8])
        self.assertIn('cut short', self.java('import', d / 'cut/dmsh_vk.lib', GAME, cur, abi, inp))
        (d / 'junk').mkdir(); (d / 'junk/dmsh_vk.lib').write_bytes(b'PK\3\4' + bytes(200))
        self.assertIn('not a shader library', self.java('import', d / 'junk/dmsh_vk.lib', GAME, cur, abi, inp))
        bad = bytearray(whole); bad[24:40] = b'v-../../x'.ljust(16, b'\0')
        (d / 'badver').mkdir(); (d / 'badver/dmsh_vk.lib').write_bytes(bytes(bad))
        self.assertIn('no version', self.java('import', d / 'badver/dmsh_vk.lib', GAME, cur, abi, inp), 'the folder name comes from the header: only 12 hex digits')


if __name__ == '__main__':
    unittest.main()
