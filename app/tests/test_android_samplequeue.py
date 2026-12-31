"""The launcher's queue of sampled-keep checks (platform/android/SHADERS.md "Sampled keep"; SampleQueue.java with app/src/jvmtest's SampleQueueJvmTest) and how Ondevice, LayerService and
MainActivity use it: one check at a time, a card for each, Play takes the lead, the phone is calm, no check starts in the app's first seconds. The JVM part is skipped without a JDK."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

J = launcher_src.APP
SRC = J / 'main/java/dev/nxnative/android/SampleQueue.java'
TEST = J / 'jvmtest/java/dev/nxnative/android/SampleQueueJvmTest.java'


def text(rel): return launcher_src.path(rel).read_text(encoding='utf-8')


class Wiring(unittest.TestCase):
    def test_the_queue_has_no_android_classes(self):
        self.assertNotRegex(SRC.read_text(encoding='utf-8'), r'import android\.')

    def test_the_card_words_name_no_old_library(self):
        for name in ('SampleQueue', 'PrepareText', 'MainActivity', 'GameChecks', 'GameGrid', 'StartGame', 'AddGames',
                     'GameFilesPage', 'SettingsPage', 'HomeDock', 'NxConvertUi'):
            rel = f'app/src/main/java/dev/nxnative/android/{name}.java'
            for ln in text(rel).splitlines():
                for lit in re.findall(r'"(?:[^"\\]|\\.)*"', ln.split('//')[0]):   # string literals only, not comments
                    if re.search(r'(older|old) librar', lit): self.fail(f'{rel}: {lit}')


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Queue(unittest.TestCase):
    def test_check_again_after_skip(self):
        """Run the game page actions and dispatch gate with a candidate and a controlled worker."""
        o = text('app/src/ondevice/java/dev/nxnative/android/Ondevice.java')

        def section(start, end):
            first = o.index(start)
            return o[first:o.index(end, first)]

        settings = text('app/src/main/java/dev/nxnative/android/GameSettings.java')
        rows = settings[settings.index('\n', settings.index('if (shadersNeeded(')):
                        settings.index('if (Ondevice.verifyText(')]
        tap = re.search(r'v -> \{ (Ondevice.sampleAgain\(.*?;) again.run', settings).group(1)
        source = '''
package dev.nxnative.android;
import java.io.*;
import java.util.*;
class Ondevice {
    static final SampleQueue SAMPLES = new SampleQueue();
    static final Map<String, SampleItem> sampleItems = new HashMap<>();
    static Context sampleCtx;
    static String sampleStopping, sampleHold, verifyRunning;
    static long sampleNotBefore;
    static boolean sampleSeen, playing, building;
    static int starts;

    static class Context {
        Context getApplicationContext() { return this; }
        String getPackageName() { return "test"; }
    }
    static class BuildConfig { static final String VERSION_NAME="1", NX_COMMIT="a", NX_DMSH_VK_CHAIN="v", APPLICATION_ID="test"; }
    static class Profile { static Profile of(String id) { return new Profile(); } }
    static class CopyPlan { static String otherApp(String p, String app) { return null; } }
    static class Pack {
        static File sampledKeepCandidate(File p, String id, String env) { return p; }
        static boolean shadersKnownStale(File p, String id) { return false; }
        static boolean shaderLayerFills(File p, String id, String env) { return true; }
    }
    static class NxPlayback { static boolean canPrepare(Context a, String id, File dump) { return true; } }
    static class Game { String gameDir="pack", packDir="pack", titleId="a"; }
    static Runnable retry;
    static boolean layerRow;
    static void shaderCheckSkippedRow(Context a, Object content, Game g, Runnable again) {
        retry = () -> { ''' + tap + ''' };
    }
    static void shadersOnDemandRow(Context a, Object content, Game g, Runnable again) { layerRow = true; }
    static void showRows(Context a, Object content, Game g, Runnable again) {
        ''' + rows + '''
    }
    static class Prefs { static String layerEnv(Context c, String id) { return ""; } }
    static class ShaderLibs {
        static String KNOWN_DIR="known", knownWhy;
        static boolean knownRecover(File p, String v, long t) { return false; }
    }
    static class LayerPending {
        static String selfPackage;
        static boolean building(File work, long now) { return building; }
    }
    static class LayerWatch { static String checkPause(Context c, boolean a, boolean b) { return null; } }
    static class SystemClock {
        static long elapsedRealtime() { return 60000; }
        static long uptimeMillis() { return 60000; }
    }
    static boolean isDump(File f) { return f.isDirectory(); }
    static boolean knownKeep(Context c, File p, File old) { return false; }
    static boolean busyNow() { return false; }
    static class ExitWatch { static boolean gameRunning(Context c) { return playing; } }
    static String holdText(String why) { return why; }
    static void samplePump(Context c) { sampleStep(c); }
    static boolean sampleAlive(SampleItem it) { return building; }
    static void sampleEnded(Context c, String k, SampleItem it) { SAMPLES.ended(k); }
    static void stopSample(Context c, String k) { sampleStopping = k; }
    static void startSample(Context c, String k, SampleItem it, File old) { starts++; }
    static void log(String tag, String text) {}
''' + section('private static final class SampleItem', 'static boolean sampling(') + section(
            'private static SampleQueue.Progress sampleProgress', 'private static void samplePump('
        ) + section(
            'private static void sampleStep(', 'private static boolean busyNow('
        ).replace('android.os.Process.getStartUptimeMillis()', '0') + section(
            'static boolean sampleSkipHolds(', 'static void sampleSkip('
        ) + section('static void sampleSkip(', '\n    }') + '''
    }

    public static void main(String[] args) throws Exception {
        Context c = new Context();
        File p = new File("pack"), other = new File("other");
        String k = p.getPath();
        new File(p, "shaders").mkdirs();
        new File(other, "shaders").mkdirs();
        SAMPLES.pause();
        assert sampledKeep(c, p, p, "a");
        sampleSkip(c, p);
        sampleSkip(c, other);
        assert sampleSkipHolds(p) && !sampledKeep(c, p, p, "a");
        showRows(c, null, new Game(), null);
        assert retry != null && layerRow : "Check again hidden by the layer row";
        retry.run();
        retry.run();
        assert SAMPLES.order().equals(Collections.singletonList(k)) : "Check again dropped the skipped pack";
        assert !sampleSkipHolds(p) && SAMPLES.paused() && starts == 0;
        assert sampleSkipHolds(other) && !sampledKeep(c, other, other, "b");
        SAMPLES.resume();
        playing = true;
        sampleStep(c);
        assert starts == 0;
        playing = false;
        sampleStep(c);
        assert starts == 1 && SAMPLES.isRunning(k);
        building = true;
        sampleSkip(c, p);
        sampleAgain(c, p, p, "a");
        assert SAMPLES.ahead(k) == 0 && starts == 1 : "lost retry while stopping";
        File resume = new File(sampleWork(p), SampleQueue.RESUME);
        resume.getParentFile().mkdirs();
        assert resume.createNewFile();
        building = false;
        sampleStep(c);
        assert starts == 1 && SAMPLES.ahead(k) == 0 : "retry ignored interruption backoff";
        assert resume.setLastModified(System.currentTimeMillis() - SampleQueue.BACKOFF_MS - 1000);
        sampleStep(c);
        assert starts == 2 && SAMPLES.isRunning(k);
        for (int i = 1; i <= SampleQueue.MAX_START_FAILURES; i++) {
            boolean failed = SAMPLES.startFailed(k, true);
            assert failed == (i == SampleQueue.MAX_START_FAILURES);
            if (failed) recordSkip(p, SampleQueue.FAILED);
            sampleStep(c);
        }
        assert !sampledKeep(c, p, p, "a") && sampleSkipHolds(p);
        sampleAgain(c, new File("gone"), p, "a");
        assert sampleSkipHolds(p) && !SAMPLES.any() : "invalid game lost its skip";
        sampleAgain(c, p, p, "a");
        assert SAMPLES.isRunning(k) && !SAMPLES.startFailed(k, true) : "no fresh retry budget";
        sampleStep(c);
        sampleStep(c);
        assert SAMPLES.tried(k);
        retry.run();
        assert !SAMPLES.any() && !sampledKeep(c, p, p, "a") : "stale callback retried a verdict";
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            java = Path(tmp) / 'Check.java'
            java.write_text(source)
            for cmd in (['javac', '-d', tmp, java, SRC], ['java', '-ea', '-cp', tmp, 'dev.nxnative.android.Ondevice']):
                result = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_rules(self):
        tmp = Path(tempfile.mkdtemp(prefix='samplequeue_'))
        try:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(tmp), str(SRC), str(TEST)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-Dstdout.encoding=UTF-8', '-cp', str(tmp), 'dev.nxnative.android.SampleQueueJvmTest'], capture_output=True, text=True, encoding='utf-8')
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')
        finally: shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    unittest.main()
