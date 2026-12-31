package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.library.CompanionFile;
import dev.nxnative.android.library.Covers;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameMeta;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ActivityOptions;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.system.Os;
import android.view.Display;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.ImageView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.text.NumberFormat;
import java.util.ArrayList;
import java.util.List;

/** Keeps the Thor's secondary home out of the foreground while this game is visible. */
public final class ThorLowerScreen extends Activity {
    private static GameActivity game;
    private static ThorLowerScreen lower;
    private static final String TOP = "thor_top";   // the extra of a start that moved to the top screen once already
    private static int triedTask = -1;   // the task this process last asked to move to the top screen
    public static final String COVER_TITLE = "cover_title", COVER_PACK = "cover_pack";
    // vka_fps publishes game and presented rates at most once a second.
    private static final int SAMPLE_MS = 1000;
    private GameActivity owner;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private Handler worker;
    private static HandlerThread workerThread;   // owned on the UI thread until the previous looper has returned
    private boolean resumed;
    private final Runnable sample = this::sampleStats;
    private DeviceReadings readings;
    private boolean devicePending, coverReady;
    private ImageView art;
    private CompanionPage companion;
    private LowerApps apps;   // open over the page
    private float[] rate;
    private boolean hadFrames, resetCpu;
    private long pausedAt;
    private long nextSample;
    private LowerStats stats;

    /** A device with a built-in lower screen (the Thor, the Pocket DS) */
    public static boolean supported() {
        return LowerScreenDevice.supported(Build.MODEL, Build.DEVICE);
    }

    /** The device's own lower built-in screen: not the top one, and not an external, cast or virtual display (LowerScreenDevice) */
    private static boolean lowerScreen(DisplayManager manager, Display d) {
        Display top = manager.getDisplay(Display.DEFAULT_DISPLAY);
        return LowerScreenDevice.lowerScreen(Build.MODEL, Build.DEVICE, d.getDisplayId(), d.getName(), top == null ? null : top.getName());
    }

    private static boolean onLowerScreen(Activity a) {
        Display d = a.getDisplay();
        return d != null && lowerScreen(a.getSystemService(DisplayManager.class), d);
    }

    /**
     * onCreate (a new start) on the Thor's lower screen: this activity finishes with its task and its intent (action, data, extras) starts again on the top screen,
     * where the task is new, since a finishing task is not reused; true then, and onCreate stops at once. A start that already moved once (TOP) is left where it is
     */
    public static boolean moveToTop(Activity a) {
        Intent from = a.getIntent();
        if (!onLowerScreen(a) || from.getBooleanExtra(TOP, false)) return false;
        Intent again = new Intent(from).putExtra(TOP, true).setFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                | (from.getFlags() & (Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION)));
        if (!a.getSystemService(ActivityManager.class).isActivityStartAllowedOnDisplay(a, Display.DEFAULT_DISPLAY, again)) return false;
        a.finishAndRemoveTask();
        a.startActivity(again, ActivityOptions.makeBasic().setLaunchDisplayId(Display.DEFAULT_DISPLAY).toBundle());
        return true;
    }

    /**
     * onConfigurationChanged of a running activity (singleTask) whose task Android moved to the lower screen, e.g. a start from the lower screen's home (onNewIntent
     * and onResume still see the top screen; the new display arrives with this configuration change, and configChanges keeps the activity): the task is sent back
     * to the top screen as it is (a start of itself, no extras: onNewIntent has nothing to do). Once per task until it reaches the top, so a refusal does not loop
     */
    public static void keepOnTop(Activity a) {
        if (!onLowerScreen(a)) { triedTask = -1; return; }
        if (triedTask == a.getTaskId()) return;
        Intent back = new Intent(a, a.getClass()).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        if (!a.getSystemService(ActivityManager.class).isActivityStartAllowedOnDisplay(a, Display.DEFAULT_DISPLAY, back)) return;
        triedTask = a.getTaskId();
        // From the application context: a start whose source is this very task is taken as "already on top" and does not move it (Android 13, checked on the Thor)
        a.getApplicationContext().startActivity(back, ActivityOptions.makeBasic().setLaunchDisplayId(Display.DEFAULT_DISPLAY).toBundle());
    }

    public static Display presentationDisplay(Activity activity) {
        if (!supported()) return null;
        DisplayManager manager = activity.getSystemService(DisplayManager.class);
        for (Display display : manager.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION)) {
            if (lowerScreen(manager, display)) return display;
        }
        return null;
    }

    public static void showFor(GameActivity owner) {
        if (owner.getDisplay().getDisplayId() != Display.DEFAULT_DISPLAY || game == owner) return;
        Display display = presentationDisplay(owner);
        if (display == null) return;
        Intent intent = new Intent(owner, ThorLowerScreen.class).addFlags(
                Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION);
        if (!owner.getSystemService(ActivityManager.class).isActivityStartAllowedOnDisplay(owner, display.getDisplayId(), intent)) return;
        ActivityOptions options = ActivityOptions.makeBasic().setLaunchDisplayId(display.getDisplayId());
        game = owner;
        owner.startActivity(intent, options.toBundle());
    }

    /**
     * The game ends: LowerEnd over this cover until the game's memory is free. Before release, so the lower screen's home app does not show in between, and before
     * the top screen's next start, so the keys end up there. Not when an app of the player's is open over the cover
     */
    public static void coverEnd(GameActivity owner) {
        if (game != owner || lower == null || !lower.resumed || lower.getDisplay() == null) return;
        Intent end = new Intent(owner, LowerEnd.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION)
                .putExtra(Programs.OLD_PID, android.os.Process.myPid());
        try { owner.startActivity(end, ActivityOptions.makeBasic().setLaunchDisplayId(lower.getDisplay().getDisplayId()).toBundle()); }
        catch (RuntimeException e) { android.util.Log.w("nxnative", "the lower screen while the game ends: " + e); }
    }

    public static void release(GameActivity owner) {
        if (game != owner) return;
        game = null;
        if (lower == null) return;
        // No longer a window the keyboard sits over, at once, while this process lives: a cover the process takes down with it left the Thor's lower-screen keyboard
        // target on a dead window (no keyboard anywhere until a reboot). GameActivity.endProcess also waits for the cover to go (coverGone)
        lower.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM);
        lower.finishAndRemoveTask();
    }

    static void refreshStats() {
        if (lower != null && lower.stats != null) lower.stats.applyItems();
    }

    /** No cover: its destroy is done, and its window with it (ActivityThread removes the window in the same message, after onDestroy clears lower) */
    public static boolean coverGone() { return lower == null; }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (game == null || game.isFinishing()) {
            finishAndRemoveTask();
            return;
        }
        lower = this;
        // Never focused, but a window the keyboard sits over (both flags: WindowState.canBeImeTarget). The Thor shows the soft keyboard on the lower screen, layered over
        // the top window there that may take one: without ALT_FOCUSABLE_IM that was the lower-screen home under this cover, so a game's text box got a hidden keyboard
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE | WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM);
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        int mode = Prefs.LOWER_OFF;
        if (onLowerScreen(this)) {
            String id = game.getIntent().getStringExtra("title_id");
            mode = CompanionFile.active(this, id) == null ? Setting.LOWER_SCREEN.get(this) : Setting.COMPANION.get(this, id);
        }
        if (mode == Prefs.LOWER_COMPANION) {
            companion = new CompanionPage(this);
            setContentView(companion);
            return;
        }
        showMode(mode);
    }

    void companionUnavailable() {
        companion = null;
        if (game == null) return;
        // With the lower screen switch off the cover was only there for the companion (GameActivity.onStart): the lower screen goes back to the player
        if (!Setting.QUIET_LOWER_SCREEN.get(this, game.titleId())) { release(game); return; }
        showMode(Setting.LOWER_SCREEN.get(this));
        startWorker();
    }

    private void showMode(int mode) {
        if (mode == Prefs.LOWER_OFF) {
            View black = new View(this);
            black.setBackgroundColor(android.graphics.Color.BLACK);
            setContentView(black);
        } else {
            owner = game;
            if (mode == Prefs.LOWER_COVER) showCover();
            else showStats(owner.getIntent());
        }
        // Held: the player's apps. Touching this window, which takes no focus, leaves the keys with the game
        View page = findViewById(android.R.id.content);
        page.setOnClickListener(v -> Toast.makeText(this, R.string.lower_screen_hold, Toast.LENGTH_SHORT).show());
        page.setOnLongClickListener(v -> { showApps(); return true; });
    }

    private void showApps() {
        if (apps != null) return;
        ui.removeCallbacks(sample);
        pausedAt = SystemClock.uptimeMillis();
        resetCpu = true;   // discard any pending result and exclude time behind the picker from the next CPU interval
        apps = new LowerApps(this, this::hideApps);
        addContentView(apps, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
    }

    private void hideApps() {
        if (apps == null) return;
        ((ViewGroup) apps.getParent()).removeView(apps);
        apps = null;
        if (stats != null && active(worker)) ui.postAtTime(sample, nextSample);
    }

    private void showCover() {
        art = new ImageView(this);
        art.setBackgroundColor(Color.BLACK);
        art.setScaleType(ImageView.ScaleType.FIT_CENTER);
        setContentView(art);
    }

    private void loadCover(Handler session, Intent intent) {
        // A tile can launch an edition or a replacement pack with a different cover key.
        String title = intent.getStringExtra(COVER_TITLE), pack = intent.getStringExtra(COVER_PACK);
        Game g = new Game(title != null ? title : intent.getStringExtra("title_id"), intent.getStringExtra("name"),
                intent.getStringExtra("game"), pack != null ? pack : intent.getStringExtra("pack"));
        Bitmap cover = Covers.bitmap(this, g);
        if (cover != null) ui.post(() -> applyCover(session, cover));
        else GameMeta.loadControl(new File(g.gameDir), Edition.control(this, g), g.titleId, null,
                meta -> applyCover(session, meta.icon));
    }

    private void applyCover(Handler session, Bitmap cover) {
        if (!active(session) || cover == null) return;
        art.setImageBitmap(cover);
        coverReady = true;
    }

    private void showStats(Intent intent) {
        stats = new LowerStats(this, intent.getStringExtra("name"));
        setContentView(stats);
        rate = new float[7];
    }

    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        startWorker();
    }

    private void startWorker() {
        if (!resumed || workerThread != null || owner == null || game != owner || isFinishing()) return;
        workerThread = new HandlerThread("thor-lower", android.os.Process.THREAD_PRIORITY_BACKGROUND) {
            @Override public void run() {
                super.run();
                ui.post(() -> {
                    workerThread = null;
                    if (lower != null) lower.startWorker();
                });
            }
        };
        workerThread.start();
        Handler session = new Handler(workerThread.getLooper());
        worker = session;
        if (art != null) {
            if (!coverReady) {
                Intent intent = owner.getIntent();
                session.post(() -> loadCover(session, intent));
            }
            return;
        }
        readings = new DeviceReadings();
        devicePending = false;
        hadFrames = false;
        stats.unavailable(R.string.lower_screen_waiting);
        if (apps == null) ui.postAtTime(sample, nextSample);
    }

    @Override protected void onPause() {
        pausedAt = SystemClock.uptimeMillis();
        stopWorker();
        hideApps();   // one was opened
        super.onPause();
    }

    private void stopWorker() {
        resumed = false;
        ui.removeCallbacks(sample);
        if (worker != null) {
            worker.getLooper().quit();
            worker = null;
        }
    }

    private boolean active(Handler session) {
        return session != null && worker == session && game == owner && !isFinishing();
    }

    private void sampleStats() {
        if (!active(worker) || apps != null) return;
        // The page can be resumed while the launcher is still checking the game. Native.start sets the build tag.
        if (owner.paused()) {
            pausedAt = SystemClock.uptimeMillis();
            resetCpu = true;
        } else if (Os.getenv("NX_BUILD_TAG") != null && Native.fps(rate)
                && (pausedAt == 0 || rate[6] < SystemClock.uptimeMillis() - pausedAt)) {
            pausedAt = 0;
            stats.frames(SystemClock.elapsedRealtime(), rate, owner.readinessDriverName());
            hadFrames = true;
            if (stats.needsDevice()) requestDeviceReadings();
        } else if (hadFrames) {
            stats.unavailable(R.string.lower_screen_stale);
            hadFrames = false;
        }
        nextSample = SystemClock.uptimeMillis() + SAMPLE_MS;
        ui.postAtTime(sample, nextSample);
    }

    private void requestDeviceReadings() {
        if (devicePending) return;   // keep one reading in flight even if sysfs stalls
        devicePending = true;
        Handler session = worker;
        DeviceReadings reader = readings;
        boolean cpu = stats.showCpu, capWanted = stats.showCap, soc = stats.showSoc;
        boolean battery = stats.showCharge || stats.showTemp;
        boolean restart = resetCpu;
        resetCpu = false;
        session.post(() -> {
            reader.overlay.sampleDevice(capWanted, soc, battery);
            int temp = soc ? reader.socTemperature() : Integer.MIN_VALUE;
            if (restart || !cpu) reader.cpuAt = 0;
            String load = cpu ? reader.percentage(reader.gameCpuLoad(SystemClock.elapsedRealtime())) : null;
            String cap = capWanted ? reader.percentage(reader.overlay.mainCap()) : null;
            String charge = battery ? reader.overlay.lowerBatteryText(reader.percent, true, false) : null;
            String degrees = battery ? reader.overlay.lowerBatteryText(reader.percent, false, true) : null;
            boolean warning = soc && reader.overlay.thermalWarning();
            ui.post(() -> {
                if (!active(session)) return;
                devicePending = false;
                if (hadFrames && !resetCpu && !owner.paused()) stats.device(temp, load, cap, charge, degrees, warning);
            });
        });
    }

    private final class DeviceReadings {
        final Overlay overlay = new Overlay(ThorLowerScreen.this);
        final NumberFormat percent = NumberFormat.getPercentInstance(getResources().getConfiguration().getLocales().get(0));
        private List<File> socZones;
        private long cpuAt, cpuMillis;

        private String percentage(float value) { return Float.isNaN(value) ? null : percent.format(value); }

        /** Hottest readable CPU or GPU thermal zone, in Celsius. */
        private int socTemperature() {
            if (socZones == null) {
                socZones = new ArrayList<>();
                File[] zones = new File("/sys/class/thermal").listFiles((dir, name) -> name.startsWith("thermal_zone"));
                if (zones != null) for (File zone : zones) {
                    try {
                        String type = Overlay.readText(new File(zone, "type"));
                        if ((type.startsWith("cpu") || type.startsWith("gpu")) && !type.contains("trip"))
                            socZones.add(new File(zone, "temp"));
                    } catch (IOException ignored) { }
                }
            }
            int hottest = Integer.MIN_VALUE;
            for (File zone : socZones) {
                long value = Overlay.readLong(zone);
                if (value > 1000) value /= 1000;
                if (value >= 0 && value < 200) hottest = Math.max(hottest, (int) value);
            }
            return hottest;
        }

        /** Share of all available cores used by this process since the previous reading. */
        private float gameCpuLoad(long now) {
            long used = android.os.Process.getElapsedCpuTime();
            float load = cpuAt == 0 ? Float.NaN
                    : (float) (used - cpuMillis) / (now - cpuAt) / Runtime.getRuntime().availableProcessors();
            cpuAt = now;
            cpuMillis = used;
            return load;
        }
    }

    @Override protected void onStart() {
        super.onStart();
        if (companion != null) companion.start();
    }

    @Override protected void onStop() {
        if (companion != null) companion.stop();
        super.onStop();
    }

    @Override protected void onPostResume() {
        super.onPostResume();
        if (game != null) toFront(game);
    }

    /** The game's task to the front, and its screen with it: keys go to the screen in front */
    private static void toFront(GameActivity owner) {
        for (ActivityManager.AppTask task : owner.getSystemService(ActivityManager.class).getAppTasks()) {
            if (task.getTaskInfo().taskId == owner.getTaskId()) {
                task.moveToFront();
                break;
            }
        }
    }

    /** The lower screen is in front (GameActivity.keysBack): with this cover on it, which takes no key, they go back to the game. An app open over it keeps them */
    public static void returnKeys(GameActivity owner) {
        if (game == owner && lower != null && lower.resumed) toFront(owner);
    }

    @Override protected void onDestroy() {
        stopWorker();
        if (lower == this) lower = null;
        super.onDestroy();
    }
}
