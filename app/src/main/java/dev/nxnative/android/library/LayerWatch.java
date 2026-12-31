package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.Native;
import dev.nxnative.android.settings.Prefs;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;

import java.io.File;

/**
 * The run-time shader layer's side in the game's process (platform/android/SHADERS.md, "Shaders the library lacks"): the host writes a request for each shader the game asked for and the
 * prepared library lacks (<code>files/temp/&lt;id&gt;/shader_layer/req/&lt;key&gt;.ctl</code>); this class counts the requests the packer has not settled yet (the keys of
 * <code>built.tsv</code> are settled), shows "Building shaders (N)" while there are some, and starts {@link LayerService} (the packer's process: it has the Python tools) to build
 * them. Nothing else leaves the game's process: no upload, no network.
 */
public final class LayerWatch {
    /** The service's class, by name: it is in every APK, but this file stays free of a build-time link to the packer's source set */
    static final String SERVICE = "dev.nxnative.android.prepare.LayerService";
    /** A run is asked for every RETRY_MS while requests are pending; after a run that settled none, every RETRY_SLOW_MS (platform/android/SHADERS.md "Build order and cost") */
    static final long TICK_MS = 2000, RETRY_MS = 5000, RETRY_SLOW_MS = 30000, QUOTA_EVERY_MS = 60000;
    /** Runs that ended with requests still pending, one after the other, before the watcher stops starting them (a shader the tools cannot build ends in built.tsv as a failure; this is for a packer that cannot run at all) */
    static final int MAX_EMPTY_RUNS = 5;
    /** Runs killed one after the other (each restarted after a longer wait: LayerStatus.retryWait, about 8 minutes for all) before the watcher stops starting them: a RAM saver that kills every run. A game's boot can take 2 to 5 (lmkd) */
    static final int MAX_KILLED_RUNS = 12;
    /** The intent extras: the layer's quota (LayerGuard.quota) and the packer's workers (LayerGuard.procs) */
    public static final String EXTRA_MAX_BYTES = "max_bytes", EXTRA_PROCS = "procs";
    /** The game file and version the packer seeds the layer from at a first start with no library (LayerService.seed) */
    public static final String EXTRA_SEED_DUMP = "seed_dump", EXTRA_SEED_VERSION = "seed_version";
    /** Missing programs still build during play. The launcher verifies requests covered by the kept library later. */
    public static final String EXTRA_KEPT = "kept";

    public interface Shown { void show(String text); }

    private final Context ctx;
    private final String titleId, version;
    private final File root;
    private final Shown shown;
    private final Handler ui = new Handler(Looper.getMainLooper());
    // NOTE: the tick runs on a thread of its own, never the main thread: it lists the request folder and reads built.tsv, which on a pack on an SD card (FUSE) with a few
    // thousand requests took most of a second, every 2 s. The main thread also delivers the controller's events to the game, and Android holds a window's joystick events
    // behind an unhandled key: a stick's way back to center reached the game up to two seconds late (the last direction stayed pressed; Donkey Kong Bananza, Odin 2 Portal)
    private HandlerThread workThread;
    private Handler work;
    private volatile boolean on;   // read by the work thread and the label posts
    private boolean quotaNoted;
    private long lastPairBytes = -1;
    private long lastStart, quotaAt = -QUOTA_EVERY_MS;
    private int lastSettled = -1, emptyRuns, killedRuns;
    private boolean lastKilled;   // the last run's process died with its build marker (LayerPending.clearStale removed it)
    private volatile long used = 0, quota = LayerGuard.QUOTA_MAX;
    private volatile boolean measuring;
    // Held through a large backlog. A started service of a game in play sits in the background cpuset, the three little cores of a Thor, and Android refuses the
    // packer's move to the middle ones (shader_layer.py play_cores): 96 shaders took 26 s there and 5 s on those. A binding from the game's process opens every core to it
    private final android.content.ServiceConnection cores = new android.content.ServiceConnection() {
        @Override public void onServiceConnected(ComponentName n, android.os.IBinder b) { }
        @Override public void onServiceDisconnected(ComponentName n) { }
    };
    private boolean bound;

    private synchronized void updateCoreBinding(boolean busy) {
        boolean want = on && LayerGuard.holdCores(bound, nPending, busy, nGaveUp || nPaused != null);
        if (want == bound) return;
        try {
            if (want) bound = ctx.bindService(new Intent().setComponent(new ComponentName(ctx, SERVICE)), cores, Context.BIND_AUTO_CREATE);
            else { bound = false; ctx.unbindService(cores); }
        } catch (RuntimeException e) { Native.note("shader layer: cannot " + (want ? "bind" : "unbind") + " the packer: " + e); }
    }
    /** The latest tick on the work thread, read by the in-game panel (LayerStatus.panelLine) */
    private volatile int nPending, nBuilt, nFailed = -1;   // before the first scan
    private volatile String nFailure;
    private volatile String nPaused;
    private volatile boolean nGaveUp;

    /** root: the layer folder (LayerDir) */
    public LayerWatch(Context c, String titleId, File root, Shown shown) {
        this.ctx = c.getApplicationContext(); this.titleId = titleId; this.root = root; this.shown = shown; this.version = BuildConfig.NX_DMSH_VK_CHAIN;
    }

    private File keptFolder;
    private LayerKept kept;
    /** The library the game plays is one a sample kept (ShaderLibs.kept): the shaders it covers are verified in the background, not counted as missing (LayerKept) */
    public void keep(File lib, String titleId) {
        if (work != null) { work.post(() -> keepNow(lib, titleId)); return; }   // the tick reads kept on the work thread
        keepNow(lib, titleId);
    }
    private void keepNow(File lib, String titleId) {
        if (kept != null) kept.close();
        kept = lib == null ? null : new LayerKept(lib, titleId);
        if (kept != null && !kept.ok()) { kept.close(); kept = null; }
        keptFolder = kept == null ? null : lib.getParentFile();
    }

    // The quick sample can run on battery. Comparing all played requests waits for external power.
    public static String checkPause(Context c, boolean idle, boolean running) {
        android.os.BatteryManager bm = c.getSystemService(android.os.BatteryManager.class);
        android.os.PowerManager pm = c.getSystemService(android.os.PowerManager.class);
        boolean charging = bm != null && bm.isCharging();
        if (!charging && bm != null) {
            int pct = bm.getIntProperty(android.os.BatteryManager.BATTERY_PROPERTY_CAPACITY);
            if (pct >= 0 && pct < LayerGuard.BATTERY_MIN) return "battery low";
        }
        android.app.ActivityManager.MemoryInfo m = new android.app.ActivityManager.MemoryInfo();
        c.getSystemService(android.app.ActivityManager.class).getMemoryInfo(m);
        return LayerGuard.checkPause(idle, running, pm.isInteractive(), pm.isPowerSaveMode(), charging,
                m.lowMemory, m.availMem, m.threshold);
    }

    public int pending() { return nPending; }
    public int built() { return nBuilt; }
    public int failed() { return nFailed; }
    public String firstFailure() { return nFailure; }
    /** Why the build waits (LayerGuard.pauseReason, or "storage"), null when it may run or nothing is pending */
    public String pausedReason() { return nPaused; }
    public boolean gaveUp() { return nGaveUp; }

    public static final String EXTRA_BUILD = "generated_build";
    private String buildKey;
    public void profile(String key) { buildKey = key; }

    private boolean seedAsked;

    /**
     * The first start of a game with no shader library: ask the packer once to write the requests of the game's starter set (titles/<id>/shader_first.tsv) from the game's own
     * file before the game asks for them, so they are built while its title loads. Nothing happens when the profile has no list or the layer was seeded already (LayerService)
     */
    public void seed(String dump, String gameVersion) {
        if (seedAsked || dump == null) return;
        seedAsked = true;
        try {
            ctx.startService(new Intent().setComponent(new ComponentName(ctx, SERVICE)).putExtra(LayerPending.EXTRA_GAME, titleId).putExtra(LayerPending.EXTRA_ROOT, root.getPath()).putExtra(EXTRA_BUILD, buildKey)
                    .putExtra(EXTRA_MAX_BYTES, quota).putExtra(EXTRA_PROCS, LayerGuard.procs(Runtime.getRuntime().availableProcessors(), LayerGuard.MANY_PENDING))
                    .putExtra(EXTRA_SEED_DUMP, dump).putExtra(EXTRA_SEED_VERSION, gameVersion));
            lastStart = android.os.SystemClock.elapsedRealtime();   // (the clock tick() compares it with: the wall clock here kept every later run from ever being due)
        } catch (RuntimeException e) {
            Native.note("shader layer: the starter set cannot be asked for: " + e);
        }
    }

    public void start() {
        if (on) return;
        on = true;
        LayerPending.selfPackage = ctx.getPackageName();
        workThread = new HandlerThread("nxlayer-watch");
        workThread.start();
        work = new Handler(workThread.getLooper());
        work.post(() -> { if (LayerPending.clearStale(root, System.currentTimeMillis())) Native.note("shader layer: the build marker of a stopped build is removed, builds start at once"); });
        work.post(() -> {
            int again = LayerPending.retryFailures(root, version, BuildConfig.VERSION_CODE, System.currentTimeMillis());
            if (again > 0) Native.note("shader layer: " + again + " shaders an earlier app version could not convert are tried again");
        });
        work.postDelayed(this::tick, TICK_MS);
    }

    public void stop() {
        on = false;
        updateCoreBinding(false);
        ui.removeCallbacksAndMessages(null);
        shown.show(null);
        if (work != null) {
            work.removeCallbacksAndMessages(null);
            work.post(() -> { if (kept != null) { kept.close(); kept = null; } });
            workThread.quitSafely();
            work = null; workThread = null;
        } else if (kept != null) { kept.close(); kept = null; }
    }

    public static String pauseReason(Context c) {
        android.os.BatteryManager bm = c.getSystemService(android.os.BatteryManager.class);
        int pct = bm == null ? -1 : bm.getIntProperty(android.os.BatteryManager.BATTERY_PROPERTY_CAPACITY);   // (Integer.MIN_VALUE when unknown)
        return LayerGuard.pauseReason(pct, bm != null && bm.isCharging());
    }

    /**
     * The layer's size against its quota, measured off the main thread at most once a minute (it walks the requests and the results): this version's part only
     * (LayerGuard.usage: other versions' folders are not this game's to answer for). Past the quota the folder gets the note LayerGuard.FULL, which the game's page reads
     * to say why no shaders are built and what to do (GameSettings); it goes when the layer is back under its quota
     */
    private void measure(long now) {
        if (measuring || now - quotaAt < QUOTA_EVERY_MS) return;
        quotaAt = now; measuring = true;
        new Thread(() -> {
            try {
                long u = LayerGuard.usage(root, version), q = LayerGuard.quota(root, version, u);
                used = u; quota = q;
                LayerGuard.noteFull(root, u, q);
            } finally { measuring = false; }
        }, "nxlayer-quota").start();
    }

    private void tick() {
        if (!on) return;
        long now = android.os.SystemClock.elapsedRealtime();
        java.util.Set<String> all = LayerPending.requested(root);
        LayerPending.Scan scan = new LayerPending.Scan(root, version, all);
        if (kept != null) kept.filterPending(new File(root, "req"), all, scan.pending);
        int n = scan.work();
        if (n > 0) measure(now);
        if (LayerPending.clearStale(root, System.currentTimeMillis())) lastKilled = true;   // (a build marker of a process that is gone: the last run was killed)
        String paused = n > 0 ? pauseReason(ctx) : null;
        boolean full = n > 0 && used > quota;
        if (full && !quotaNoted) {   // once a run: the request files stay (they are small); Storage › Shader cache built while playing frees the folder
            quotaNoted = true;
            Native.note("[RED] shader layer: it holds " + (used >> 20) + " MB, past its quota of " + (quota >> 20) + " MB (at least 2 GB, room for its whole library; never less than 1 GB free on the phone): no more shaders are built this run. Free space, or Storage > Shader cache built while playing, or Import a library");
        }
        boolean gaveUp = emptyRuns >= MAX_EMPTY_RUNS || killedRuns >= MAX_KILLED_RUNS;   // (a watcher that gave up, e.g. the packer was killed by battery or RAM-saver limits, no longer claims shaders are being built)
        boolean busy = LayerPending.building(root, System.currentTimeMillis());   // the packer is still on the last run: no new start, and no empty run counted
        if (scan.failed > Math.max(0, nFailed)) for (String why : LayerPending.failures(root, version)) Native.note("shader layer, not converted: " + why);
        nPending = n; nBuilt = scan.built; nFailure = scan.firstFailure; nFailed = scan.failed;
        nGaveUp = gaveUp; nPaused = n == 0 ? null : full ? LayerStatus.STORAGE : paused;
        long wait = LayerStatus.retryWait(emptyRuns, killedRuns, RETRY_MS, RETRY_SLOW_MS);
        int retryIn = busy || lastStart == 0 || emptyRuns == 0 ? 0 : (int) Math.max(1, (wait - (now - lastStart) + 999) / 1000);
        // (Off hides the label only: the build below goes on; a screen that throws while it draws the label must not take the tick, and so the build, with it)
        String label = gaveUp ? null : LayerStatus.shown(Prefs.layerLabel(ctx), n, nPaused, lastStart != 0 || busy, busy, retryIn);
        ui.post(() -> { if (!on) return; try { shown.show(label); } catch (RuntimeException e) { android.util.Log.w("nxnative", "shader label: " + e); } });   // the label is the main thread's
        updateCoreBinding(busy);   // A small first run can grow to hundreds of requests while it works.
        if (LayerStatus.buildDue(n, gaveUp, full, paused, busy, now, lastStart, wait)) {
            // A pair-only run publishes a new byte count even when the number of shaders stays constant.
            boolean advanced = lastStart == 0 || scan.pairBytes != lastPairBytes;
            int[] c = LayerStatus.runCounts(emptyRuns, killedRuns, advanced, lastKilled, scan.settled, lastSettled);
            emptyRuns = c[0]; killedRuns = c[1]; lastKilled = false;
            lastStart = now; lastSettled = scan.settled; lastPairBytes = scan.pairBytes;
            if (emptyRuns < MAX_EMPTY_RUNS && killedRuns < MAX_KILLED_RUNS) {
                int procs = LayerGuard.procs(Runtime.getRuntime().availableProcessors(), n);
                try {
                    ctx.startService(new Intent().setComponent(new ComponentName(ctx, SERVICE)).putExtra(LayerPending.EXTRA_GAME, titleId).putExtra(LayerPending.EXTRA_ROOT, root.getPath()).putExtra(EXTRA_BUILD, buildKey)
                            .putExtra(EXTRA_MAX_BYTES, quota).putExtra(EXTRA_PROCS, procs)
                            .putExtra(EXTRA_KEPT, keptFolder == null ? null : keptFolder.getPath()));
                    Native.note("shader layer: " + n + " requests, the packer is asked to build them (" + procs + (procs == 1 ? " worker)" : " workers)"));
                } catch (RuntimeException e) {   // no service (a build without the packer), or the system refuses it: the list stays, the game goes on
                    Native.note("shader layer: the packer cannot be started: " + e);
                    emptyRuns = MAX_EMPTY_RUNS;
                }
            }
        } else if (n == 0) { emptyRuns = 0; killedRuns = 0; lastKilled = false; lastSettled = -1; lastPairBytes = -1; }
        Handler w = work;
        if (w != null) w.postDelayed(this::tick, TICK_MS);
    }
}
