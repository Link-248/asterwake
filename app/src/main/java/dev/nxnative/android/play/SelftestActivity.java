package dev.nxnative.android.play;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.base.BuildKind;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.settings.GpuDriver;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.updates.LogProvider;

import android.app.Activity;
import android.graphics.Color;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.widget.FrameLayout;
import android.widget.TextView;

import java.io.File;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * The graphics selftest, in a process of its own (":selftest"), with no game and no pack: a full-screen SurfaceView whose surface goes to nxhost_vk_selftest(window, 600)
 * on a thread of its own. The replay clears a texture in placed guest memory to a colour with a white 128x128 square, reads two texels back and presents it for 600 frames
 * (about 10 s) while the colour goes round the hues. The result is shown as PASS or FAIL with the return code, and the log (logs/selftest-*.log) is what Share log sends next.
 * The game's on-screen controls are drawn over it, so their layout and settings can be tried without a game.
 */
public final class SelftestActivity extends Activity implements SurfaceHolder.Callback {
    private static final int FRAMES = 600;

    private TextView status;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private boolean running, loaded;
    private final GameWork work = new GameWork(ui::post, () -> !isFinishing() && !isDestroyed(), why -> status.setText(why));

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        FrameLayout root = new FrameLayout(this);
        status = new TextView(this);
        status.setTextColor(Color.WHITE);
        status.setShadowLayer(4, 0, 0, Color.BLACK);
        status.setTextSize(20);
        status.setGravity(Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        status.setPadding(24, 48, 24, 24);
        root.addView(status);
        setContentView(root);
        work.load(() -> {
            Native.load("");
            File log = new File(LogProvider.dir(this), "selftest-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()) + ".log");
            if (Native.openLog(log.getPath()) != 0) throw new java.io.IOException(Tx.s(R.string.err_cannot_start_reason, log));
            Native.note("graphics selftest: nxnative " + BuildConfig.VERSION_NAME + " (" + BuildConfig.NX_COMMIT + ")" + BuildKind.logNote(Prefs.buildKind()) + "; device " + Build.MANUFACTURER + " " + Build.MODEL
                    + ", Android " + Build.VERSION.RELEASE + " (SDK " + Build.VERSION.SDK_INT + "), " + Build.SUPPORTED_ABIS[0]);
            return Native.hasSelftest();
        }, available -> showTest(root, available));
    }

    private void showTest(FrameLayout root, boolean available) {
        loaded = true;
        SurfaceView surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        root.addView(surface, 0);
        root.addView(new TouchControls(this, Native.hasInput()), new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        status.setText(available ? Tx.s(R.string.ready_graphics_self_test_waiting_for) : Tx.s(R.string.ready_fail_this_host_has_no));
    }

    @Override public void surfaceCreated(SurfaceHolder h) {
        if (running || !Native.hasSelftest()) { Native.setSurface(h.getSurface()); return; }
        running = true;
        status.setText(Tx.s(R.string.ready_selftest_running, FRAMES, FRAMES / 60));
        Thread t = new Thread(null, () -> {
            // The selftest runs on the GPU driver picked on the main screen, as a game does (GpuDriver.env at a game's start). This process is its own and
            // inherits nothing from the launcher, so without this it always tested the system's driver: a phone whose own driver is Vulkan 1.1 failed here
            // with a working custom driver picked (GitHub #15: Adreno 650 with Turnip)
            GpuDriver.Info drv = GpuDriver.selected(SelftestActivity.this);
            Native.note("graphics selftest: GPU driver: " + (drv == null ? "system" : drv.label() + " (" + drv.dir + ")"));
            Native.selftestEnv(drv == null ? new String[0] : new String[] {"DM_VK_DRIVER=" + drv.dir.getPath()});
            int rc = Native.selftest(h.getSurface(), FRAMES);
            ui.post(() -> {
                status.setTextColor(rc == 0 ? Color.GREEN : Color.RED);
                status.setText(Tx.s(rc == 0 ? R.string.ready_selftest_pass : R.string.ready_selftest_fail, rc));
            });
        }, "nxselftest", 1 << 20);
        t.start();
    }

    @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int ht) { if (running) Native.setSurface(h.getSurface()); }

    @Override public void surfaceDestroyed(SurfaceHolder h) { Native.setSurface(null); }

    /** The Vulkan device and the selftest's state live in this process: leaving ends it, so the next run starts fresh */
    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() {
        if (loaded) Native.note("graphics selftest: left by the user");
        finish();
        ui.postDelayed(() -> Process.killProcess(Process.myPid()), 300);
    }
}
