"""The game may lose its screen while opening libraries and storage."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class StartWork(unittest.TestCase):
    def test_load(self):
        with tempfile.TemporaryDirectory() as d:
            screen = Path(d) / 'Screen.java'
            screen.write_text("""package dev.nxnative.android;
import java.io.IOException;
import java.util.concurrent.*;
class Screen {
    final Thread main = Thread.currentThread();
    final BlockingQueue<Runnable> ui = new LinkedBlockingQueue<>();
    boolean active = true;
    String result;
    final GameWork work = new GameWork(ui::add, () -> active, message -> result = message);
    void next() throws Exception { ui.poll(3, TimeUnit.SECONDS).run(); }
    void open(boolean leave) throws Exception {
        CountDownLatch entered = new CountDownLatch(1), released = new CountDownLatch(1);
        work.load(() -> {
            assert Thread.currentThread() != main;
            entered.countDown();
            assert released.await(3, TimeUnit.SECONDS);
            return "host";
        }, host -> {
            assert Thread.currentThread() == main;
            result = host;
        });
        assert entered.await(3, TimeUnit.SECONDS);
        active = !leave;
        ui.add(released::countDown);
        next();
        next();
        assert leave ? result == null : "host".equals(result);
    }
    public static void main(String[] args) throws Exception {
        new Screen().open(true);
        new Screen().open(false);
        Screen s = new Screen();
        s.work.load(() -> { throw new IOException("unavailable"); }, unused -> { throw new AssertionError(); });
        s.next();
        assert "unavailable".equals(s.result);
    }
}
""")
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', d, screen, SRC / 'GameWork.java'], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.Screen'], check=True, timeout=12)

    def test_helper_during_load(self):
        gpu = (SRC / 'GpuSetup.java').read_text()
        callbacks = gpu[gpu.index('private boolean hostLoaded;'):gpu.index('private void prepareAccelerator(')]
        with tempfile.TemporaryDirectory() as d:
            screen = Path(d) / 'Helper.java'
            screen.write_text('''import java.util.HashMap;
class Helper {
    static final int HELPER_REQUEST = 5;
    static class NpuSetup { static final int REQUEST = 7; }
    static class Bundle {
        final HashMap<String, Boolean> state = new HashMap<>();
        void putBoolean(String key, boolean val) { state.put(key, val); }
    }
    boolean preparingNpu, awaitingHelper, npuReturned;
    int starts;
    void prepareAccelerator(boolean allow) { assert !allow; starts++; }
    ''' + callbacks + '''
    public static void main(String[] args) {
        for (boolean early : new boolean[]{false, true}) {
            Helper h = new Helper();
            h.loading(true, false);
            h.result(0);
            if (early) {
                h.result(NpuSetup.REQUEST);
                Bundle out = new Bundle();
                h.save(out);
                assert out.state.get("npuReturned") && out.state.get("npuPreparing") && !out.state.get("npuHelper");
                assert h.starts == 0;
            }
            h.loaded();
            if (!early) assert h.starts == 0;
            h.result(HELPER_REQUEST);
            assert h.starts == 1;
        }
    }
}
''')
            subprocess.run(['javac', '-d', d, screen], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'Helper'], check=True)

    def test_game_files(self):
        game = (SRC / 'GameActivity.java').read_text()
        launch = (SRC / 'GameStart.java').read_text()
        # Exercise the activity and file worker together. The provider holds open until the
        # screen receives another event. The native entry point may only see a resumed screen.
        start = game[game.index('private GameStart launch;'):game.index('/** Native.start returned')]
        files = launch[launch.index('final class GameStart {'):]
        with tempfile.TemporaryDirectory() as d:
            source = Path(d) / 'GameActivity.java'
            source.write_text("""package dev.nxnative.android;
import java.io.*;
import java.util.concurrent.*;
class GameActivity {
    static final Thread main = Thread.currentThread();
    static void disk() { assert Thread.currentThread() != main; }
    final Handler ui = new Handler();
    final GameWork work = new GameWork(ui::add, () -> !this.gone, this::fail);
    final GameEnv settings = new GameEnv();
    final GpuSetup gpu = new GpuSetup();
    final PrepareOverlay hud = new PrepareOverlay();
    final ReadinessHold readiness = new ReadinessHold();
    final TouchControls controls = new TouchControls();
    final GameActivity devices = this;
    boolean started, gone, resumedNow = true, stopped, hostRunning;
    Intent runIntent;
    int pauseAfter, setups;
    String failed;
    void fail(String why) { failed = why; launch.discard(); }
    void pinStart() {} void hostSetup() { setups++; } void pauseAfterReturn() { pauseAfter++; }
    void startRumble(String id) {} void watchFrameRate() {} void hostInput() {}
    File getExternalFilesDir(Object x) { return new File("files"); }
    File getNoBackupFilesDir() { return new File("private"); }
    boolean isFinishing() { return gone; } boolean isDestroyed() { return gone; }
    Intent getIntent() { return new Intent(null); }
    """ + start + """
    void next() throws Exception { ui.poll(5, TimeUnit.SECONDS).run(); }
    public static void main(String[] args) throws Exception {
        for (int outcome = 0; outcome < 3; outcome++) {
            GameActivity a = new GameActivity();
            PickedNup.opening = new CountDownLatch(1);
            PickedNup.release = new CountDownLatch(1);
            SaveChoice.stop = outcome == 2;
            a.start(); a.start();
            a.next();
            assert PickedNup.opening.await(5, TimeUnit.SECONDS);
            a.resumedNow = false; a.stopped = true;
            if (outcome == 1) { a.gone = true; a.launch.discard(); }
            PickedNup.release.countDown();
            a.next();
            assert !a.started && !a.hostRunning;
            if (outcome == 0) {
                assert a.startPending;
                a.resumedNow = true;
                a.start(); a.start();
                assert a.started && a.hostRunning && a.pauseAfter == 1 && a.setups == 1;
            }
            if (outcome == 2) assert "locked".equals(a.failed);
            CountDownLatch drained = new CountDownLatch(1);
            GameWork.execute(drained::countDown);
            assert drained.await(5, TimeUnit.SECONDS);
            assert Native.starts == 1 && ParcelFileDescriptor.closed == outcome && NxPlayback.closed == outcome;
        }
    }
}
class PickedNup {
    static CountDownLatch opening, release;
    static boolean is(Object a, String path) { return true; }
    static int detachedFd(Object a, File f) throws IOException {
        GameActivity.disk(); opening.countDown();
        try { assert release.await(5, TimeUnit.SECONDS); }
        catch (InterruptedException e) { throw new IOException(e); }
        return 61;
    }
}
class ParcelFileDescriptor {
    static int closed;
    static ParcelFileDescriptor adoptFd(int n) { assert n == 61; return new ParcelFileDescriptor(); }
    void close() throws IOException { GameActivity.disk(); closed++; }
}
class NxPlayback {
    static int closed;
    static class Selection {
        String spec() { return "image"; }
        void close() throws IOException { GameActivity.disk(); closed++; }
    }
    static boolean only(Object... a) { return false; }
    static Selection selection(Object... a) { return new Selection(); }
}
class Native {
    static int starts;
    static int prepareStart(Object... a) { GameActivity.disk(); return 0; }
    static int start() { assert Thread.currentThread() == GameActivity.main; starts++; return 0; }
}
class SaveChoice {
    static boolean stop;
    SaveChoice(Object a) {}
    File saveDir(Object... a) throws IOException { GameActivity.disk(); if (stop) throw new IOException("locked"); return new File("save"); }
}
class Intent {
    Intent(Object o) {} String getStringExtra(String k) { return k; } boolean hasExtra(String k) { return false; }
}
class Pack {
    String version = "1";
    static Pack read(File dir) { GameActivity.disk(); return new Pack(); }
    String saveId(String id) { return id; } String romfsPath(File f) { return ""; } String romfsSelector() { return ""; }
    static String incomplete(Object... a) { return null; } static String[] notConverted(Object... a) { return new String[0]; }
}
class GameEnv {
    String configureHost(Pack p) { return ""; } static File mkdirs(File f) { return f; } void addLaunchNote(String line) {}
    class Launch {
        Launch(Object... a) {} String readOverrides() { return null; } void folders() {} void configure(Object... a) {}
        void applyOverrides() {} void tagRun() {} void showPicture(Object a) {} void log(Object... a) { GameActivity.disk(); }
        String[] lines() { return null; }
    }
}
class GpuSetup {
    boolean takeGpuCache(File f) { GameActivity.disk(); return true; }
    boolean layerReady() { return true; } void prepareLayer(Object... a) {} void waitForCache() {} void startingHost(Object... a) {}
}
class PrepareOverlay {
    void bootName(String s) {} void starting(String s) {} void progress(String s) {} void skipStart() {} void layerStart() {}
    void notice(String s) {} void prepareStart() {} File openLog(String s) { return new File("log"); }
}
class Handler extends LinkedBlockingQueue<Runnable> {}
class ReadinessHold { boolean readinessHold(String id) { return false; } }
class GpuCacheLease { static File cacheDirectory(Object... a) { return null; } static File scope(Object... a) { return null; } }
class Programs { static String PREVIOUS; }
class Shortcuts { static void played(Object... a) {} }
class TouchControls {}
class CopyPlan { static String otherApp(Object... a) { return null; } }
class OrigFill { static void startIfNeeded(Object... a) {} }
class BuildConfig { static String APPLICATION_ID; }
class Nup { static boolean isNup(File f) { return false; } }
class PickedPath { static String forHost(Object... a) { return ""; } }
class WebPage { static void of(Object... a) {} }
class ExitWatch { static void baseOnly() {} }
class Companion { static void start(Object... a) {} }
class HomeKeeper { static void start(Object... a) {} }
class R { static class string { static int nx_only_unavailable; } }
class Tx { static String s(int i) { return ""; } }
""" + files)
            subprocess.run(['javac', '-d', d, source, SRC / 'GameWork.java'], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.GameActivity'], check=True, timeout=30)
