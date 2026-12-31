"""The launcher's shader states (platform/android/SHADERS.md "Launcher states for shaders"): why the shader layer does not let a game with no library play now (ShaderState.layerOff),
the "Shaders needed" words with the player's way forward for each cause (ShaderState.neededText), the layer's folder check (ShaderLibs.layerWritable: no folder, no layer, so the
game is not treated as one that builds its shaders as it plays), and Import a library's check of a picked dmsh_vk.lib (ShaderLibs.importProblem), on the JVM with
app/src/jvmtest's ShaderStateJvmTest; and the wiring of the fixes in the launcher's sources. No game files; the JVM part is skipped without a JDK."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
import launcher_src
sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'app/tests')]; import prepare  # noqa: F401 (its folders)
import javatext  # noqa: E402

WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
import shader_library as delta   # noqa: E402
import versions   # noqa: E402
from test_shader_library import spirv, write_lib   # noqa: E402

J = launcher_src.APP
MAIN = J / 'main/java/dev/nxnative/android'
SRC = [MAIN / f'{n}.java' for n in ('ShaderState', 'ShaderLibs', 'Pace')]
TEST = J / 'jvmtest/java/dev/nxnative/android/ShaderStateJvmTest.java'
GAME = '040074A01BF12000'


def read(p): return p.read_text(encoding='utf-8')


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class PlayDuringAnUpdate(unittest.TestCase):
    """Which library a start takes while an update is unfinished (PackCheck.olderWhileBuilding): the one its pipelines are built for. PRAGMATA, 2026-12-24: a code update that
    translated the shaders again made a start take a library two versions old, build its pipelines in play and replace the finished ones"""
    STUBS = '''
import java.io.File;
class Context {}
class Job {
    boolean gpu, recheck, keeps, had; String state = "paused", built; int next;
    boolean preparesGpu() { return true; } boolean gpuComplete() { return gpu; } boolean gpuRecheck() { return recheck; } String state() { return state; }
    boolean keepsShaders() { return keeps; } boolean hadLibrary() { return had; } String oldBuilt() { return built; } int next() { return next; }
}
class Pack {
    static String problem; static String libraryProblem(File d, String t) { return problem; }
    static File olderLibrary(File d, String t) { return new File("shaders/v-old/dmsh_vk.lib"); }
}
class ComputeProgress { static boolean once; static boolean builtOnce(Context c, File d, String t) { return once; } }
class Check {
    static Job job; static Job jobOf(Context c, File d, File g, String t) { return job; }
    METHOD
    static boolean older() { return olderWhileBuilding(null, null, null, "") != null; }
    static void is(boolean want, String what) { if (older() != want) throw new AssertionError(what); }
    public static void main(String[] a) {
        ComputeProgress.once = true;
        job = null; is(false, "no update");
        job = new Job(); job.next = 3; job.had = true; is(false, "all shaders again, the pack's library is of this version and built: PRAGMATA");
        job.next = -1; is(false, "the same, put into the pack");
        job.had = false; job.next = 4; is(false, "the pack step has not said that the new one is in");
        job.next = -1; is(true, "a new library in the pack, the driver's record still the older one's");
        ComputeProgress.once = false; is(false, "the older one was never built");
        job.built = "v-old"; is(true, "the new one's pass runs"); job.had = true; job.keeps = true; is(true, "and a code update came in between");
        job.built = "v-other"; is(false, "another one was the built one");
        job.built = "v-old"; job.gpu = true; is(false, "complete"); job.gpu = false; job.state = "failed"; is(false, "failed");
        job.state = "paused"; Pack.problem = "missing"; is(false, "the new one is not there: the host takes the older by itself");
    }
}
'''

    def test_choice(self):
        s = read(MAIN / 'PackCheck.java')
        at = s.index('static File olderWhileBuilding(')
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'Check.java').write_text(self.STUBS.replace('METHOD', s[at:s.index('\n    }', at) + 6]), encoding='utf-8')
            subprocess.run(['javac', '-d', d, str(Path(d) / 'Check.java')], check=True)
            subprocess.run(['java', '-cp', d, 'Check'], check=True)


class Wiring(unittest.TestCase):

    def test_optional_shaders_wiring(self):
        """Ondevice.checked decides with ShaderState.need; a code update of a pack that plays keeps its library (code only, shaders recommended); an automatic update
        never starts a whole Prepare nor a job the player paused"""
        od = read(J / 'ondevice/java/dev/nxnative/android/Ondevice.java'); ma = read(MAIN / 'MainActivity.java'); pack = read(MAIN / 'Pack.java')
        checked = od[od.index('void checked(Found f'):od.index('void askPrepare(')]
        self.assertIn('(again || r.buildKey != null) && !Boolean.TRUE.equals(f.code)', checked,
                      'adopting an imported build requires a current rewrite even on the first Prepare')
        self.assertIn('ShaderState.need(onLayer, older, code, shaders)', checked)
        self.assertNotIn('Pack.libraryOf(pd) == null) {', checked, 'the old rule: code only only for a covered pack with no library')
        self.assertIn('if (start) { adopt(r, pd, true, f.wantShaders); return; }', checked)
        self.assertIn('PrepareText.recommendText(minutes, builds)', checked)
        self.assertIn('if (card && !repair && need == ShaderState.Need.CODE_AND_SHADERS) return;', checked)
        self.assertIn('if (card && s.equals("paused") && "user".equals(j.reason())) return;', checked)
        # two games' updates after an app update: the second one joins the service's line, also behind a Prepare that was cut off, and is not "stopped"
        self.assertNotIn('if (card && occupied())', od)
        start = od[od.index('static boolean autoCodeUpdate('):][:700]
        self.assertIn('if (liningUp(a, dump) || dump.getPath().equals(active(a))) return true;', start); self.assertNotIn('occupied()', start)
        # Ocarina of Time on 829: the code was renewed by itself, the shaders then waited for a tap, and the driver's pass, which belongs to them, never ran ("Compute paused, 8%" in play)
        renew = od[od.index('static boolean shadersRenew('):od.index('static final java.util.Set<String> repairs')]
        for part in ('!Prefs.shaderUpdateDismissed(', 'Pack.sampledKeepCandidate(', 'ownPack(dump, packDir, titleId)', 'gameRunning(a) || !autoTried.add("shaders:"', 'panel.picked(dump, true, packDir, false, true);'):
            self.assertIn(part, renew)
        self.assertNotIn('withoutShaders(', renew)   # true of every pack whose code alone was renewed
        home = read(J / 'main/java/dev/nxnative/android/GameChecks.java')
        self.assertLess(home.index('Ondevice.autoShaderUpdate('), home.index('else if (offer) {'))
        # prepare-on-tap.txt (a test build that makes everything anew): none of the three starts by itself
        self.assertIn('!onTapOnly(c) &&', renew)
        self.assertIn('if (gpu != null && !held) Ondevice.queueGpuRecheck(a, gpu);', home)
        # a game held back is tapped: Home offers it, and the tap reaches the done job that lacks only the driver's pass
        offer = home[home.index('if (gpu != null && held && !verifying'):][:500]
        self.assertIn('Update graphics', offer)
        self.assertNotIn('Prepare game update', offer)
        self.assertIn('Ondevice.prepare(a, new File(g.gameDir), false)', offer)
        self.assertIn('&& (held || Pack.shadersKnownStale(', home)
        tapped = od[od.index('void checked(Found f'):]; tapped = tapped[tapped.index('j.needsPublishedGpuPass(a) && f.build == null'):][:300]
        self.assertIn('startService(j, card);', tapped); self.assertNotIn('confirm(', tapped)
        # a pack that is searched again: the search first, then the pass once. The pass alone used up the automatic start, and the search waited for the app's next start
        self.assertIn('if (same && !f.search && s.equals("done") && j.needsPublishedGpuPass(a)', od)
        skip = od[od.index('void skipShaders(Job j) {'):][:700]
        self.assertIn('Prefs.dismissShaderUpdate(', skip)
        service = read(J / 'ondevice/java/dev/nxnative/android/PackService.java')
        self.assertIn('PackPolicy.queueAutomatic(worker != null, !waiting.isEmpty(), remembered, path)', service)
        select = od[od.index('void select(Job next) {'):]
        self.assertIn('if (occupied()) return;', select[:120])   # an update that joins the line never takes the place of the job Home shows
        # a Prepare cut off by an app update keeps its place in the line: no other game's check starts (Home checked every game again every 2 s), and it goes on by itself
        self.assertIn('h.postDelayed(this::resumeCutOff, 2600);', od)
        self.assertIn('if (ran && !jobAlive && silentGpu == null) h.postDelayed(a::refresh, 1500);', od)   # one paused by the player: the others' updates start
        cut = od[od.index('private void resumeCutOff() {'):]
        self.assertIn('ACTION_RESUME_QUEUE', cut[:cut.index('void pause()')])
        self.assertIn('if (alive()) autoTried.remove("cut:" + active);', cut[:cut.index('void pause()')])   # and again if it is cut off again
        self.assertIn('if (activeSeen != null && !activeSeen.equals(active)) worked(new File(activeSeen));', od)   # a finished game leaves the line of those gone over again
        rule = lambda f, name: re.search(name + r' = (\d+)', launcher_src.path(f).read_text())[1]
        self.assertEqual(rule('app/src/main/java/dev/nxnative/android/ShaderLibs.java', 'PAIRS_RULE'), rule('prepare/shaders/shader_split.py', 'SOURCE_PAIRS_RULE'))
        self.assertIn('ShaderState.canSkipShaders(', od); self.assertIn('j.redoesCode()', od)
        self.assertIn('Ondevice.prepareShaders(this, new File(g.gameDir), true)', ma)
        self.assertIn('Pack.shaderUpdateAvailable(new File(g.packDir), g.titleId)', read(MAIN / 'GameSettings.java'))
        self.assertIn('j.o.put("redo_code", code);', read(J / 'ondevice/java/dev/nxnative/android/Job.java'))

    def test_texts(self):
        """Menu paths with ›, Prepare shaders as elsewhere, no Prepare again for a game the phone cannot prepare"""
        for f in ('ShaderState.java', 'PrepareText.java', 'GameSettings.java', 'PackUi.java', 'Folders.java'):
            t = read(MAIN / f)
            self.assertNotIn('Storage \\u203a Prepare again makes the whole set', t, f)
            self.assertNotIn('. the game page', t, f)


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


def setUpModule():
    javatext.install()   # the launcher text is in strings.xml: this module reads the Java source with its English


def tearDownModule():
    javatext.uninstall()


if __name__ == '__main__':
    unittest.main()
