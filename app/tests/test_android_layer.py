"""The shader layer's app side (platform/android/SHADERS.md, Shaders the library lacks): LayerPending counts the requests the packer has not settled (the host's req/<key>.ctl files minus
built.tsv's keys; a failure settles for its own tools version only) and words the "Building shaders (N)" indicator; LayerGuard's safeguards (requests the prepared library has
are dropped, the quota, battery, workers) (JVM part, skipped without a JDK); the host, the watcher, the service, the player's switch and the game page are wired."""
import os
import struct
import shutil
import subprocess
import tempfile
import time
import unittest
from pathlib import Path
import javatext
import launcher_src
import prepare  # noqa: F401 (its folders)
import dmsh_chain

WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
J = launcher_src.APP
SRC = [J / f'main/java/dev/nxnative/android/{n}.java' for n in ('LayerPending', 'LayerDir', 'LayerGuard', 'LayerStatus', 'LayerLabel', 'ShaderLibs', 'LayerKept', 'Pace', 'ShaderFailures')] + [J / 'ondevice/java/dev/nxnative/android/PackLock.java']
TEST = J / 'jvmtest/java/dev/nxnative/android/LayerPendingJvmTest.java'


class Pending(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='layerpending_'))
        subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(cls.tmp / 'classes'), str(WORDS), *map(str, SRC), str(TEST)], check=True, capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def java(self, *a):
        r = subprocess.run(['java', '-Dstdout.encoding=UTF-8', '-cp', str(self.tmp / 'classes'), 'dev.nxnative.android.LayerPendingJvmTest', *map(str, a)], capture_output=True, text=True, encoding='utf-8')
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.rstrip('\n').split(' ', 1)[1]

    def test_background_verify_words(self):
        """The launcher's background verify on the game page and the Home tile (LayerStatus.verifyText): while it runs, what the packer's latest run found left
        (verify-left.json, LayerStatus.verifyLeft), whatever verify.json has counted meanwhile (it counts the paired pixel shaders too: the Thor's check of 2026-11-24 said
        "0 left" with half of it still to run), and no number once none is known to be left; "Shaders checked" once a count finds none left and some were checked;
        nothing when there is nothing to verify"""
        d = Path(tempfile.mkdtemp(prefix='verifyjson_'))
        try:
            v = d / 'verify.json'
            self.assertEqual(self.java('verifytext', v, 'false', 0, -1), '0 -')                         # not a kept library
            self.assertEqual(self.java('verifytext', v, 'true', 1753, 1753), '0 Checking shaders in the background: 1,753 left')
            self.assertEqual(self.java('verifytext', v, 'true', 'file', 1753), '0 Checking shaders')    # no count written yet (the caller then takes the start's)
            v.write_text('{"verified": 1645, "mismatched": 140}\n')
            self.assertEqual(self.java('verifytext', v, 'true', 'file=1310', 545), '1785 Checking shaders in the background: 1,310 left')   # more compared than the start counted: still 1,310 left
            self.assertEqual((d / 'verify-left.json').read_text(), '{"left": 1310}\n')
            self.assertEqual(self.java('verifytext', v, 'true', 'file=0', 545), '1785 Checking shaders')   # a running check never says "0 left"
            self.assertEqual(self.java('verifytext', v, 'false', 0, 1553), '1785 -')                    # some left, none running: nothing to say
            self.assertEqual(self.java('verifytext', v, 'false', 0, 0), '1785 Shaders checked')
            v.unlink()
            self.assertEqual(self.java('verifytext', v, 'false', 0, 0), '0 -')                          # none to verify and none checked
        finally:
            shutil.rmtree(d, ignore_errors=True)
        main = launcher_src.APP / 'main/java/dev/nxnative/android'
        od = (launcher_src.APP / 'ondevice/java/dev/nxnative/android/Ondevice.java').read_text(encoding='utf-8')
        self.assertIn('verifyCounted.put(key, left);', od); self.assertIn('LayerStatus.verifyLeft(new File(vj.getParentFile(), LayerStatus.VERIFY_LEFT))', od)
        self.assertIn('LayerStatus.writeVerifyLeft(new File(root, "lib/v-" + version), left);', (launcher_src.APP / 'ondevice/java/dev/nxnative/android/LayerService.java').read_text(encoding='utf-8'))
        self.assertIn('Ondevice.verifyWanted(pack)', (main / 'GameChecks.java').read_text(encoding='utf-8'))
        self.assertIn('keptVerifyRow(a, content, g, again)', (main / 'GameSettings.java').read_text(encoding='utf-8'))

    def test_pending(self):
        d = Path(tempfile.mkdtemp(prefix='layerroot_'))
        try:
            self.assertEqual(self.java('pending', d), '0 ')   # no request folder
            (d / 'req').mkdir()
            for k in ('1111111111111111', '2222222222222222', '3333333333333333'): (d / 'req' / f'{k}.ctl').write_bytes(b'x'); (d / 'req' / f'{k}.code').write_bytes(b'y')
            (d / 'req' / 'pairs.tsv').write_text('x')
            self.assertEqual(self.java('pending', d), '3 1111111111111111,2222222222222222,3333333333333333')
            (d / 'built.tsv').write_text('1111111111111111\tok\n3333333333333333\tfail\nbad line\n')
            self.assertEqual(self.java('pending', d), '1 2222222222222222')
            # each version's own list (lib/v-<V>/built.tsv): another version's rows settle nothing here, and the shared list counts only its rows of this version
            self.assertEqual(self.java('pending', d, 'aaaaaaaaaaaa'), '3 1111111111111111,2222222222222222,3333333333333333')
            (d / 'lib/v-aaaaaaaaaaaa').mkdir(parents=True); (d / 'lib/v-aaaaaaaaaaaa/built.tsv').write_text('2222222222222222\tok\taaaaaaaaaaaa\n')
            (d / 'lib/v-bbbbbbbbbbbb').mkdir(parents=True); (d / 'lib/v-bbbbbbbbbbbb/built.tsv').write_text('1111111111111111\tok\tbbbbbbbbbbbb\n3333333333333333\tok\tbbbbbbbbbbbb\n')
            self.assertEqual(self.java('pending', d, 'aaaaaaaaaaaa'), '2 1111111111111111,3333333333333333')
            self.assertEqual(self.java('pending', d, 'bbbbbbbbbbbb'), '1 2222222222222222')
            self.assertEqual(self.java('built', d, 'aaaaaaaaaaaa'), '1'); self.assertEqual(self.java('built', d, 'bbbbbbbbbbbb'), '2')
            with (d / 'lib/v-aaaaaaaaaaaa/built.tsv').open('a') as f:
                f.write('1111111111111111\tok\taaaaaaaaaaaa\t{"local":[64,1,1],"shared":0}\n')
            self.assertEqual(self.java('pending', d, 'aaaaaaaaaaaa'), '1 3333333333333333')
            self.assertEqual(self.java('built', d, 'aaaaaaaaaaaa'), '2')
        finally: shutil.rmtree(d, ignore_errors=True)

    def test_new_pair_of_settled_keys(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            req = root / 'req'
            req.mkdir()
            vs, ps, version = '1' * 16, '2' * 16, 'a' * 12
            for key in (vs, ps):
                (req / (key + '.ctl')).touch()
            pairs = req / 'pairs.tsv'
            pair = f'{vs}\t{ps}\n'
            pairs.write_text(pair)
            built = root / 'lib' / ('v-' + version) / 'built.tsv'
            built.parent.mkdir(parents=True)
            rows = f'{vs}\tok\t{version}\n{ps}\tfail\t{version}\n'
            self.assertEqual(self.java('scan', root, version), '2 0 0 0')
            built.write_text(rows)
            self.assertEqual(self.java('scan', root, version), '1 1 2 0')
            built.write_text('#pairs\t34\n' + rows)
            self.assertEqual(self.java('scan', root, version), '0 1 2 34')
            self.assertEqual(self.java('pending', root, version), '0 ')
            self.assertEqual(self.java('scan', root, 'b' * 12), '2 0 0 0')
            pairs.write_text(pair * 2)
            self.assertEqual(self.java('scan', root, version), '1 1 2 34')
            built.write_text('#pairs\t68\n' + rows)
            self.assertEqual(self.java('scan', root, version), '0 1 2 68')
            pairs.unlink()
            self.assertEqual(self.java('scan', root, version), '1 1 2 68')
            built.write_text('#pairs\t0\n' + rows)
            self.assertEqual(self.java('scan', root, version), '0 1 2 0')

    def test_layer_folder_in_pack(self):
        d = Path(tempfile.mkdtemp(prefix='layerdir_'))
        try:
            pack, temp = d / 'pack', d / 'temp'
            pack.mkdir(); temp.mkdir()
            self.assertEqual(self.java('resolve', pack, temp), f'{pack}/shaders/layer in-pack')
            self.assertTrue((pack / 'shaders/layer').is_dir())
            # an older layer folder in the game's temporary folder moves into an empty pack one
            (temp / 'shader_layer/req').mkdir(parents=True); (temp / 'shader_layer/req/1111111111111111.ctl').write_bytes(b'x')
            self.assertEqual(self.java('resolve', pack, temp), f'{pack}/shaders/layer in-pack')
            self.assertTrue((pack / 'shaders/layer/req/1111111111111111.ctl').is_file())
            self.assertFalse((temp / 'shader_layer').exists())
            # one the pack already has wins: the older one is left alone
            (temp / 'shader_layer').mkdir()
            (temp / 'shader_layer/x').write_bytes(b'x')
            self.java('resolve', pack, temp)
            self.assertTrue((temp / 'shader_layer/x').is_file())
            self.assertTrue((pack / 'shaders/layer/req/1111111111111111.ctl').is_file())
            # a pack that cannot take it: the temporary folder, as before
            ro = d / 'ro'; (ro / 'shaders').mkdir(parents=True); (ro / 'shaders').chmod(0o500)
            try:
                if not os.access(ro / 'shaders', os.W_OK):
                    self.assertEqual(self.java('resolve', ro, temp), f'{temp}/shader_layer temp')
            finally: (ro / 'shaders').chmod(0o700)
        finally: shutil.rmtree(d, ignore_errors=True)

    def test_tidy_versions(self):
        d = Path(tempfile.mkdtemp(prefix='layertidy_'))
        g = 1 << 30
        try:
            self.assertEqual(self.java('tidy', d, 'aaaaaaaaaaaa'), '')   # no libraries
            other = d / 'lib/v-bbbbbbbbbbbb'; (other / 'results').mkdir(parents=True); (other / 'dmsh_vk.lib').write_bytes(b'old'); (other / 'results/k.r').write_bytes(b'r')
            (other / 'built.tsv').write_text('1111111111111111\tok\tbbbbbbbbbbbb\n')
            mine = d / 'lib/v-aaaaaaaaaaaa'; mine.mkdir(); (mine / 'dmsh_vk.lib').write_bytes(b'new')
            # another version's layer (an older APK's, or the other app's sharing the pack folder) touched lately, the folder within the quota: kept whole
            self.assertEqual(self.java('tidy', d, 'aaaaaaaaaaaa', 100 * g, int(__import__('time').time() * 1000)), '')
            self.assertTrue((other / 'dmsh_vk.lib').is_file()); self.assertTrue((other / 'built.tsv').is_file()); self.assertTrue((other / 'results/k.r').is_file())
            # untouched for more than 30 days: removed whole
            later = int(__import__('time').time() * 1000) + 31 * 24 * 3600 * 1000
            self.assertIn("removed 1 other version's layer, unused for 30 days", self.java('tidy', d, 'aaaaaaaaaaaa', 100 * g, later))
            self.assertFalse(other.exists()); self.assertTrue((mine / 'dmsh_vk.lib').is_file())
            # the whole folder past this version's quota (no space left on the volume): other versions go, the oldest first; this version's never
            for v, t in (('v-cccccccccccc', 100), ('v-dddddddddddd', 200)):
                (d / 'lib' / v).mkdir(); (d / 'lib' / v / 'dmsh_vk.lib').write_bytes(b'x' * 10); os.utime(d / 'lib' / v / 'dmsh_vk.lib', (t, t)); os.utime(d / 'lib' / v, (t, t))
            now = 300 * 1000
            self.assertIn('past its quota', self.java('tidy', d, 'aaaaaaaaaaaa', 0, now))
            self.assertEqual(sorted(p.name for p in (d / 'lib').iterdir()), ['v-aaaaaaaaaaaa'])
            # a build runs (its marker is fresh): nothing is touched
            (d / 'lib/v-eeeeeeeeeeee').mkdir(); (d / '.building').write_bytes(b'')
            self.assertEqual(self.java('tidy', d, 'aaaaaaaaaaaa', 0, int((d / '.building').stat().st_mtime * 1000) + 1000), '')
            self.assertTrue((d / 'lib/v-eeeeeeeeeeee').is_dir())
        finally: shutil.rmtree(d, ignore_errors=True)

    def test_text(self):
        self.assertEqual(self.java('text', 4), 'Building shaders (4)')

    def test_label(self):
        self.assertEqual(self.java('label', 0, '-', 'true'), '-')   # settled: the label clears, never "0"
        self.assertEqual(self.java('label', 0, 'battery low', 'true'), '-')
        self.assertEqual(self.java('label', 7, '-', 'false'), 'Starting shader build (7)')   # requests, no run asked for yet
        self.assertEqual(self.java('label', 7, '-', 'true'), 'Building shaders (7)')
        self.assertEqual(self.java('label', 7, 'battery low', 'true'), 'Shader build paused (battery low) \u00b7 7 waiting')
        self.assertEqual(self.java('label', 3, 'storage', 'false'), 'Shader build paused (storage) \u00b7 3 waiting')

    def test_label_choices(self):   # Off, Number only, Full text: the paused message is said in all three, the build is not the label's business
        self.assertEqual(self.java('shown', 0, 635, '-', 'true', 'true'), '-')   # Off: hidden
        self.assertEqual(self.java('shown', 1, 635, '-', 'true', 'true'), '635')   # Number only
        self.assertEqual(self.java('shown', 2, 635, '-', 'true', 'true'), 'Building shaders (635)')
        for mode in (0, 1, 2):   # a build that waits for the phone (battery, storage) is always said
            self.assertEqual(self.java('shown', mode, 635, 'battery low', 'true', 'false'), 'Shader build paused (battery low) \u00b7 635 waiting', mode)
            self.assertEqual(self.java('shown', mode, 3, 'storage', 'true', 'false'), 'Shader build paused (storage) \u00b7 3 waiting', mode)
            self.assertEqual(self.java('shown', mode, 0, '-', 'true', 'true'), '-', mode)   # nothing pending: nothing, never 0

    def test_label_off_still_builds(self):   # the label is what is drawn; whether shaders are built never reads it
        for mode in (0, 1, 2):
            shown = self.java('shown', mode, 40, '-', 'true', 'false')
            self.assertEqual(shown, {0: '-', 1: '40', 2: 'Building shaders (40)'}[mode])
            self.assertEqual(self.java('due', 40, 'false', 'false', '-', 'false', 100000, 0, 5000), 'true', mode)   # the same decision under every label
        # what does stop a build: nothing waiting, given up, the layer full, a low battery, a run in progress, the wait since the last ask; heat is not on the list
        self.assertEqual(self.java('due', 0, 'false', 'false', '-', 'false', 100000, 0, 5000), 'false')
        self.assertEqual(self.java('due', 40, 'true', 'false', '-', 'false', 100000, 0, 5000), 'false')
        self.assertEqual(self.java('due', 40, 'false', 'true', '-', 'false', 100000, 0, 5000), 'false')
        self.assertEqual(self.java('due', 40, 'false', 'false', 'battery low', 'false', 100000, 0, 5000), 'false')
        self.assertEqual(self.java('due', 40, 'false', 'false', '-', 'true', 100000, 0, 5000), 'false')
        self.assertEqual(self.java('due', 40, 'false', 'false', '-', 'false', 3000, 0, 5000), 'false')

    def test_killed_run_is_not_empty(self):   # lmkd kills the packer during a game's boot: not an empty run (no slow retry), the give-up counts kills on their own
        self.assertEqual(self.java('runcounts', 0, 0, 'true', 'false', 0, -1), '0 0')   # the first run
        self.assertEqual(self.java('runcounts', 0, 0, 'false', 'false', 5, 5), '1 0')   # ended, settled none: an empty run
        self.assertEqual(self.java('runcounts', 0, 0, 'false', 'true', 5, 5), '0 1')    # killed: not empty
        self.assertEqual(self.java('runcounts', 2, 3, 'false', 'true', 5, 5), '2 4')    # killed again: the empty count kept, the kills go on
        self.assertEqual(self.java('runcounts', 2, 3, 'false', 'false', 5, 5), '3 0')   # an empty run ends the kills in a row
        self.assertEqual(self.java('runcounts', 2, 3, 'false', 'true', 9, 5), '0 0')    # settled some: both cleared

    def test_kills_back_off(self):   # each kill in a row doubles the wait (5, 10, 20, 40, 60 s): 70 s of a boot's kills cost a few starts, not the twelve of the give-up
        self.assertEqual([self.java('retrywait', 0, k) for k in range(7)], [str(w) for w in (5000, 10000, 20000, 40000, 60000, 60000, 60000)])
        self.assertEqual(self.java('retrywait', 1, 0), '30000')   # an empty run: the slow retry
        self.assertEqual(self.java('retrywait', 2, 3), '30000')
        lw = (J / 'main/java/dev/nxnative/android/LayerWatch.java').read_text(encoding='utf-8')
        self.assertIn('long wait = LayerStatus.retryWait(emptyRuns, killedRuns, RETRY_MS, RETRY_SLOW_MS);', lw)

    def test_label_wired(self):   # the watcher builds independently of its top-right HUD line
        main = J / 'main/java/dev/nxnative/android'
        lw, ga = (main / 'LayerWatch.java').read_text(encoding='utf-8'), (main / 'PrepareOverlay.java').read_text(encoding='utf-8')
        self.assertIn('String label = gaveUp ? null : LayerStatus.shown(Prefs.layerLabel(ctx), n,', lw); self.assertIn('shown.show(label)', lw)   # computed on the work thread, shown on the main thread
        self.assertIn('new HandlerThread("nxlayer-watch")', lw, 'the tick reads the request folder off the main thread (it delivers the controller input)')
        self.assertLess(lw.index('LayerStatus.shown('), lw.index('if (LayerStatus.buildDue('), 'the label is decided before, and apart from, the build condition')
        self.assertNotIn('LayerStatus.shown', (main / 'GameActivity.java').read_text())
        self.assertNotIn('LayerStatus.shown', ga.split('private void layerShow')[0])
        show = ga.split('private void layerShow(String text)')[1].split('private void skipShow')[0]
        with (main / 'Overlay.java').open(encoding='utf-8') as source:
            overlay = source.read()
        self.assertIn('Compiling shaders', show)
        self.assertIn('stats.tick(layerMessage)', ga)
        self.assertIn('Native.prepareProgress()', overlay)
        self.assertIn('R.string.building_pipelines', overlay)
        self.assertEqual(javatext.english()[0]['building_pipelines'], 'Building pipelines · %1$s')
        self.assertIn('line(s, layerMessage)', overlay)
        self.assertNotIn('overlayItem', show)
        self.assertIn('Setting.SHADER_LABEL.set(act, w)', (main / 'SidePanel.java').read_text(encoding='utf-8'))
        self.assertIn('Setting.SHADER_LABEL.set(a, w)', (main / 'SettingsPage.java').read_text(encoding='utf-8'))

    def test_label_honest(self):
        # "Building shaders" only while the packer builds; between runs that settled nothing the label says it waits and when it tries again
        self.assertEqual(self.java('label2', 635, '-', 'true', 'true', 0), 'Building shaders (635)')
        self.assertEqual(self.java('label2', 635, '-', 'true', 'false', 0), 'Building shaders (635)')   # (the few seconds between two runs that settled some)
        self.assertEqual(self.java('label2', 635, '-', 'true', 'false', 24), 'Shader build waiting (635) \u00b7 next try in 24 s')
        self.assertEqual(self.java('label2', 635, '-', 'true', 'true', 24), 'Building shaders (635)')   # a run that builds is never "waiting"
        self.assertEqual(self.java('label2', 9, '-', 'false', 'false', 0), 'Starting shader build (9)')

    def test_last_timing(self):
        d = Path(tempfile.mkdtemp(prefix='layertiming_'))
        try:
            self.assertEqual(self.java('timing', d / 'none.log'), '-')
            (d / 'layer.log').write_text('progress 1 2 translate\nshader_layer timing: 5 shaders in 2.0 s\nother\nshader_layer timing: 9 shaders in 3.0 s, setup 1.0 s\nexit\n')
            self.assertEqual(self.java('timing', d / 'layer.log'), 'shader_layer timing: 9 shaders in 3.0 s, setup 1.0 s')   # the last one: logcat gets one line per run
            (d / 'big.log').write_text('shader_layer timing: old\n' + 'x' * 70000 + '\n'); self.assertEqual(self.java('timing', d / 'big.log'), '-')
        finally: shutil.rmtree(d, ignore_errors=True)

    def test_stale_marker(self):
        d = Path(tempfile.mkdtemp(prefix='layerstale_'))
        try:
            (d / '.building').write_text('4242\tdev.nxnative.android\n')
            now = int((d / '.building').stat().st_mtime * 1000) + 1000
            # this app's marker with a process that is gone (force-stop): not building at once, however fresh the marker is
            self.assertEqual(self.java('building-own', d, now, 'dev.nxnative.android', 'dead'), 'false')
            self.assertEqual(self.java('building-own', d, now, 'dev.nxnative.android', 'alive'), 'true')
            # an other app's marker (its pid is not ours to see): the time rule alone
            self.assertEqual(self.java('building-own', d, now, 'dev.nxnative.android.play', 'dead'), 'true')
            self.assertEqual(self.java('building-own', d, now + 4 * 60000, 'dev.nxnative.android', 'alive'), 'false')   # (a live pid with a stale marker is not a build)
            self.assertEqual(self.java('clear-stale', d, now, 'dev.nxnative.android', 'alive'), 'false'); self.assertTrue((d / '.building').exists())
            self.assertEqual(self.java('clear-stale', d, now, 'dev.nxnative.android', 'dead'), 'true'); self.assertFalse((d / '.building').exists())
            (d / '.building').write_bytes(b'')   # an older marker without a pid: the time rule
            self.assertEqual(self.java('building-own', d, int((d / '.building').stat().st_mtime * 1000) + 1000, 'dev.nxnative.android', 'dead'), 'true')
        finally: shutil.rmtree(d, ignore_errors=True)

    def test_panel_line(self):
        self.assertEqual(self.java('line', 'true', 'true', 0, 0, '-', 'false'), 'All shaders ready')
        self.assertEqual(self.java('line', 'true', 'false', 1234, 0, '-', 'false'), 'Shaders: built while playing \u00b7 1,234 built \u00b7 none waiting')
        self.assertEqual(self.java('line', 'true', 'false', 12, 5, '-', 'false'), 'Shaders: built while playing \u00b7 12 built \u00b7 5 waiting')
        self.assertEqual(self.java('line', 'true', 'true', 0, 5, '-', 'false'), 'Shaders: built while playing \u00b7 5 waiting')
        self.assertEqual(self.java('line', 'true', 'false', 12, 5, 'battery low', 'false'), 'Shaders: built while playing \u00b7 12 built \u00b7 5 waiting \u00b7 paused (battery low)')
        self.assertEqual(self.java('line', 'true', 'false', 12, 5, 'battery low', 'true'), 'Shaders: built while playing \u00b7 12 built \u00b7 5 waiting \u00b7 stopped (the shader builder could not run)')
        self.assertIn('off for this run', self.java('line', 'false', 'false', 0, 0, '-', 'false'))

    def test_panel_after_the_last_request(self):
        # Run the watcher's snapshot and the game's panel line together, with a prepared library.
        watch = (WORDS.parent / 'LayerWatch.java').read_text()
        game = (WORDS.parent / 'PrepareOverlay.java').read_bytes().decode()
        fields = watch[watch.index('    private volatile int nPending'):watch.index('    /** root:')]
        read = watch[watch.index('    int pending()'):watch.index('    static final String EXTRA_BUILD')]
        publish = watch[watch.index('        nPending = n;'):watch.index('        long wait = LayerStatus.retryWait')]
        line = game[game.index('    String layerLine()'):game.rindex('}')]
        code = '''package dev.nxnative.android;
import java.io.File;
import java.nio.file.Files;
class Panel {
    static class Watch {
        FIELDS
        READ
        void scan(File root) {
            LayerPending.Scan scan = new LayerPending.Scan(root, "abc", LayerPending.requested(root));
            int n = scan.work(); boolean gaveUp = false, full = false; String paused = null;
            PUBLISH
        }
    }
    static class Offline {
        int done = 7, total = 7, skipped;
        Offline now(Panel p, String title, String build) { return this; }
        String detail() { return ""; }
        boolean lacks() { return skipped > 0; }
        boolean allBuilt() { return done == total && !lacks(); }
    }
    static class Stats { Offline offline; String pipelineDetails() { return null; } }
    static class Native { static long[] cache; static long[] computeCacheReport() { return cache; } }
    static class Tx { static String s(int key, Object... args) { return ""; } }
    static class R { static class string { static int prepare_gpu_wait_game, compute_cache_report, common_system; } }
    static class BuildConfig { static String NX_DMSH_VK_CHAIN = "abc"; }
    String runDriverLine = "driver";
    boolean runLibrary = true, runLayer = true;
    Panel act = this;
    static class GameEnv { static String runProfileKey; }
    String titleId() { return "game"; }
    Stats stats = new Stats(); Watch layer = new Watch();
    LINE
    public static void main(String[] args) throws Exception {
        File root = new File(args[0]), req = new File(root, "req"), lib = new File(root, "lib/v-abc");
        assert req.mkdir() && lib.mkdirs();
        String a = "1111111111111111", b = "2222222222222222";
        assert new File(req, a + ".ctl").createNewFile() && new File(req, b + ".ctl").createNewFile();
        File rows = new File(lib, "built.tsv");
        Panel p = new Panel();
        p.stats.offline = new Offline();
        String before = p.layerLine();   // first scan has not returned
        for (String v : new String[]{"abc", "old", null}) {
            Files.writeString(rows.toPath(), a+"\\tok\\tabc\\n"+b+(v == null ? "\\tok\\tabc" : "\\tfail\\t"+v)+"\\n");
            p.layer.scan(root);
            String status = p.layerLine().trim();
            if ("abc".equals(v)) assert !status.contains("All shaders ready") : "after failure: " + status;
            System.out.println(status);
        }
        assert !before.contains("All shaders ready") : before;
        Native.cache = new long[]{1, 0, 0, 0, 0, 1};   // the last line of the same panel reports a failed pipeline
        String live = p.layerLine();
        assert !live.contains("All shaders ready") : live;
        Native.cache = null;
        p.stats.offline.skipped = 2;
        System.out.println(p.layerLine().trim());
        p.stats.offline = null;
        System.out.println(p.layerLine().trim());
    }
}'''
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'Panel.java'
            src.write_text(code.replace('FIELDS', fields).replace('READ', read).replace('PUBLISH', publish).replace('LINE', line))
            cp = str(self.tmp / 'classes')
            subprocess.run(['javac', '-cp', cp, '-d', d, str(src)], check=True)
            out = subprocess.check_output(['java', '-ea', '-cp', d + os.pathsep + cp, 'dev.nxnative.android.Panel', d], text=True)
            self.assertEqual(out.splitlines(), ['Shaders: built while playing · 1 built · 1 failed · 0 waiting',
                             'Shaders: built while playing · 1 built · 1 waiting', 'All shaders ready',
                             'No shaders waiting', 'No shaders waiting'])
            # Check Details separately so the status regression can also run against a panel without this button.
            details = Path(d) / 'Details.java'
            details.write_text('''package dev.nxnative.android;
import java.io.File;
import java.nio.file.Files;
class Details extends Panel {
    public static void main(String[] args) throws Exception {
        File root = new File(args[0]), rows = new File(root, "lib/v-abc/built.tsv");
        Panel p = new Panel();
        p.stats.offline = new Offline();
        String key = "2222222222222222";
        for (String row : new String[]{"fail\\tabc", "fail\\told", "ok\\tabc"}) {
            Files.writeString(rows.toPath(), key+"\\t"+row+"\\n");
            p.layer.scan(root);
            assert p.layerIssue() == "fail\\tabc".equals(row);
            if (p.layerIssue()) assert p.layerDetails().contains(key+"\\tfail\\tabc");
        }
        p.stats.offline.skipped = 2;
        assert p.layerIssue() && p.layerDetails().contains("driver");
        p.stats.offline.skipped = 0;
        Native.cache = new long[]{1, 0, 0, 0, 0, 1};
        p.layerLine();
        assert p.layerIssue();
    }
}''')
            cp = d + os.pathsep + cp
            subprocess.run(['javac', '-cp', cp, '-d', d, str(details)], check=True)
            subprocess.run(['java', '-ea', '-cp', cp, 'dev.nxnative.android.Details', d], check=True)

    def test_failures_once_per_version(self):
        d = Path(tempfile.mkdtemp(prefix='layerfail_'))
        try:
            (d / 'req').mkdir()
            for k in ('1111111111111111', '2222222222222222', '3333333333333333', '4444444444444444'): (d / 'req' / f'{k}.ctl').write_bytes(b'x')
            (d / 'built.tsv').write_text('1111111111111111\tok\tbbbbbbbbbbbb\n2222222222222222\tfail\taaaaaaaaaaaa\n3333333333333333\tfail\tbbbbbbbbbbbb\n4444444444444444\tfail\n')
            # the older shared list: only this version's rows count. Its failure settles; another version's row (ok or failed, or one without a version) does not:
            # that shader is not in this version's library, so it is built (a failure tried once more)
            self.assertEqual(self.java('pending', d, 'aaaaaaaaaaaa'), '3 1111111111111111,3333333333333333,4444444444444444')
            self.assertEqual(self.java('settled', d, 'aaaaaaaaaaaa'), '1')
            # the version's own list: every row of it is that version's
            (d / 'lib/v-aaaaaaaaaaaa').mkdir(parents=True); (d / 'lib/v-aaaaaaaaaaaa/built.tsv').write_text('1111111111111111\tok\taaaaaaaaaaaa\n2222222222222222\tfail\taaaaaaaaaaaa\n')
            self.assertEqual(self.java('pending', d, 'aaaaaaaaaaaa'), '2 3333333333333333,4444444444444444')
            self.assertEqual(self.java('settled', d, 'aaaaaaaaaaaa'), '2')
            self.assertEqual(self.java('pending', d), '0 ')   # no version: every row settles (the older rule)
            self.assertEqual(self.java('built', d), '1')
            self.assertEqual(self.java('building', d, 10 ** 13), 'false')
            (d / '.building').write_bytes(b'')
            now = int((d / '.building').stat().st_mtime * 1000)
            self.assertEqual(self.java('building', d, now + 1000), 'true')
            self.assertEqual(self.java('building', d, now + 2 * 60 * 1000), 'true')   # (the service touches it every 30 s while it builds)
            self.assertEqual(self.java('building', d, now + 4 * 60 * 1000), 'false')   # a packer killed mid-build leaves the marker: it stops counting within minutes
        finally: shutil.rmtree(d, ignore_errors=True)

    @staticmethod
    def library(path, game, keys):
        """A dmsh_vk.lib with only its header and its entries (sorted by key as a number; the key little-endian at each entry's start)"""
        ks = sorted(int(k, 16) for k in keys)
        h = bytearray(128); struct.pack_into('<II', h, 0, 0x4B56534D, 1); h[40:56] = game.encode().ljust(16, b'\0'); struct.pack_into('<II', h, 72, len(ks), 128)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(bytes(h) + b''.join(struct.pack('<Q', k) + bytes(56) for k in ks))

    @staticmethod
    def without_image_slot(lib, keys):
        """Makes the library's entries of keys compute shaders with two bindings: a storage buffer, and an image tied to no slot (dmsh_abi_vk.h)"""
        d = bytearray(lib.read_bytes())
        n, = struct.unpack_from('<I', d, 72)
        struct.pack_into('<II', d, 80, 2, len(d))
        for i in range(n):
            if struct.unpack_from('<Q', d, 128 + 64 * i)[0] in {int(k, 16) for k in keys}: struct.pack_into('<BBHIIH', d, 128 + 64 * i + 16, 5, 1, 0, 0, 0, 2)
        lib.write_bytes(bytes(d) + struct.pack('<BBHBB18x', 5, 7, 0, 0, 1) + struct.pack('<BBHBB18x', 10, 3, 1, 0, 8))

    def test_drop_keeps_a_compute_shader_without_its_image(self):
        # The host takes the prepared library to lack it, so its request stays; dropped, the next build would take it out of the layer again
        with tempfile.TemporaryDirectory() as tmp:
            layer, lib, game = Path(tmp) / 'layer', Path(tmp) / 'pack/dmsh_vk.lib', '0000000000000001'
            (layer / 'req').mkdir(parents=True)
            image, other = '1' * 16, 'f' * 16
            for k in (image, other): (layer / f'req/{k}.ctl').touch()
            self.library(lib, game, (image, other)); self.without_image_slot(lib, [image])
            self.assertEqual(self.java('drop', layer, lib, game), '1')
            self.assertEqual([p.stem for p in (layer / 'req').glob('*.ctl')], [image])

    def test_another_converter_goes_over_a_library_that_lacks_shaders(self):
        with tempfile.TemporaryDirectory() as tmp:
            lib = Path(tmp) / 'v-a/dmsh_vk.lib'; lost = lib.with_name('failed.tsv')
            keys = [f'{i:016x}' for i in range(1, 5001)]   # (more than one read of the table)
            self.library(lib, '0000000000000001', keys)
            dmsh_chain.write_stamp(str(lib.parent), '0000000000000001', 'abcdef012345')
            self.assertEqual(self.java('again', lib, 'new'), 'false')   # a whole library
            lost.write_text('00000000000000aa\tcs\ttranslation failed\twhy\n')
            self.assertEqual(self.java('again', lib, 'new'), 'true')
            stamp = lib.with_name('inputs.tsv'); now = stamp.read_text()
            stamp.write_text(now.replace('prepare/shaders/', 'dm/gfx/tools/'))   # as every version up to 2.0.5: the hashes of a build that is none of the releases match nothing here, all shaders would be made again
            self.assertEqual([self.java('again', lib, 'new', by) for by in ('app 1.3.4-dev', 'app 2.0.5', 'app 2.0.0', 'app 2.0.6', '')],
                             ['false', 'true', 'true', 'false', 'false'])   # prepare_shaders.py knows what 2.0.0 to 2.0.5 wrote
            stamp.unlink(); self.assertEqual(self.java('again', lib, 'new'), 'false')
            stamp.write_text(now)
            self.java('tried', lib, 'new')
            self.assertEqual([self.java('again', lib, c) for c in ('new', 'newer')], ['false', 'true'])   # once for each converter
            lost.unlink()
            self.assertEqual(self.java('again', lib, 'newer'), 'false')
            self.without_image_slot(lib, keys[-1:])
            self.assertEqual([self.java('again', lib, c) for c in ('new', 'newer')], ['false', 'true'])

    def test_another_app_version_builds_again_what_a_failure_shaped(self):
        # The vertex shader drawn with a failed pixel shader was built without its inputs; a compute shader built without its image did not fail
        with tempfile.TemporaryDirectory() as tmp:
            root, v = Path(tmp), 'aaaaaaaaaaaa'
            vs, ps, image, vs2, ps2 = keys = [str(i) * 16 for i in range(1, 6)]
            lib = root / f'lib/v-{v}'
            (lib / 'results').mkdir(parents=True); (root / 'req').mkdir()
            for k in keys: (lib / f'results/{k}.r').touch()
            (root / 'req/pairs.tsv').write_text(f'{vs}\t{ps}\n{vs2}\t{ps2}\n')
            (lib / 'built.tsv').write_text(''.join(f'{k}\t{"fail" if k == ps else "ok"}\t{v}\n' for k in keys))
            self.library(lib / 'dmsh_vk.lib', '0000000000000001', (vs, image, vs2, ps2)); self.without_image_slot(lib / 'dmsh_vk.lib', [image])
            self.assertEqual(self.java('retry', root, v, 945, int(time.time() * 1000)), '2')
            self.assertEqual((lib / 'built.tsv').read_text(), f'{vs2}\tok\t{v}\n{ps2}\tok\t{v}\n')
            self.assertEqual({p.stem for p in (lib / 'results').iterdir()}, {vs2, ps2})

    def test_another_app_version_tries_failures_again(self):
        # Once per app version, never during a build; what was built, and the count of pairs read, stay
        d = Path(tempfile.mkdtemp(prefix='layerretry_'))
        self.addCleanup(shutil.rmtree, d, ignore_errors=True)
        ok, bad, v = '1' * 16, '2' * 16, 'aaaaaaaaaaaa'
        lib = d / f'lib/v-{v}'
        (lib / 'results').mkdir(parents=True)
        for k in (ok, bad): (lib / f'results/{k}.r').write_bytes(b'r')
        rows = f'#pairs\t32\n{ok}\tok\t{v}\n'
        (lib / 'built.tsv').write_text(rows + f'{bad}\tfail\t{v}\n')
        now = int(time.time() * 1000)
        (d / '.building').write_text('')
        self.assertEqual(self.java('retry', d, v, 945, now), '0')
        (d / '.building').unlink()
        self.assertEqual(self.java('retry', d, v, 945, now), '1')
        self.assertEqual((lib / 'built.tsv').read_text(), rows)
        self.assertEqual([p.name for p in (lib / 'results').iterdir()], [f'{ok}.r'])
        (lib / 'built.tsv').write_text(rows + f'{bad}\tfail\t{v}\n')   # it failed with this app too
        self.assertEqual(self.java('retry', d, v, 945, now), '0')
        self.assertEqual(self.java('retry', d, v, 946, now), '1')

    def test_mesh_only_pixel_needs_its_vertex_request(self):
        with tempfile.TemporaryDirectory() as tmp:
            layer = Path(tmp) / 'layer'
            req = layer / 'req'
            req.mkdir(parents=True)
            v, p, m, other = [f'{i:016x}' for i in (1, 2, 3, 4)]
            for k in (v, p, m, other):
                (req / f'{k}.ctl').write_bytes(b'x')
                (req / f'{k}.code').write_bytes(b'y')
            (req / 'pairs.tsv').write_text(f'{v}\t{p}\n{m}\t{other}\n')
            lib, game = Path(tmp) / 'pack/dmsh_vk.lib', '0000000000000001'
            self.library(lib, game, (v, p, m, other))
            data = bytearray(lib.read_bytes())
            # dmsh_vk_entry stage, module count, flags. Only a per-primitive pixel requires a vertex variant, and its mesh program is no vertex program.
            for i, stage, flags in [(1, 4, 8192), (2, 7, 8192), (3, 4, 8192)]:
                struct.pack_into('<BBH', data, 128 + i * 64 + 16, stage, 1, flags)
            lib.write_bytes(data)
            self.assertEqual(self.java('drop', layer, lib, game), '2')
            self.assertEqual({p.stem for p in req.glob('*.ctl')}, {v, p})
            self.assertEqual({p.stem for p in req.glob('*.code')}, {v, p})
            struct.pack_into('<H', data, 128 + 64 + 18, 16384)
            lib.write_bytes(data)
            self.assertEqual(self.java('drop', layer, lib, game), '2')

    def test_link_request_overrides_library_coverage(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            req = root / 'req'
            req.mkdir()
            v, p, a, b = keys = [f'{i:016x}' for i in range(1, 5)]
            for k in keys:
                (req / f'{k}.ctl').touch()
                (req / f'{k}.code').touch()
            lib, game = root / 'pack/dmsh_vk.lib', '0000000000000001'
            self.library(lib, game, keys)
            pairs = req / 'pairs.tsv'
            pairs.write_text(f'{v}\t{p}\n{a}\t{b}\tother\n{a}\t{b}\tlink\t\n{a}\tbad\tlink\n')
            self.assertEqual(self.java('scan', root, 'v1', lib, game), '0 0 0 0')
            with pairs.open('a') as f: f.write(f'{v}\t{p}\tlink\n')
            self.assertEqual(self.java('scan', root, 'v1', lib, game), '2 0 0 0')
            self.assertEqual(self.java('toverify', root, lib, game, 'v1'), f'{a},{b}')
            self.assertEqual(self.java('drop', root, lib, game), '2')
            for ext in ('ctl', 'code'):
                self.assertEqual({f.stem for f in req.glob('*.' + ext)}, {v, p})

    def test_repair_preserves_every_pixel_of_its_vertex(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            req = root / 'req'
            req.mkdir()
            v, old, new, other, separate = keys = [f'{i:016x}' for i in range(1, 6)]
            lib, game = root / 'pack/dmsh_vk.lib', '0000000000000001'
            self.library(lib, game, keys)
            for k in keys:
                (req / f'{k}.ctl').touch()
                (req / f'{k}.code').touch()
            (req / 'pairs.tsv').write_text(f'{v}\t{old}\n{other}\t{old}\n{v}\t{new}\tlink\n{other}\t{separate}\n')
            self.assertEqual(self.java('toverify', root, lib, game, 'v1'), f'{other},{separate}')
            self.assertEqual(self.java('scan', root, 'v1', lib, game), '3 0 0 0')
            self.assertEqual(self.java('drop', root, lib, game), '2')
            self.assertEqual({f.stem for f in req.glob('*.ctl')}, {v, old, new})

    def test_drop_covered(self):
        d = Path(tempfile.mkdtemp(prefix='layerdrop_'))
        try:
            game = '040074A01BF12000'
            r = d / 'layer/req'; r.mkdir(parents=True)
            keys = ['00000000000000a1', '00000000000000b2', 'f0000000000000c3', 'f0000000000000d4', '00000000000000e5']
            for k in keys: (r / f'{k}.ctl').write_bytes(b'x'); (r / f'{k}.code').write_bytes(b'y')
            # the library has a1, b2, c3, d4 (c3 and d4 above 2^63: unsigned order) and not e5; d4 is e5's program's vertex shader: it stays
            (r / 'pairs.tsv').write_text('00000000000000a1\t00000000000000b2\nf0000000000000d4\t00000000000000e5\nshort\n')
            lib = d / 'pack/shaders/v-x/dmsh_vk.lib'
            self.library(lib, game, ['00000000000000a1', '00000000000000b2', 'f0000000000000c3', 'f0000000000000d4', '0000000000000001', 'ffffffffffffffff'])
            self.assertEqual(self.java('drop', d / 'layer', lib, '0400C3F00006E000'), '0')   # another game's library: nothing
            self.assertEqual(self.java('drop', d / 'layer', lib, game), '3')
            self.assertEqual(sorted(p.name for p in r.glob('*.ctl')), ['00000000000000e5.ctl', 'f0000000000000d4.ctl'])
            self.assertFalse((r / '00000000000000a1.code').exists()); self.assertTrue((r / 'pairs.tsv').is_file())
            self.assertEqual(self.java('drop', d / 'layer', d / 'none.lib', game), '0')   # no library
            (d / 'cut.lib').write_bytes(lib.read_bytes()[:150])
            self.assertEqual(self.java('drop', d / 'layer', d / 'cut.lib', game), '0')   # a library cut short is not read
        finally: shutil.rmtree(d, ignore_errors=True)

    def test_kept_library(self):
        """A library a sample kept (its folder holds sampled-keep.json): its requests are not dropped at the start, and the ones that only verify its entries are told from the missing
        ones: the library has the key, the layer has not built it, and no request paired with it is one the library lacks"""
        d = Path(tempfile.mkdtemp(prefix='layerkept_'))
        try:
            game = '040074A01BF12000'; a, b, c, m, p = '00000000000000a1', '00000000000000b2', 'f0000000000000c3', '00000000000000e5', '00000000000000f6'
            r = d / 'layer/req'; r.mkdir(parents=True)
            for k in (a, b, c, m, p): (r / f'{k}.ctl').write_bytes(b'x'); (r / f'{k}.code').write_bytes(b'y')
            lib = d / 'pack/shaders/v-x/dmsh_vk.lib'; self.library(lib, game, [a, b, c, p])   # m is missing from the library; p is its pixel mate's vertex shader
            (r / 'pairs.tsv').write_text(f'{p}\t{m}\n{a}\t{b}\n')
            self.assertEqual(self.java('kept', lib), 'false')
            self.assertEqual(self.java('verifyonly', d / 'layer', lib, game), 'true ' + ','.join(sorted([a, b, c])), 'p is paired with a missing shader: an ordinary request; m is missing')
            (d / 'layer/lib/v-v1').mkdir(parents=True); (d / 'layer/lib/v-v1/built.tsv').write_text(f'{a}\tok\tv1\n')
            self.assertEqual(self.java('verifyonly', d / 'layer', lib, game, 'v1'), 'true ' + ','.join(sorted([b, c])), 'a built one is the layer\'s: not verified again')
            self.assertEqual(self.java('verifyonly', d / 'layer', d / 'none.lib', game), 'false ', 'no library read: nothing is verify-only')
            (d / 'layer/lib/v-v1/built.tsv').write_text(f'{a}\tok\tv1\n{c}\tfail\tv1\n')
            self.assertEqual(self.java('toverify', d / 'layer', lib, game, 'v1'), b, 'what is left to verify: a failure of this version settles its request (the background verify counts these)')
            table = d / 'layer/lib/v-v1/built.tsv'
            table.write_text(''.join(f'{k}\tok\tv1\n' for k in (a, b, c, p, m)))
            self.assertEqual(self.java('toverify', d / 'layer', lib, game, 'v1'), '', 'a fully settled title needs no verification')
            table.write_text(''.join(f'{k}\tok\tv1\n' for k in (a, b, c, m)))
            self.assertEqual(self.java('toverify', d / 'layer', lib, game, 'v1'), '', 'a settled missing mate still makes p a real build')
            (lib.parent / 'sampled-keep.json').write_text('{}')
            self.assertEqual(self.java('kept', lib), 'true')
            self.assertEqual(self.java('drop', d / 'layer', lib, game), '0', 'a kept library: the requests are the verification, none is dropped')
            self.assertEqual(len(list(r.glob('*.ctl'))), 5)
            self.assertEqual(self.java('keptverifies', lib), 'true', 'a sampled keep is verified')
            # A library kept through a known transition is this version's by the table's contract: nothing is verified, and the requests it covers go as a prepared library's do
            (lib.parent / 'sampled-keep.json').write_text('{"kind": "known-transition", "old": "5059bb97119b", "from_chain": "5059bb97119b", "version": "a0229957fa6d", "sample": 0}')
            self.assertEqual(self.java('kept', lib), 'true'); self.assertEqual(self.java('keptverifies', lib), 'false')
            self.assertEqual(self.java('drop', d / 'layer', lib, game), '3', 'the three requests the library covers and no missing mate holds')
            self.assertEqual(sorted(f.name[:16] for f in r.glob('*.ctl')), sorted([m, p]))
        finally: shutil.rmtree(d, ignore_errors=True)

    def test_verifier_budget(self):
        """Played shader verification yields to the battery, current load and a reserve above Android's kill threshold."""
        def pause(idle=True, running=False, screen=True, power_save=False, charging=True,
                  low=False, available=4096, threshold=512):
            return self.java('checkpause', idle, running, screen, power_save, charging, low, available, threshold)
        self.assertEqual(pause(), '-')
        self.assertEqual(pause(charging=False), 'unplugged')
        self.assertEqual(pause(idle=False, charging=False), '-', 'initial sample may run on battery')
        self.assertEqual(pause(available=1535), 'memory')
        self.assertEqual(pause(available=1536), '-')
        self.assertEqual(pause(running=True, available=1100), '-', 'room for the one worker already running')
        for args in ({'low': True}, {'available': 1023}, {'available': 196},
                     {'screen': False}, {'power_save': True}):
            for idle in (False, True):
                self.assertNotEqual(pause(idle, True, **args), '-', args)

    def test_verify_cadence(self):
        """A game, a stop, a Prepare job, pressure or no remaining work ends idle verification."""
        stop = lambda game='false', asked='false', job='false', pause='-', full='false', left=100, none='false': self.java('idlestop', game, asked, job, pause, full, left, none)
        self.assertEqual(stop(), '-', 'no game, much left, a calm phone: the next run goes')
        self.assertEqual(stop(game='true'), 'a game runs')
        self.assertEqual(stop(asked='true'), 'the launcher stopped it')
        self.assertEqual(stop(job='true'), 'a Prepare job starts')
        self.assertEqual(stop(pause='battery low'), 'battery low')
        self.assertEqual(stop(full='true'), 'storage')
        self.assertEqual(stop(left=0), 'nothing left to verify')
        self.assertEqual(stop(none='true'), 'the last run verified none')
        self.assertEqual(stop(game='true', left=0), 'a game runs', 'a game wins over every other reason')

    @staticmethod
    def whole_library(path, game, keys, abi=b'abcdef012345', cut=0):
        """A dmsh_vk.lib as the host checks it: header, entries (one module each), module table, blob; cut: bytes taken off its end"""
        ks = sorted(int(k, 16) for k in keys); n = len(ks)
        eo = 128; mo = eo + 64 * n; bo = mo + 16 * n; blob = 32 * n
        h = bytearray(128); struct.pack_into('<II', h, 0, 0x4B56534D, 1); h[24:36] = b'0123456789ab'; h[40:56] = game.encode().ljust(16, b'\0')
        struct.pack_into('<IIIIIIQQ', h, 72, n, eo, 0, bo, n, mo, bo, blob); h[116:128] = abi
        ents = b''.join(struct.pack('<QQBBHII', k, 0, 4, 1, 0, i, 0) + bytes(64 - 28) for i, k in enumerate(ks))
        mods = b''.join(struct.pack('<IIIBBH', 32 * i, 32, 32, 0, 0, 0) for i in range(n))
        data = bytes(h) + ents + mods + b'\x03\x02\x23\x07' * (blob // 4)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data[:len(data) - cut])

    def test_host_library_is_whole(self):
        """A library cut short is refused by the host (vka_shlib_check: blob out of the file): the launcher does not take it as the host's library, so dropCovered keeps the
        requests it lists, and the next library the host would play is taken instead"""
        d = Path(tempfile.mkdtemp(prefix='layerwhole_'))
        try:
            game, cur, abi = '040074A01BF12000', 'aaaaaaaaaaaa', 'abcdef012345'
            keys = ['00000000000000a1', '00000000000000b2']
            own = d / f'pack/shaders/v-{cur}/dmsh_vk.lib'
            self.whole_library(own, game, keys)
            self.assertEqual(self.java('structure', own), 'ok')
            self.assertEqual(self.java('host', d / 'pack', game, cur, abi), f'host {own}'.split(' ', 1)[1])
            self.whole_library(own, game, keys, cut=8)
            self.assertEqual(self.java('structure', own), 'blob out of the file')
            self.assertEqual(self.java('host', d / 'pack', game, cur, abi), '-')
            older = d / 'pack/shaders/v-bbbbbbbbbbbb/dmsh_vk.lib'; self.whole_library(older, game, keys)
            self.assertEqual(self.java('host', d / 'pack', game, cur, abi), str(older))   # the host goes on to the next library it plays
            r = d / 'layer/req'; r.mkdir(parents=True)
            for k in keys: (r / f'{k}.ctl').write_bytes(b'x')
            self.assertEqual(self.java('drop', d / 'layer', own, game), '0')   # dropCovered does not take a library cut short either
            b = bytearray(older.read_bytes()); struct.pack_into('<Q', b, 128 + 64, 0); older.write_bytes(bytes(b))   # (the second entry's key: 0, out of order)
            self.assertIn('out of order', self.java('structure', older))
            b = bytearray(own.read_bytes() + bytes(8)); struct.pack_into('<I', b, 128 + 128 + 16 + 8, 4000); own.write_bytes(bytes(b))   # the second module's stored bytes past the blob
            self.assertEqual(self.java('structure', own), 'module 1 past the blob')
        finally: shutil.rmtree(d, ignore_errors=True)

    def test_pack_lock(self):
        self.assertEqual(self.java('lock'), 'ok')

    def test_packer_binding_lasts_only_through_active_work(self):
        self.assertEqual(self.java('cores'), 'ok')

    def test_quota_pause_procs(self):
        g, m = 1 << 30, 1 << 20
        self.assertEqual(self.java('quota', 0, 100 * g, 0), str(2 * g))   # at least 2 GB
        self.assertEqual(self.java('quota', 3 * g, 100 * g, 1 * g), str(9 * g // 2))   # room for a whole layer of its library: library, results and the next library (4.5 times it)
        self.assertEqual(self.java('quota', 500 * m, 1 * g, 0), str(500 * m + g - g))   # the volume keeps 1 GB free: only the free space stops it
        self.assertEqual(self.java('quota', 3 * g, 2 * g, 1 * g), str(5 * g - g))
        self.assertEqual(self.java('quota', 10 * g, 50 * g, 20 * g), str(60 * g - 3 * g))   # (a twentieth of what it can have kept free, when that is more than 1 GB)
        self.assertEqual(self.java('quota', 100, 0, 0), '0')
        d = Path(tempfile.mkdtemp(prefix='layerusage_'))
        try:
            (d / 'req').mkdir(); (d / 'req/a.ctl').write_bytes(b'x' * 100); (d / 'lib/v-x/results').mkdir(parents=True); (d / 'lib/v-x/dmsh_vk.lib').write_bytes(b'y' * 1000)
            (d / 'lib/v-x/results/k.r').write_bytes(b'r' * 10)
            (d / 'lib/v-old/results').mkdir(parents=True); (d / 'lib/v-old/dmsh_vk.lib').write_bytes(b'o' * 5000); (d / 'lib/v-old/results/k.r').write_bytes(b'r' * 5000)
            self.assertEqual(self.java('usage', d), '11110')
            self.assertEqual(self.java('usage', d, 'x'), '1110')   # another version's folder is not this version's quota: an APK update never blocks the game
            # the game page's note: written past the quota, read only while the phone still has no room for it
            self.assertEqual(self.java('full', d, 'x', 100 * g), '-')
            self.java('notefull', d, 3 * g // 2, g)
            self.assertEqual(self.java('full', d, 'x', 0), f'{3 * g // 2} {g // 2}')
            self.assertEqual(self.java('full', d, 'x', 100 * g), '-')   # freed space since: no note shown
            self.java('notefull', d, g, 2 * g); self.assertFalse((d / '.quota').exists())
        finally: shutil.rmtree(d, ignore_errors=True)
        t = self.java('storage', 3 * g, 2 * g, 'false', 'true')
        self.assertIn('3,072 MB', t); self.assertIn('Import a library', t); self.assertIn('Build all', t); self.assertIn('Shader cache built while playing', t); self.assertIn('may not show', t)
        self.assertNotIn('Build all', self.java('storage', 3 * g, 2 * g, 'true', 'false'))
        self.assertIn('storage: free space on the phone, or Import a library', self.java('line', 'true', 'false', 12, 5, 'storage', 'false'))
        self.assertEqual(self.java('pause', 15, 'false'), '-')
        self.assertEqual(self.java('pause', 14, 'false'), 'Shader build paused (battery low)')
        self.assertEqual(self.java('pause', 14, 'true'), '-')
        self.assertEqual(self.java('pause', -2147483648, 'false'), '-')   # unknown battery
        for cores, pending, workers in ((8, 10, 2), (4, 10, 1), (6, 31, 2), (6, 32, 3), (12, 1000, 3), (4, 1000, 1)):
            self.assertEqual(self.java('procs', cores, pending), str(workers))

    def test_tidy_removes_unfinished_library(self):
        d = Path(tempfile.mkdtemp(prefix='layertmp_'))
        try:
            (d / 'lib/v-aaaaaaaaaaaa').mkdir(parents=True); (d / 'lib/v-aaaaaaaaaaaa/dmsh_vk.lib.tmp').write_bytes(b'half')
            (d / '.building').write_bytes(b'')
            self.java('tidy', d, 'aaaaaaaaaaaa')
            self.assertTrue((d / 'lib/v-aaaaaaaaaaaa/dmsh_vk.lib.tmp').exists())   # a build is running: its file
            (d / '.building').unlink()
            self.java('tidy', d, 'aaaaaaaaaaaa')
            self.assertFalse((d / 'lib/v-aaaaaaaaaaaa/dmsh_vk.lib.tmp').exists())
        finally: shutil.rmtree(d, ignore_errors=True)


def setUpModule():
    javatext.install()   # the launcher text is in strings.xml: this module reads the Java source with its English


def tearDownModule():
    javatext.uninstall()


if __name__ == '__main__':
    unittest.main()
