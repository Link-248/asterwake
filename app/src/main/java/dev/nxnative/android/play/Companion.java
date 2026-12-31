package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.CompanionFile;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;

import android.content.Context;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;

/** One session per running game. Runtime calls, including package discovery and guest reads,
 * are serialized on the worker. The view reads only the latest published pixels. */
public final class Companion {
    private static Companion session;
    private final HandlerThread thread = new HandlerThread("companion");
    private final Handler worker;
    private final String path, data;
    private volatile String build;   // main's build ID: the pack's 32 hex digits, then the module's whole one (fullBuild) before the first open
    private final long title;
    private int width, height, state;
    private boolean visible;
    private long deadline;
    private volatile boolean failed;

    private Companion(Context c, File dir, String id, String build, File game, Pack pack) {
        this.path = dir.getPath();
        this.data = new File(c.getNoBackupFilesDir(), "companion-data/" + id).getPath();
        this.title = Long.parseUnsignedLong(id, 16);
        this.build = build;
        thread.start();
        worker = new Handler(thread.getLooper());
        worker.post(() -> this.build = fullBuild(game, pack, build));
        arm();
    }

    /** main's whole build ID (64 hex digits) from the game's own module header: the pack keeps its first 16 bytes, and a package names its load plan and checks the build by the
     *  whole ID (Z-A 2.0.2's 20-byte ID lost its last 4 bytes: its package found no load plan and its module refused the build). The pack's when the module cannot be read */
    private static String fullBuild(File game, Pack pack, String part) {
        try {
            BuildCheck.Mod m = BuildCheck.mod(game, pack.gameVersion(game), "main");
            if (m.error == null && m.exists()) {
                String full = BuildCheck.nsoBuildId(m.head(0x60), m.label);
                if (full.startsWith(part)) return full;
                android.util.Log.w("companion", "the game's main (" + full + ") is not the pack's (" + part + "): its build ID is passed as the pack has it");
            }
        } catch (IOException | RuntimeException e) {
            android.util.Log.w("companion", "main's whole build ID not read (" + e.getMessage() + "): its first 16 bytes are passed");
        }
        return part;
    }

    public static void start(GameActivity owner, String id, Pack pack, File game) {
        if (session != null || !wanted(owner, id)) return;
        if (ThorLowerScreen.presentationDisplay(owner) == null) { android.util.Log.i("companion", "not started: no lower screen to show it on"); return; }
        session = new Companion(owner, CompanionFile.active(owner, id), id, BuildCheck.builds(pack).getOrDefault("main", ""), game, pack);
    }

    /** A companion installed for the game with its lower-screen mode chosen: it starts, and the lower screen's cover (its page is in it) shows even with the lower screen switch off */
    public static boolean wanted(android.content.Context c, String id) { return CompanionFile.active(c, id) != null && Setting.COMPANION.get(c, id) == Prefs.LOWER_COMPANION; }

    public static void finish() {
        Companion s = session;
        if (s == null) return;
        session = null;
        s.worker.removeCallbacksAndMessages(null);
        s.worker.post(() -> { close(); s.thread.quit(); });
    }

    static Companion current() { return session; }
    boolean refused() { return failed; }

    void show(int w, int h) {
        if (w < 1 || h < 1) return;
        worker.post(() -> {
            width = w; height = h;
            if (state > 0) panel(w, h);
            if (!visible && !failed) {
                visible = true;
                if (state > 0) present(true);
                else {
                    deadline = SystemClock.elapsedRealtimeNanos();
                    run.run();
                }
            }
        });
    }

    void hide() {
        worker.post(() -> {
            visible = false;
            if (state > 0) present(false);
            else worker.removeCallbacks(run);
        });
    }

    void finger(int id, int x, int y, boolean down) {
        worker.post(() -> { if (visible && state > 0) touch(id, x, y, down); });
    }

    private final Runnable run = new Runnable() {
        @Override public void run() {
            // A loaded module may request ticks while its page is hidden.
            if (!visible && state == 0) return;
            if (state == 0) state = open(path, data, title, build, width, height);
            if (state < 0) { failed = true; return; }
            if (state == 0) { worker.postDelayed(this, 100); return; }
            tick();
            long now = SystemClock.elapsedRealtimeNanos();
            deadline = Math.max(deadline + 1_000_000_000L / 60, now + 2_000_000L);
            worker.postDelayed(this, (deadline - now + 999_999) / 1_000_000);
        }
    };

    private static native void arm();
    private static native int open(String path, String data, long title, String build, int w, int h);
    private static native void close();
    private static native void tick();
    private static native void present(boolean shown);
    private static native void panel(int w, int h);
    private static native void touch(int finger, int x, int y, boolean down);
    static native int haptic();
    static native void battery(int percent, boolean charging);
    static native long size();
    static native boolean frame(ByteBuffer out, int width, int height, boolean refresh);
}
