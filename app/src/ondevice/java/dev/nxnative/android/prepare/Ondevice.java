package dev.nxnative.android.prepare;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.library.PackCheck;
import dev.nxnative.android.PackNative;
import dev.nxnative.android.PackService;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.PathUtil;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.ComputeProgress;
import dev.nxnative.android.library.Covers;
import dev.nxnative.android.library.DumpCheck;
import dev.nxnative.android.library.DumpLayout;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameCopy;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.GameMeta;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.LayerDir;
import dev.nxnative.android.library.LayerGuard;
import dev.nxnative.android.library.LayerKept;
import dev.nxnative.android.library.LayerPending;
import dev.nxnative.android.library.LayerStatus;
import dev.nxnative.android.library.LayerWatch;
import dev.nxnative.android.library.PackPolicy;
import dev.nxnative.android.library.PrepareLine;
import dev.nxnative.android.library.PrepareQueue;
import dev.nxnative.android.library.PrepareText;
import dev.nxnative.android.library.SampleQueue;
import dev.nxnative.android.library.ShaderLibs;
import dev.nxnative.android.library.ShaderState;
import dev.nxnative.android.settings.BigPages;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.updates.ExitWatch;
import dev.nxnative.android.updates.ReportUi;
import dev.nxnative.android.updates.Reports;
import dev.nxnative.android.updates.Updater;

import android.Manifest;
import android.app.AlertDialog;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.RemoteException;
import android.os.SystemClock;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * Preparing a game on the phone. "+ Add game" (MainActivity) on a dump without a usable pack calls {@link #prepare}: the dump is checked (DumpCheck), a pack
 * beside it is checked against it (PackCheck: game build, shader library, rewriter) and what does not fit is redone, else the whole job runs; PackService runs it,
 * and this card shows it on the main screen while there is one: its state (needs preparing, preparing N of 22,852 shaders, paused and why, stopped with an error
 * and what to do), a progress bar, Pause / Resume / Retry, and ⋯ Manage (forget, delete) away from them. When the job is done the game goes into the game list
 * with its pack and the card goes away: Play is on the game's card.
 * <p>
 * The folder is picked with the Storage Access Framework's tree picker and turned into its /storage path (PathUtil); everything after that is read by path with All
 * files access, as the host does. The SAF picker is the familiar system UI and needs no path typed; reading through the SAF (DocumentFile / ContentResolver) instead
 * would be one binder call per file for a RomFS of 158,000 files, and the tools (CPython, the translator) need POSIX paths in any case.
 * <p>
 * Progress comes from the service over a bound Messenger while it runs, otherwise from job.json (read every second while the screen shows).
 */
public final class Ondevice {
    static final int PICK_DUMP = 100, ASK_NOTIFY = 101;
    private static Panel panel;

    private Ondevice() {}

    /** The job's card is built for this Home but never added to it: it shows only in the job's sheet (sheet), opened by the game's tile or by itself when the job needs a tap (needsTap) */
    public static void attach(HomeScreen a) {
        if (panel != null) panel.detach();
        panel = new Panel(a);
    }

    public static View queueButton() { return panel.queueButton; }

    /** Prepare the dump (MainActivity's Add game, a game card's Prepare again): checked off the main thread, then asked before anything is written */
    public static void prepare(HomeScreen a, File dump, boolean again) { if (panel != null && panel.a == a) panel.picked(dump, false, null, again); }

    /** The row already says Resume. Check the original file and continue only this update, even when another job owns the panel. */
    public static void resumeUpdate(HomeScreen a, Job paused) {
        if (panel == null || panel.a != a) return;
        panel.picked(paused.dump(), true, paused.pack(), false, false, false, paused.program(), paused);
    }

    /** Prepare tapped in a dialog that already said what is missing: everything the game lacks starts at once. {@link #prepare} asks a second time, and Cancel or Back there leaves nothing started */
    public static void prepareNow(HomeScreen a, File dump, boolean again) {
        if (panel == null || panel.a != a) return;
        panel.wantShaders = true;
        panel.picked(dump, true, null, again);
    }

    /**
     * Prepare program n of a dump (MainActivity.launch: the player picked the Switch 2 Edition, program 1, and this APK has no profile of it nor a pack; ProgramLaunch:
     * a running game asked for one that is not ready. PackService prepares a collection's after the game itself, otherPrograms):
     * the generic host's job for that program (DumpCheck with program n, pack_android.py --program n), started without a question as Add game starts an unlisted
     * game's. Its pack goes to the app's packs/&lt;program n's ID&gt;-&lt;build&gt;, where AppStorage.programPack finds it; the game's card stays the game's (addGame)
     */
    public static void prepareProgram(HomeScreen a, File dump, int program) { if (panel != null && panel.a == a) panel.picked(dump, true, null, false, false, false, program); }

    /** Prepare asked for the shaders (the game page's Update shaders, Build all): as {@link #prepare}, with "Also build all shaders now" ticked when a code update comes first */
    public static void prepareShaders(HomeScreen a, File dump, boolean again) {
        if (panel == null || panel.a != a) return;
        panel.wantShaders = true;
        panel.picked(dump, false, null, again);
    }

    /**
     * Play's "Build shaders" (MainActivity.askBuildFirst): everything this listed game still lacks, with no further question: the shader translation and the code when it needs
     * it, or only the GPU's pass. A preparation that runs already shows its progress. program: 1 for a set's Switch 2 Edition
     */
    public static void buildFirst(HomeScreen a, Game g, int program) {
        if (panel == null || panel.a != a) return;
        Job j = gpuRecheck(a, g);
        if (j != null && !panel.alive()) { panel.select(j); panel.show(); panel.userAsked = true; panel.startService(j); return; }
        panel.wantShaders = true;
        panel.picked(new File(g.gameDir), true, null, false, false, false, program);
    }

    /** What making a pack's shaders does and takes, for Prepare's dialogs */
    public static String shadersText(File packDir, String titleId) {
        Profile p = Pack.profileFor(packDir, titleId);   // (an unlisted game's shader count is its build's, from the scan)
        return Tx.s(R.string.prepare_translating_shaders_from_your_dump) + ShaderLibs.minutesText(p != null ? p.shaderTotal : 0) + Tx.s(R.string.prepare_in_the_background);
    }

    private static final java.util.Set<String> autoTried = new java.util.HashSet<>();   // what started by itself once in this process

    /**
     * After an app update with new shaders: a dump whose pack has an older library gets the quick check (sampledKeep), which may let that library stand as this version's. Only
     * the card's own pack is looked at, never the pack Folders.packFor would pick (a game added with another pack, e.g. the play app's beside the dump)
     */
    public static void autoCheck(HomeScreen a, File dump, File packDir, String titleId) {
        if (panel == null || panel.a != a || onTapOnly(a) || panel.occupied()) return;
        if (CopyPlan.otherApp(packDir.getPath(), BuildConfig.APPLICATION_ID) != null) return;   // (another app's pack is only read)
        sampledKeep(a, dump, packDir, titleId);
    }

    /** The checks wait in one process-wide line (SampleQueue), one at a time; a pack is keyed by its folder */
    private static final SampleQueue SAMPLES = new SampleQueue();
    private static final java.util.Map<String, SampleItem> sampleItems = new java.util.concurrent.ConcurrentHashMap<>();
    private static final Handler sampleUi = new Handler(Looper.getMainLooper());
    private static final long SAMPLE_BEAT_MS = 2000, SAMPLE_START_GRACE_MS = 15000, SAMPLE_PLAY_HOLD_MS = 20000;
    private static Context sampleCtx;
    private static boolean launcherVisible;
    private static long sampleStartedAt, sampleStartedWall, sampleNotBefore;   // (elapsedRealtime, wall clock, elapsedRealtime)
    private static boolean sampleSeen;          // the running check's marker was seen
    private static String sampleStopping;       // a stopped (or skipped) check whose process has not ended yet: nothing starts meanwhile
    private static String sampleHold = "";      // why the line waits now, for the card
    private static boolean sampleResuming;      // the running check goes on from an earlier run's translations (its work folder had a key when it started)

    /** What a queued check needs to start: the pack's game file, its pack folder, its title and the older library's version */
    private static final class SampleItem {
        final File dump, pack;
        final String titleId;
        SampleItem(File dump, File pack, String titleId) { this.dump = dump; this.pack = pack; this.titleId = titleId; }
    }

    /** The folder a pack's sampled-keep check works in (LayerService.sample): its marker says the check runs */
    static File sampleWork(File packDir) { return new File(packDir, "shaders/.sample-work"); }

    /** Whether the pack's check runs now or waits in the line (its card is the check's card, a shader update waits for the verdict) */
    public static boolean sampling(File packDir) {
        return SAMPLES.active(packDir.getPath()) || LayerPending.building(sampleWork(packDir), System.currentTimeMillis());
    }

    /** Whether any check runs or waits (the launcher's cards are rebuilt when {@link #sampleSignature} changes) */
    public static boolean sampleAny() { return SAMPLES.any(); }

    /** Changes whenever a check starts, ends, is skipped or moves in the line */
    public static String sampleSignature() { return SAMPLES.signature(); }

    /** A check card's words: the state line, the bar (0 to 1000) while it runs, a small line on why the line waits */
    public static final class SampleView {
        public final String text, detail, waiting;
        public final int bar;
        public final boolean running;
        SampleView(String text, String detail, String waiting, int bar, boolean running) { this.waiting = waiting; this.text = text; this.detail = detail; this.bar = bar; this.running = running; }
    }

    /** The card of a pack in the line, null when its check neither runs nor waits */
    public static SampleView sampleView(File packDir) {
        String key = packDir.getPath();
        if (SAMPLES.isRunning(key)) {
            SampleQueue.Progress p = sampleProgress(packDir);
            if (p == null) p = SampleQueue.parseSeedLine(LayerPending.lastLineWith(new File(sampleWork(packDir), "sample.log"), "seed "));
            return new SampleView(SampleQueue.runningText(p, sampleResuming), "", "", SampleQueue.bar(p), true);
        }
        int ahead = SAMPLES.ahead(key);
        if (ahead < 0) return null;
        File work = sampleWork(packDir);
        String held = SampleQueue.backoffText(SampleQueue.backoffLeft(SampleQueue.interruptedAt(work), System.currentTimeMillis()));
        String wait = ahead == 0 || SAMPLES.running() == null ? sampleHold : "";
        return new SampleView(SampleQueue.waitingText(ahead, new File(work, SampleQueue.RESUME).isFile()),
                !held.isEmpty() ? held : wait, !held.isEmpty() || wait.isEmpty() ? Tx.s(R.string.groups_turn) : wait, 0, false);
    }

    /** The pack's check's progress.json, null when there is none */
    private static SampleQueue.Progress sampleProgress(File packDir) {
        try { return SampleQueue.parse(new String(java.nio.file.Files.readAllBytes(new File(sampleWork(packDir), SampleQueue.PROGRESS).toPath()), java.nio.charset.StandardCharsets.UTF_8)); } catch (IOException | RuntimeException e) { return null; }
    }

    /** Which APK a skip record is of (SampleQueue.skipHolds): another build of the app asks again */
    private static String sampleApk() { return BuildConfig.VERSION_NAME + "-" + BuildConfig.NX_COMMIT; }

    /** A pack the player skipped, or whose check could not start: recorded on disk (SampleQueue.writeSkip), so it is not queued again by the next app start either */
    private static void recordSkip(File packDir, String why) {
        SampleQueue.Progress p = sampleProgress(packDir);
        SampleQueue.writeSkip(packDir, BuildConfig.NX_DMSH_VK_CHAIN, why, System.currentTimeMillis(), sampleApk(), p == null ? 0 : p.done, p == null ? 0 : p.total);
    }

    /**
     * Sampled keep (platform/android/SHADERS.md "Sampled keep"): a pack that has an older library the host plays, of this APK's ABI and the profile's inputs, and its dump, is asked once
     * whether that library would be the same with the new tools: LayerService translates a random sample of its shaders and compares them with the library's entries; all the same
     * and the library becomes this version's (marker sampled-keep.json), any difference and nothing changes (the result file keeps it from being asked again) and the update goes on
     * the other ways (the delta with a manifest, else the layer). The pack joins the line ({@link SampleQueue}): one check at a time, never while a game, a Prepare job or a layer build
     * runs, only while the phone is calm and not in the app's first seconds; Play never waits for it. → true while the pack's check runs or waits (the other update waits for its
     * verdict), false when there is none to make (done, skipped, or given up)
     */
    static boolean sampledKeep(Context c, File dump, File packDir, String titleId) {
        return sampledKeep(c, dump, packDir, titleId, false);
    }

    private static boolean sampledKeep(Context c, File dump, File packDir, String titleId, boolean again) {
        Profile p = Profile.of(titleId);
        if (p == null || !isDump(dump) || CopyPlan.otherApp(packDir.getPath(), BuildConfig.APPLICATION_ID) != null) return false;
        File old = Pack.sampledKeepCandidate(packDir, titleId, Prefs.layerEnv(c, titleId));
        if (old == null) return false;
        String key = packDir.getPath();
        if (again) {
            // Only a current skip authorizes a fresh attempt. A stale tap must leave a later verdict alone.
            if (SAMPLES.active(key) || !sampleSkipHolds(packDir) || !SampleQueue.skipFile(packDir, BuildConfig.NX_DMSH_VK_CHAIN).delete()) return false;
            SAMPLES.clearSkip(key);
        }
        // a check's marker counts only while its process lives: a force-stopped app left one that would hold the pack as "checking" for minutes (LayerPending.building, own pid)
        if (LayerPending.selfPackage == null) LayerPending.selfPackage = c.getPackageName();
        // A manual retry joins the line even while the skipped worker stops. sampleStep waits for its marker to clear.
        if (!again && LayerPending.building(sampleWork(packDir), System.currentTimeMillis()) && !SAMPLES.active(key)) return true;   // (a run of an earlier process of the app)
        if (SAMPLES.tried(key) || SAMPLES.cancelled(key)) return false;
        if (SampleQueue.skipped(packDir, BuildConfig.NX_DMSH_VK_CHAIN, sampleApk(), System.currentTimeMillis())) return false;   // (skipped, or given up, by an earlier start: for 7 days or until the APK changes)
        sampleItems.put(key, new SampleItem(dump, packDir, titleId));
        SAMPLES.enqueue(key);
        samplePump(c);
        return SAMPLES.active(key);
    }

    private static void samplePump(Context c) {
        sampleCtx = c.getApplicationContext();
        sampleUi.removeCallbacks(SAMPLE_RUN);
        if (!launcherVisible || !SAMPLES.any() && sampleStopping == null) return;
        try { sampleStep(sampleCtx); } catch (RuntimeException e) { android.util.Log.w("nxnative", "sampled keep queue: " + e); }
        if (SAMPLES.any() || sampleStopping != null)
            sampleUi.postDelayed(SAMPLE_RUN, SAMPLES.running() == null && sampleStopping == null ? SampleQueue.RETRY_MS : SAMPLE_BEAT_MS);
    }

    private static final Runnable SAMPLE_RUN = () -> samplePump(sampleCtx);

    private static boolean sampleAlive(SampleItem it) {
        return LayerPending.building(sampleWork(it.pack), System.currentTimeMillis()) || SystemClock.elapsedRealtime() - sampleStartedAt < SAMPLE_START_GRACE_MS;
    }

    /** One look at the line: finish a check that ended, stop one a game is to pass, or start the next when nothing holds it */
    private static void sampleStep(Context c) {
        boolean game = ExitWatch.gameRunning(c);
        if (sampleStopping != null) {   // a stopped check's process ends first
            SampleItem it = sampleItems.get(sampleStopping);
            if (it != null && LayerPending.building(sampleWork(it.pack), System.currentTimeMillis())) return;
            sampleStopping = null;
        }
        String run = SAMPLES.running();
        if (run != null) {
            SampleItem it = sampleItems.get(run);
            if (game) { stopSample(c, SAMPLES.playTakesLead()); return; }   // (a game started another way: the check stops and waits at the front)
            if (it == null) { SAMPLES.ended(run); return; }
            if (LayerPending.building(sampleWork(it.pack), System.currentTimeMillis())) sampleSeen = true;
            if (sampleAlive(it)) return;
            sampleEnded(c, run, it);
            return;
        }
        boolean foreign = false;   // a run of an earlier process of the app still holds the packer
        for (SampleItem it : sampleItems.values()) foreign |= LayerPending.building(sampleWork(it.pack), System.currentTimeMillis());
        long sinceStart = SystemClock.uptimeMillis() - android.os.Process.getStartUptimeMillis();
        String why = SampleQueue.holdReason(sinceStart, game, foreign || sampleStopping != null || busyNow() || verifyRunning != null, true, SystemClock.elapsedRealtime(), sampleNotBefore);
        if (why == null) {
            why = LayerWatch.checkPause(c, false, false);
            if ("battery low".equals(why)) why = "the battery is low";
        }
        sampleHold = why == null ? "" : holdText(why);
        if (why != null) return;
        long now = System.currentTimeMillis();
        String key = SAMPLES.startNext(k -> {   // a check interrupted (Play, the app closed) waits BACKOFF_MS after it; the others of the line go on meanwhile
            SampleItem x = sampleItems.get(k);
            return x == null || SampleQueue.backoffLeft(SampleQueue.interruptedAt(sampleWork(x.pack)), now) == 0;
        });
        if (key == null) return;
        SampleItem it = sampleItems.get(key);
        File old = it == null ? null : Pack.sampledKeepCandidate(it.pack, it.titleId, Prefs.layerEnv(c, it.titleId));
        if (old == null) { SAMPLES.ended(key); return; }   // (the pack has a library of this version meanwhile, or the file is gone: nothing to check)
        startSample(c, key, it, old);
    }

    private static boolean busyNow() { return panel != null && panel.alive(); }

    private static String holdText(String why) {
        return why.equals("a game runs") ? Tx.s(R.string.prepare_wait_play) : why.equals("the battery is low") ? Tx.s(R.string.job_low) : why.equals("the packer is busy") ? Tx.s(R.string.groups_turn) : "";
    }

    private static void startSample(Context c, String key, SampleItem it, File old) {
        File work = sampleWork(it.pack);
        work.mkdirs();
        new File(work, "progress.json").delete();
        new File(work, LayerService.REFUSED).delete();
        try {
            Intent i = new Intent(c, LayerService.class).putExtra(LayerService.EXTRA_GAME, it.titleId).putExtra(LayerService.EXTRA_ROOT, work.getPath())
                    .putExtra(LayerService.EXTRA_SAMPLE_OLD, old.getParentFile().getName().substring(2)).putExtra(LayerService.EXTRA_SAMPLE_PACK, it.pack.getPath())
                    .putExtra(LayerService.EXTRA_SAMPLE_DUMP, it.dump.getPath()).putExtra(LayerService.EXTRA_SAMPLE_VERSION, Pack.read(it.pack).version)
                    .putExtra(LayerService.EXTRA_SAMPLE_N, ShaderLibs.sampleSize(Prefs.layerEnv(c, it.titleId))).putExtra(LayerService.EXTRA_SAMPLE_FIRST, ShaderLibs.sampleFirst(Prefs.layerEnv(c, it.titleId))).putExtra(LayerWatch.EXTRA_PROCS, 1);
            sampleStartedAt = SystemClock.elapsedRealtime();
            sampleStartedWall = System.currentTimeMillis();
            sampleSeen = false;
            sampleResuming = new File(work, SampleQueue.RESUME).isFile();
            c.startForegroundService(i);   // a foreground service (LayerService): a plain one is stopped a minute after the app leaves the screen and its process frozen mid-check
        } catch (IllegalStateException e) {   // (the app is in the background: the system refuses the service for now; not a failure of the check)
            SAMPLES.startFailed(key, false);
            sampleNotBefore = SystemClock.elapsedRealtime() + SampleQueue.RETRY_MS;
        } catch (IOException | RuntimeException e) {
            if (SAMPLES.startFailed(key, true)) recordSkip(it.pack, SampleQueue.FAILED);   // (given up: recorded, so the next app start does not try again either)
            sampleNotBefore = SystemClock.elapsedRealtime() + SampleQueue.RETRY_MS;
        }
    }

    /** The check's process is gone: it ran (its marker was seen, or it left a verdict) and is tried for this process; else it did not run: the lock or the phone refused it (no try) or it failed to start (a try) */
    private static void sampleEnded(Context c, String key, SampleItem it) {
        boolean verdict = Pack.libraryOf(it.pack) != null;
        File[] results = new File(it.pack, "shaders").listFiles((d, n) -> n.startsWith(".sample-") && n.endsWith(".json"));
        if (results != null) for (File r : results) verdict |= r.lastModified() >= sampleStartedWall - 2000;
        boolean paused = checkPaused(sampleWork(it.pack));
        if (verdict || sampleSeen && !paused) {
            SAMPLES.ended(key);
            if (Pack.libraryOf(it.pack) != null) android.widget.Toast.makeText(c, SampleQueue.UP_TO_DATE, android.widget.Toast.LENGTH_SHORT).show();
            return;
        }
        if (SAMPLES.startFailed(key, !paused)) recordSkip(it.pack, SampleQueue.FAILED);
        sampleNotBefore = SystemClock.elapsedRealtime() + SampleQueue.RETRY_MS;
    }

    private static boolean checkPaused(File work) {
        File f = new File(work, LayerService.REFUSED);
        if (!f.isFile()) return false;
        try {
            String why = new String(java.nio.file.Files.readAllBytes(f.toPath()), java.nio.charset.StandardCharsets.US_ASCII).trim();
            return why.equals("busy") || why.equals("calm");
        } catch (IOException e) { return false; }
    }

    /** The running check is to stop at its next safe point (LayerService.EXTRA_STOP: the shader in hand), writing no verdict */
    private static void stopSample(Context c, String key) {
        if (key == null) return;
        sampleStopping = key;
        try { c.startService(new Intent(c, LayerService.class).putExtra(LayerService.EXTRA_STOP, true)); } catch (RuntimeException e) { /* the check ends by itself */ }
    }

    /**
     * The player starts a game (MainActivity.start): the running check stops and waits at the front of the line, the game starts without waiting, no check starts while it runs
     * (and for a few seconds before its process exists), and the line goes on by itself after it
     */
    public static void playTakesLead(Context c) {
        sampleCtx = c.getApplicationContext();
        String key = SAMPLES.playTakesLead();
        sampleNotBefore = SystemClock.elapsedRealtime() + SAMPLE_PLAY_HOLD_MS;
        if (key != null) stopSample(sampleCtx, key);
        if (SAMPLES.any()) samplePump(sampleCtx);
        if (verifyRunning != null) stopVerify(sampleCtx);   // the background verify stops too (its own look at the game would within 2 s)
        verifyNotBefore = SystemClock.elapsedRealtime() + SAMPLE_PLAY_HOLD_MS;
    }

    // ---- the background verify of a kept library (platform/android/SHADERS.md "Verify what is played") ----

    /** A pack whose kept library has played shaders to verify: its layer folder, the kept library's folder, the build key LayerService reads the profile with, and how many were left */
    private static final class VerifyItem {
        final String titleId, buildKey;
        final File root, kept;
        final int left;
        VerifyItem(String titleId, String buildKey, File root, File kept, int left) { this.titleId = titleId; this.buildKey = buildKey; this.root = root; this.kept = kept; this.left = left; }
    }

    private static final java.util.Map<String, VerifyItem> verifyItems = new java.util.concurrent.ConcurrentHashMap<>();
    /** Don't keep relaunching a killed worker on an unchanged queue. A deliberate pause can resume. */
    private static final java.util.Map<String, Integer> verifyTried = new java.util.concurrent.ConcurrentHashMap<>();
    private static String verifyRunning;   // the pack whose background verify runs (main thread)
    /** LayerKept.toVerify's count of each pack at its card's last evaluation (keptVerify), for verifyText; none: not a kept library the launcher verifies */
    private static final java.util.Map<String, Integer> verifyCounted = new java.util.concurrent.ConcurrentHashMap<>();
    private static long verifyStartedAt, verifyNotBefore;
    private static boolean verifyStopSent;
    private static final Runnable VERIFY_RUN = () -> verifyPump(sampleCtx);

    /**
     * The card of a pack was evaluated (MainActivity.check, off the main thread: it reads the library and the requests): when the library the host plays is one a sample kept
     * (ShaderLibs.kept), Shaders while playing is on and the pack's layer folder has played shaders that only verify that library (LayerKept.toVerify), the launcher verifies them
     * only in the visible launcher when the device has power and memory to spare.
     */
    public static void keptVerify(Context c, File packDir, String titleId) {
        if (CopyPlan.otherApp(packDir.getPath(), BuildConfig.APPLICATION_ID) != null) return;   // (another app's pack is only read)
        String key = packDir.getPath();
        File root = new File(new File(packDir, "shaders"), LayerDir.NAME);
        if (verifyItems.containsKey(key) && LayerPending.building(root, System.currentTimeMillis())) return;
        boolean enabled = ShaderLibs.layerCovers(titleId, Prefs.layerEnv(c, titleId)) && new File(root, "req").isDirectory();
        File lib = enabled ? ShaderLibs.hostLibrary(packDir, titleId, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI) : null;
        if (lib == null || (!ShaderLibs.keptVerifies(lib) && Pack.verifyScan(packDir, titleId, lib, enabled, null) == null)) {
            verifyItems.remove(key); verifyCounted.remove(key); verifyTried.remove(key);
            return;
        }
        int left;
        try (LayerKept k = new LayerKept(lib, titleId)) { left = k.ok() ? k.toVerify(root, BuildConfig.NX_DMSH_VK_CHAIN).size() : 0; }
        verifyCounted.put(key, left);
        if (left == 0) { verifyItems.remove(key); verifyTried.remove(key); return; }
        Integer was = verifyTried.get(key);
        if (was != null && left == was) return;
        String buildKey;
        try { buildKey = Pack.read(packDir).generatedKey(); } catch (IOException | RuntimeException e) { buildKey = null; }
        verifyItems.put(key, new VerifyItem(titleId, buildKey, root, lib.getParentFile(), left));
        Context app = c.getApplicationContext();
        sampleUi.post(() -> { sampleCtx = app; verifyPump(app); });
    }

    private static void verifyPump(Context c) {
        sampleUi.removeCallbacks(VERIFY_RUN);
        if (!launcherVisible || verifyItems.isEmpty() && verifyRunning == null) return;
        try { verifyStep(c); } catch (RuntimeException e) { android.util.Log.w("nxnative", "background verify: " + e); }
        if (verifyRunning != null || !verifyItems.isEmpty())
            sampleUi.postDelayed(VERIFY_RUN, verifyRunning == null ? SampleQueue.RETRY_MS : SAMPLE_BEAT_MS);
    }

    /**
     * One look: a running verify that ended leaves the line (the next card evaluation asks again when some are left); one runs while its marker is fresh and is stopped when a
     * sampled check waits (the check comes first). Else the first pack starts when SampleQueue.holdReason lets a background job start: no game, no check, Prepare job or
     * build, the app has settled, the battery is not low, no refusal cooling
     */
    private static void verifyStep(Context c) {
        long now = SystemClock.elapsedRealtime();
        if (verifyRunning != null) {
            VerifyItem it = verifyItems.get(verifyRunning);
            boolean building = it != null && LayerPending.building(it.root, System.currentTimeMillis());
            if (it != null && (building || now - verifyStartedAt < SAMPLE_START_GRACE_MS)) {
                if (SAMPLES.any() || ExitWatch.gameRunning(c)) stopVerify(c);
                return;
            }
            if (verifyStopSent || it != null && checkPaused(it.root)) verifyTried.remove(verifyRunning);
            else verifyItems.remove(verifyRunning);
            verifyRunning = null;
            verifyNotBefore = now + SampleQueue.RETRY_MS;
            return;
        }
        boolean busy = SAMPLES.any() || sampleStopping != null || busyNow();
        for (VerifyItem it : verifyItems.values()) busy |= LayerPending.building(it.root, System.currentTimeMillis());   // (a build or verify of another process: the game that just ended)
        long sinceStart = SystemClock.uptimeMillis() - android.os.Process.getStartUptimeMillis();
        if (SampleQueue.holdReason(sinceStart, ExitWatch.gameRunning(c), busy, true, now, verifyNotBefore) != null
                || LayerWatch.checkPause(c, true, false) != null) return;
        java.util.Iterator<java.util.Map.Entry<String, VerifyItem>> i = verifyItems.entrySet().iterator();
        if (i.hasNext()) { java.util.Map.Entry<String, VerifyItem> e = i.next(); startVerify(c, e.getKey(), e.getValue()); }
    }

    /** One optional verification in the visible launcher. A new attempt starts with no old pause note. */
    private static void startVerify(Context c, String key, VerifyItem it) {
        try {
            new File(it.root, LayerService.REFUSED).delete();
            Intent i = new Intent(c, LayerService.class).putExtra(LayerService.EXTRA_GAME, it.titleId).putExtra(LayerService.EXTRA_ROOT, it.root.getPath()).putExtra(LayerWatch.EXTRA_BUILD, it.buildKey)
                    .putExtra(LayerWatch.EXTRA_KEPT, it.kept.getPath()).putExtra(LayerService.EXTRA_IDLE, true);
            verifyTried.put(key, it.left);
            verifyRunning = key;
            verifyStartedAt = SystemClock.elapsedRealtime();
            verifyStopSent = false;
            c.startForegroundService(i);
            if (panel != null) panel.a.verifyTick();
            android.util.Log.i("nxnative", "shader layer: " + it.left + " played shaders of the kept library to verify, the packer verifies them while no game runs");
        } catch (IllegalStateException e) {   // (the app is in the background: refused for now, tried again later)
            verifyTried.remove(key);
            verifyRunning = null;
            verifyNotBefore = SystemClock.elapsedRealtime() + SampleQueue.RETRY_MS;
        } catch (RuntimeException e) {
            verifyItems.remove(key);
            verifyRunning = null;
            android.util.Log.w("nxnative", "background verify not started: " + e);
        }
    }

    /**
     * The background verify's words for a pack (LayerStatus.verifyText; main thread): "Checking shaders in the background: N left" while it runs for this pack, "Shaders checked"
     * when the card's last count found none left and some were checked, null otherwise. The game page's shaders row and the Home tile's ring show it
     */
    public static String verifyText(File packDir) {
        String key = packDir.getPath();
        VerifyItem it = verifyItems.get(key);
        boolean running = key.equals(verifyRunning) && it != null;
        Integer counted = verifyCounted.get(key);
        if (!running && counted == null) return null;
        File vj = verifyJson(new File(new File(packDir, "shaders"), LayerDir.NAME));
        int left = running ? LayerStatus.verifyLeft(new File(vj.getParentFile(), LayerStatus.VERIFY_LEFT)) : 0;
        return LayerStatus.verifyText(running, running && left < 0 ? it.left : left, LayerStatus.verifyChecked(vj), counted == null ? -1 : counted);
    }

    /** Whether the background verify runs for this pack now (main thread) */
    public static boolean verifying(File packDir) { return packDir.getPath().equals(verifyRunning) && verifyItems.containsKey(verifyRunning); }

    /** Whether the pack has played shaders of its kept library to verify (its card's last count) or its verify runs: its Home tile looks at it (MainActivity.verifyTick) */
    public static boolean verifyWanted(File packDir) {
        Integer c = verifyCounted.get(packDir.getPath());
        return verifying(packDir) || c != null && c > 0;
    }

    private static File verifyJson(File root) { return new File(root, "lib/v-" + BuildConfig.NX_DMSH_VK_CHAIN + "/verify.json"); }

    /** The background verify stops after the shaders in hand (LayerService.EXTRA_STOP); what it translated stays and the next run carries it */
    private static void stopVerify(Context c) {
        if (verifyStopSent) return;
        verifyStopSent = true;
        try { c.startService(new Intent(c, LayerService.class).putExtra(LayerService.EXTRA_STOP, true)); } catch (RuntimeException e) { /* it sees the game by itself */ }
    }

    /** Whether the player's skip (or a give-up) of this pack's check still holds: 7 days or until the APK changes (the game's page offers Check again) */
    public static boolean sampleSkipHolds(File packDir) { return SampleQueue.skipped(packDir, BuildConfig.NX_DMSH_VK_CHAIN, sampleApk(), System.currentTimeMillis()); }

    /** Lifts the skip record and puts the pack in the line again (what the check translated before stays: it resumes) */
    public static void sampleAgain(Context c, File dump, File packDir, String titleId) {
        sampledKeep(c, dump, packDir, titleId, true);
    }

    /**
     * The player skips this pack's check: it leaves the line, and a record on disk (shaders/.sample-skip-&lt;V&gt;.json) keeps it out for 7 days or until the APK or the tools
     * change; the others go on. What it translated so far stays for a later run (shader_sample.py resume)
     */
    public static void sampleSkip(Context c, File packDir) {
        String key = packDir.getPath();
        recordSkip(packDir, SampleQueue.SKIPPED);
        if (SAMPLES.cancel(key)) stopSample(c.getApplicationContext(), key);
        sampleCtx = c.getApplicationContext();
        samplePump(sampleCtx);
    }

    /**
     * A code update the user need not ask for: when the pack is this app's own (ownPack) and its code key no longer matches because the app's tools changed
     * (a profile's patches.py, the rewriter), its code is rewritten in the background, as Prepare again would, keeping the shaders. Only with the dump there
     * (the card's check found no problem with it), its build one the profile knows (checked by picked: a build mismatch stops it), and no game running;
     * behind another job it waits in the service's line. Once per dump per app process. → true when it runs, waits or is about to. The rewrite goes through the job's staging and swap, so a stopped update never leaves new code beside old tables
     */
    public static boolean autoCodeUpdate(HomeScreen a, File dump, File packDir) {
        if (panel == null || panel.a != a) return false;
        if (liningUp(a, dump) || dump.getPath().equals(active(a))) return true;
        if (ExitWatch.gameRunning(a) || !autoTried.add("code:" + dump.getPath())) return false;
        panel.picked(dump, true, packDir, true, true);
        return true;
    }

    /**
     * Whether a game's shaders are renewed without a question: the app made the pack, plays it on an older version's shaders, and the player has not put the update off ("Not now"). What the older
     * library lacks is made in play otherwise, with pauses, and the pass that has the driver build everything belongs to this update: it never ran while the update waited for a tap. Not while the
     * quick check may still find the older library good (sampledKeep). Reads files: off the main thread
     */
    public static boolean shadersRenew(Context c, File dump, File packDir, String titleId) {
        return !onTapOnly(c) && Pack.libraryOf(packDir) == null && !Prefs.shaderUpdateDismissed(c, titleId, BuildConfig.NX_DMSH_VK_CHAIN)
                && Pack.sampledKeepCandidate(packDir, titleId, Prefs.layerEnv(c, titleId)) == null
                && ownPack(dump, packDir, titleId);
    }

    /**
     * For test builds that make every game's shaders or parts anew: with an empty file prepare-on-tap.txt in the app's external files folder no such update starts by itself, and only the
     * game that is tapped is prepared. A code update, and a preparation that was started, go on as usual. Reads the storage: off the main thread or once
     */
    public static boolean onTapOnly(Context c) { return new File(c.getExternalFilesDir(null), "prepare-on-tap.txt").isFile(); }

    /** Starts that update, or puts it in the line: once per dump and app process, not beside a running game. One the player paused stays paused (picked). → true when it runs, waits or is about to */
    public static boolean autoShaderUpdate(HomeScreen a, File dump, File packDir) {
        if (panel == null || panel.a != a) return false;
        if (liningUp(a, dump) || dump.getPath().equals(active(a))) return true;
        if (ExitWatch.gameRunning(a) || !autoTried.add("shaders:" + dump.getPath())) return false;
        panel.picked(dump, true, packDir, false, true);
        return true;
    }

    private static final java.util.Set<String> repairs = java.util.concurrent.ConcurrentHashMap.newKeySet();   // files whose lost pack is made again: the next automatic look may start a whole Prepare

    /**
     * A prepared game whose pack no longer reads (a sudden restart, a damaged card) or lost its shader library is prepared again by itself, into the same folder; what still fits is kept (PackService: the
     * translated shaders). Only a pack the app made (appMade), once per process, and not beside a running game. → true when it runs, waits or is about to
     */
    public static boolean autoRepair(HomeScreen a, File dump, File packDir) {
        if (panel == null || panel.a != a) return false;
        if (liningUp(a, dump) || dump.getPath().equals(active(a))) return true;
        if (ExitWatch.gameRunning(a) || !autoTried.add("repair:" + dump.getPath())) return false;
        android.util.Log.w("nxnative", "the pack " + packDir + " no longer reads or has no shader library: prepared again");
        repairs.add(dump.getPath());
        panel.picked(dump, true, packDir, false, true);
        return true;
    }

    /**
     * Whether this pack is meant to play without its shader library: the player left the shaders out (skipShaders, Prepare's box), or it is a game with no bundled profile that
     * Prepare still lets start before a very large set, on a driver without shader parts made ahead (ShaderLibs.startsBeforeWholeSet). A pack an earlier version ended there
     * is not, once this device makes them: it is prepared to the end. Reads files
     */
    public static boolean withoutShaders(Context c, File dump, File packDir, String titleId) {
        Profile p = Pack.profileFor(packDir, titleId);
        if (p != null && p.asksAll) return true;
        if (p != null && p.generated) return !ComputeProgress.partsWanted(c, titleId)
                && ShaderLibs.startsBeforeWholeSet(ShaderLibs.layerCovers(titleId, Prefs.layerEnv(c, titleId)), true, p.shaderTotal);
        try {
            Job j = Job.read(Job.fileOf(DumpCheck.workOf(dump, titleId)));
            return j.codeOnly() && "done".equals(j.state()) && GameList.samePath(j.pack().getPath(), packDir.getPath());
        } catch (IOException | RuntimeException e) { return false; }
    }

    /** Whether the app made this pack, told without the pack's own lists (ownPack reads them): it lies where the app puts this file's, or its finished job says so. Off the main thread */
    public static boolean appMade(Context c, File dump, File packDir, String titleId) {
        if (!packDir.isDirectory()) return false;   // gone, not damaged: may be the player's own doing
        if (new File(packDir, "pack.tsv").isFile() && GameList.samePath(AppStorage.pack(c, dump, titleId).getPath(), packDir.getPath())) return true;
        try {
            Job j = Job.read(Job.fileOf(DumpCheck.workOf(dump, titleId)));
            return j.ownsPack() && "done".equals(j.state()) && GameList.samePath(j.pack().getPath(), packDir.getPath());
        } catch (IOException | RuntimeException e) {
            return false;
        }
    }

    /**
     * Whether shaders of this pack failed in an older app version, or came out with an image that has no place, and this app's converter has not tried them (LayerGuard.retry): the
     * shader steps run again. The good ones are taken from the pack's library by their hashes, so only where Prepare kept those (PackService shader-index); without them every
     * shader would be made again, and the run-time layer converts what the game asks for instead. Reads files: off the main thread
     */
    static boolean failedOld(Context c, File dump, File packDir, String titleId) {
        File lib = Pack.libraryOf(packDir);
        String[] index = lib == null ? null : new File(c.getNoBackupFilesDir(), "shader-index/" + titleId).list();
        try {
            return index != null && index.length > 0 && LayerGuard.retry(lib, BuildConfig.NX_CONVERTER, Pack.read(packDir).madeBy)
                    && DumpLayout.Split.from(dump) == null && ownPack(dump, packDir, titleId);
        } catch (IOException e) { return false; }
    }

    /**
     * Whether the pack lists its shader pairs by an older rule than this app's search, or not at all: its files are searched again (split, pack), its code and shaders
     * stay. Only where the list is used: parts made before play. (A dump in two archives redoes everything for it: left out.) Reads files: off the main thread
     */
    static boolean pairsOld(Context c, File dump, File packDir, String titleId) {
        File lib = Pack.libraryOf(packDir);
        return lib != null && ShaderLibs.pairsOld(lib) && ComputeProgress.partsWanted(c, titleId) && DumpLayout.Split.from(dump) == null && ownPack(dump, packDir, titleId);
    }

    /** A complete search can find no shaders. Retry it when the reader changes. Actual omissions and older profiles still retry on each app update. */
    public static boolean retrySearch(Context c, Profile p) {
        if (p != null && p.searchOld(BuildConfig.NX_SEARCH_VERSION)) return true;
        if (p == null || !p.generated || p.unreadable <= 0 || p.reader.equals(BuildConfig.NX_COMMIT)) return false;
        if (!p.asksAll || !p.reader.startsWith("empty-")) return true;
        String key = PackNative.reader(c);
        return key.isEmpty() || !p.reader.equals("empty-" + key);
    }

    /**
     * Whether an older app version searched this game (Profile.searchOld), or left files out (Pack.incomplete) that this one has not tried: the search runs again, for files left out over those
     * alone where its results were kept (PackService.dropScan), and only shaders the pack lacks are made. Reads files: off the main thread
     */
    static boolean unreadOld(Context c, File dump, File packDir, String titleId) {
        Profile p = Pack.profileFor(packDir, titleId);
        return retrySearch(c, p) && DumpLayout.Split.from(dump) == null && ownPack(dump, packDir, titleId);
    }

    /** What to redo in a playable pack, for a card and for a program without one. Unknown code never starts an update. */
    public static Refresh refresh(Context c, File dump, Pack p) {
        Boolean current = PackCheck.code(c, p, dump);
        return current == null ? null : new Refresh(c, dump, p.dir, p.titleId, !current, false);
    }

    public static final class Refresh {
        final boolean code, shaders, pairs;

        Refresh(Context c, File dump, File pack, String id, boolean code, boolean wanted) {
            this.code = code;
            shaders = wanted || unreadOld(c, dump, pack, id) || failedOld(c, dump, pack, id);
            pairs = !shaders && pairsOld(c, dump, pack, id);
        }

        public boolean needed() { return code || shaders || pairs; }

        public Job adopt(DumpCheck.Result r, File pack) throws org.json.JSONException {
            Job j = Job.adopt(r, pack, code, shaders, pairs);
            if (j.keepsShaders() && j.file.isFile()) try {   // the driver's pass was cut off: its older library goes on being the built one
                Job was = Job.read(j.file);
                if (!was.gpuComplete() && was.oldBuilt() != null) j.oldBuilt(was.oldBuilt());
            } catch (IOException e) { /* damaged or of another format: nothing to take over */ }
            return j;
        }
    }

    /** After the cards have had the rewriter check to themselves, look once per file for updates of its other programs. */
    public static void autoPrograms(HomeScreen a, Game g) {
        String key = "programs:" + g.gameDir;
        if (panel == null || panel.a != a || !a.homeForeground() || !autoTried.add(key)) return;
        UPDATE_CHECKS.execute(() -> {
            for (Job j : PackService.otherPrograms(a, new File(g.gameDir), null)) a.runOnUiThread(() -> {
                if (panel == null || panel.a != a || !a.homeForeground() || ExitWatch.gameRunning(a)) { autoTried.remove(key); return; }
                try {
                    if (Job.unfinished(j.file)) return;   // the player may have started or stopped it during the check
                    j.save();
                    panel.startService(j, true);
                } catch (IOException | SecurityException e) { android.util.Log.w("nxpack", "program update: " + e); }
            });
        });
    }

    private static final java.util.Set<String> lining = java.util.concurrent.ConcurrentHashMap.newKeySet();   // files whose update by itself is looked at, or was just sent to the service
    private static final java.util.concurrent.ExecutorService UPDATE_CHECKS = java.util.concurrent.Executors.newSingleThreadExecutor(r -> new Thread(r, "nxpack-update-check"));   // after an app update every game has one

    /** Whether this file's update is looked at now, on its way into the line, or waits there */
    public static boolean liningUp(Context c, File dump) { return lining.contains(dump.getPath()) || waiting(c, dump); }

    /** The game file the active job reads. PrepareLine.active returns the path to job.json. */
    public static String active(Context c) {
        String path = PrepareLine.active(c);
        try { return path == null ? null : PackService.queuedJob(c, path).dump().getPath(); } catch (IOException e) { return null; }
    }

    private static boolean waiting(Context c, File dump) {
        for (Job j : line(PrepareLine.queued(c))) if (GameList.samePath(j.dump().getPath(), dump.getPath())) return true;
        return false;
    }

    /** The games that wait, in the order they come: the service's line, then those whose shader parts are gone over after an app update (drainGpuQueue) */
    public static List<Job> line(List<String> paths) {
        List<Job> out = new ArrayList<>();
        for (String path : paths) {
            try { out.add(Job.queued(new File(path), PrepareQueue.request(paths, path))); }
            catch (IOException e) { android.util.Log.w("nx", "a queued job cannot be read: " + path, e); }
        }
        if (panel != null) for (Job j : new ArrayList<>(panel.gpuQueue.values())) {
            String path = j.file.getPath();
            if (!path.equals(panel.activeSeen) && !paths.contains(path)) out.add(j);
        }
        return out;
    }

    /** Whether the background code update of this dump was started in this process already (autoCodeUpdate tries once): the card then offers a tap to retry instead of waiting for ever */
    public static boolean codeUpdateTried(File dump) { return autoTried.contains("code:" + dump.getPath()); }

    /**
     * Whether this app made the pack, so the launcher may update its code by itself: its pack.tsv's made_by row (written by the phone's pack step), else, for a pack
     * made before that row, the job beside the dump that says it made this pack folder (job.json own_pack). Without either, the pack is treated as other tools'.
     * Reads files: call it off the main thread
     */
    public static boolean ownPack(File dump, File packDir, String titleId) {
        for (File f : new File[] {dump, packDir}) if (CopyPlan.otherApp(f.getPath(), BuildConfig.APPLICATION_ID) != null) return false;   // another app's storage: no update by itself (Job.notAnotherApps)
        try {
            if (Pack.read(packDir).madeByApp()) return true;
            File jf = Job.fileOf(DumpCheck.workOf(dump, titleId));
            if (!jf.isFile()) return false;
            Job j = Job.read(jf);
            return j.ownsPack() && GameList.samePath(j.pack().getPath(), packDir.getPath());
        } catch (IOException | RuntimeException e) {
            return false;
        }
    }

    /** Whether a job (any game's) runs now, so a background shader update of another card waits for it */
    public static boolean busy(HomeScreen a) { return panel != null && panel.a == a && panel.alive(); }

    /** Called by the ready tile's background check, including tiles for generated builds. */
    public static Job gpuRecheck(Context a, Game g) {
        File dump = new File(g.gameDir);
        if (!gpuAccess(a, g.gameDir, g.packDir)) return null;
        File f = Job.fileOf(DumpCheck.workOf(dump, g.titleId));
        try {
            Job j = f.isFile() ? Job.read(f) : null;
            return j != null && g.titleId.equals(j.titleId())
                    && GameList.samePath(g.gameDir, j.dump().getPath()) && GameList.samePath(g.packDir, j.pack().getPath())
                    && j.homeGpuPass(a) ? j : null;
        } catch (IOException e) { return null; }
    }

    private static boolean gpuAccess(Context c, String dump, String pack) {
        return android.os.Environment.isExternalStorageManager()
                || CopyPlan.inApp(AppStorage.root(c), dump) && CopyPlan.inApp(AppStorage.root(c), pack);
    }

    public static void queueGpuRecheck(HomeScreen a, Job j) {
        if (panel != null && panel.a == a && !j.file.equals(panel.gpuSent)) {
            panel.gpuQueue.put(j.file, j);
            panel.scheduleTick();
        }
    }

    /** The shader update job of this game's card (its dump and pack): the card's job when it has one, else the remembered job.json; null when none is for this game */
    public static Job cardJob(HomeScreen a, Game g) {
        Job j = panel != null && panel.a == a ? panel.job : null;
        if (j == null) {
            File f = Job.remembered(a);
            try { j = f != null && f.isFile() ? Job.read(f) : null; } catch (IOException e) { j = null; }
        }
        return j != null && GameList.samePath(g.gameDir, j.dump().getPath()) && GameList.samePath(g.packDir, j.pack().getPath()) ? j : null;
    }

    /** Whether a folder or .nup is a dump Prepare can start from: an update, or a base game with its code and RomFS (Pack.isDump; DumpCheck checks it fully) */
    public static boolean isDump(File dir) { return Pack.isDump(dir); }
    public static void resume(HomeScreen a) {
        launcherVisible = true;
        if (panel != null && panel.a == a) panel.resume();
        sampleCtx = a.getApplicationContext();
        samplePump(sampleCtx);
        verifyNotBefore = Math.max(verifyNotBefore, SystemClock.elapsedRealtime() + SampleQueue.SETTLE_MS);
        verifyPump(sampleCtx);
        a.verifyTick();
    }

    public static void pause(HomeScreen a) {
        launcherVisible = false;
        sampleUi.removeCallbacks(VERIFY_RUN);
        sampleUi.removeCallbacks(SAMPLE_RUN);
        if (verifyRunning != null) stopVerify(a);
        if (SAMPLES.running() != null) stopSample(a, SAMPLES.playTakesLead());
        if (panel != null && panel.a == a) panel.pause();
    }

    /** Whether a Prepare job is shown now (its game's tile carries the ring; the card itself is only in the sheet) */
    public static boolean showing() { return panel != null && panel.view.getVisibility() == View.VISIBLE; }
    /** The job's own Manage sheet (Forget, the deletes), from the game's ⋯ while its card is the progress card */
    public static void manageJob(HomeScreen a) { if (panel != null && panel.a == a) panel.manage(); }
    /** The progress of the job the card shows, 0..1, or -1 when no card shows (a tile's ring; MainActivity.workTick) */
    public static float progress() {
        Job j = panel != null && panel.view.getVisibility() == View.VISIBLE ? panel.job : null;
        if (j == null) return -1f;
        return part(j);
    }

    /** The same share for the current card and for a paused update on another tile. */
    public static float part(Job j) {
        return j.outdated() ? 0f : j.percent() / 100f;
    }

    /** The tile ring's states (MainActivity.workTick): the job runs, waits to start (the ring goes round), is paused (battery, the user), failed, or done */
    public static final int TILE_RUNNING = 0, TILE_QUEUED = 1, TILE_PAUSED = 2, TILE_FAILED = 3, TILE_DONE = 4;

    /** Which state the job's tile shows: from the job's own state, never from the words */
    public static int tileState() {
        Job j = currentJob();
        if (j == null) return TILE_RUNNING;
        String st = j.state();
        boolean alive = panel.alive();
        if ("failed".equals(st)) return TILE_FAILED;
        if ("done".equals(st)) return j.outdated() ? TILE_PAUSED : TILE_DONE;
        if ("paused".equals(st)) return TILE_PAUSED;
        if ("pending".equals(st) || !alive && "running".equals(st)) return TILE_QUEUED;
        return TILE_RUNNING;
    }

    /** The service can still be alive while the job waits for power or a game to close. */
    public static boolean paused() { return panel != null && panel.job != null && "paused".equals(panel.job.state()); }

    public static String progressLine() {
        if (panel == null || panel.job == null) return "";
        if (panel.notIncluded) return Tx.s(R.string.prepare_could_not_prepare);
        if ("running".equals(panel.job.state()) && !panel.alive() && !panel.job.gpuPhase()) return Tx.s(R.string.job_resume);
        return panel.job.summary(true);
    }

    public static String workText() {
        if (panel == null || panel.job == null) return "";
        Job job = panel.job;
        if (panel.notIncluded) return Tx.s(R.string.common_not_in_this_app_version);
        if ("running".equals(job.state()) && !panel.alive() && !job.gpuPhase()) return Tx.s(R.string.job_resume);
        return job.summary(false);
    }

    /** The service may hand the card to the next game before the old page or tile is replaced. */
    public static Job currentJob() { return panel != null && panel.view.getVisibility() == View.VISIBLE ? panel.job : null; }

    public static boolean current(Job shown) {
        Job j = currentJob();
        return shown != null && j != null && j.sameRequest(shown);
    }

    public static boolean finished(Job shown) {
        return shown != null && panel != null && panel.finished != null && panel.finished.sameRequest(shown);
    }

    /** The card's button that pauses, resumes, starts or retries the job, or null while the card offers none */
    public static TextView goButton(Job shown) { return current(shown) && panel.go.getVisibility() == View.VISIBLE && panel.go.isEnabled() ? panel.go : null; }

    /** The job's game name */
    public static String jobName() { return panel != null && panel.job != null ? panel.job.name() : ""; }

    /** The job's game as its card lists it (a tile of a game not listed yet loads its picture through it), or null */
    /** Shows the job: as a sheet, or in the Groups look as the game's own page */
    static void reveal(HomeScreen a) {
        Game g = Ui.groups() ? jobGame() : null;
        if (g != null && working(g)) a.openWork(g); else sheet(a);
    }

    /** The folders of the jobs that prepared this very game file: beside it, in &lt;title ID&gt;-work or a build's folder there, with a job.json that names the game and the file. Reads files */
    public static java.util.List<File> jobsOf(Game g) {
        java.util.List<File> out = new java.util.ArrayList<>();
        File root = workRoot(g);
        java.util.List<File> works = new java.util.ArrayList<>(java.util.List.of(root));
        File[] builds = root.listFiles(File::isDirectory);
        if (builds != null) works.addAll(java.util.Arrays.asList(builds));
        for (File w : works) {
            File f = Job.fileOf(w);
            if (!f.isFile()) continue;
            try {
                Job j = Job.read(f);
                if (j.titleId().equals(g.titleId) && GameList.samePath(j.dump().getPath(), g.gameDir)) out.add(f.getParentFile());
            } catch (IOException | RuntimeException e) { android.util.Log.w("nxpack", "Remove game: " + f + " cannot be read, so its folder stays: " + e); }
        }
        return out;
    }

    /** Where jobs keep their work for a game (DumpCheck.workOf, for every build) */
    public static File workRoot(Game g) { return new File(new File(g.gameDir).getAbsoluteFile().getParentFile(), g.titleId + "-work"); }

    /** Whether a preparation of this game runs or waits in the queue */
    public static boolean waits(Context c, Game g) {
        java.util.function.Predicate<Job> uses = j -> PackService.uses(j, g.gameDir, g.packDir);
        String path = PrepareLine.active(c);
        try { if (path != null && uses.test(PackService.queuedJob(c, path))) return true; } catch (IOException e) { /* being replaced: the queue tells */ }
        for (Job j : line(PrepareLine.queued(c))) if (uses.test(j)) return true;
        return false;
    }

    private static final long CHECK_STOP_MS = 30_000;

    /**
     * Remove game: ends all work on this game, its preparation (running, paused or waiting) and the checks of its pack, and waits until nothing writes its files. Off the main
     * thread. False when something of it still runs, or when another preparation of the same title does: they share the title's temporary files
     */
    public static boolean stopFor(Context c, Game g) {
        File pack = new File(g.packDir);
        String path = PrepareLine.active(c);
        try {
            Job j = path == null ? null : PackService.queuedJob(c, path);
            if (j != null && j.titleId().equalsIgnoreCase(g.titleId) && !PackService.uses(j, g.gameDir, g.packDir)) return false;
        } catch (IOException e) { /* being replaced, or gone */ }
        sampleUi.post(() -> {
            String key = pack.getPath();
            if (SAMPLES.cancel(key)) stopSample(c, key);
            if (key.equals(verifyRunning)) stopVerify(c);
            if (panel != null) panel.gpuQueue.values().removeIf(j -> PackService.uses(j, g.gameDir, g.packDir));
        });
        if (!PackService.drop(c, g.gameDir, g.packDir) || waits(c, g)) return false;
        File layer = new File(pack, "shaders/" + LayerDir.NAME);
        for (long end = SystemClock.elapsedRealtime() + CHECK_STOP_MS; sampling(pack) || LayerPending.building(layer, System.currentTimeMillis()); SystemClock.sleep(200))
            if (SystemClock.elapsedRealtime() > end) return false;
        return true;
    }

    /** The files of these jobs are gone: the launcher no longer shows or remembers one of them */
    public static void jobsGone(Context c, java.util.List<File> dirs) {
        File kept = Job.remembered(c);
        if (kept != null && dirs.contains(kept.getParentFile())) Job.remember(c, null);
        if (panel != null && panel.job != null && dirs.contains(panel.job.dir())) { panel.job = null; panel.show(); }
    }

    public static Game jobGame() { return panel != null && panel.job != null ? game(panel.job).listed(panel.a) : null; }

    /** The game a job prepares, as its card will name it */
    public static Game game(Job job) { return new Game(job.titleId(), job.name(), job.dump().getPath(), job.pack().getPath()); }

    private static android.app.AlertDialog sheetDialog;

    /** Whether the job's sheet is open (the list must not take its card away) */
    static boolean sheetShowing() { return sheetDialog != null && sheetDialog.isShowing(); }

    public static void closeSheet() { if (sheetDialog != null && sheetDialog.isShowing()) sheetDialog.dismiss(); }

    /** The progress card in a sheet over Home, the only place the card is shown: a game's tile that is being prepared opens it (Pause, Retry, Play, Manage and the rest of what the card has) */
    public static void sheet(HomeScreen a) {
        if (panel == null || panel.a != a || panel.view.getVisibility() != View.VISIBLE) return;
        closeSheet();
        View v = panel.view;
        if (v.getParent() instanceof android.view.ViewGroup) ((android.view.ViewGroup) v.getParent()).removeView(v);
        // A rounded sheet at the bottom over Home: the card (game, one progress bar, the step in words, Pause / Resume / Retry / Play, ⋯ Manage, details smaller below) and a Close button.
        // A tap outside, Back (B on a controller) or Close closes it; the job keeps running behind it
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        android.widget.ScrollView sv = new android.widget.ScrollView(a);
        sv.addView(v);
        box.addView(sv, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        AlertDialog[] dlg = new AlertDialog[1];
        Button close = Ui.button(a, Tx.s(R.string.common_close), Ui.Kind.QUIET, x -> dlg[0].dismiss());
        Ui.add(box, close, 8);
        dlg[0] = sheetDialog = new PadFocus.Builder(a).setView(box).create();
        sheetDialog.setCanceledOnTouchOutside(true);
        sheetDialog.setOnDismissListener(d -> { sv.removeAllViews(); box.removeAllViews(); });
        android.view.Window w = sheetDialog.getWindow();
        if (w != null) {
            w.setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(0));   // the card brings its own rounded corners
            w.setGravity(android.view.Gravity.BOTTOM);
        }
        sheetDialog.show();
    }

    /** Whether the progress card shows this game: its card in the list is then the progress card, one card per game. An update of the game goes into a pack of its own, so the pack may differ */
    public static boolean shows(Game g) {
        Job j = currentJob();
        return j != null && j.titleId().equals(g.titleId) && GameList.samePath(g.gameDir, j.dump().getPath());
    }

    /** Whether the game's job is under way: running, waiting, paused or failed */
    public static boolean working(Game g) { return shows(g) && tileState() != TILE_DONE; }

    public static boolean activityResult(HomeScreen a, int request, int result, Intent data) {
        if (request != PICK_DUMP) return false;
        if (result != HomeScreen.RESULT_OK || data == null || data.getData() == null || panel == null || panel.a != a) return true;
        String path = PathUtil.treeToPath(data.getData());
        if (path == null) a.error(Tx.s(R.string.err_folder_not_on_storage, data.getData()));
        else panel.picked(new File(path), false, null);
        return true;
    }

    /** adb: am start -n dev.nxnative.android/.MainActivity (play app: dev.nxnative.android.play/dev.nxnative.android.MainActivity) --es ondevice_dump <dump folder> [--ez ondevice_start true] [--ez ondevice_pause true]
     *  [--es ondevice_pack <pack folder>] [--ez show_when_locked true] (TESTING.md). ondevice_pack: the job writes its pack there instead of the app's
     *  packs/<id> (AppStorage.pack), and a pack already there or beside the dump is not adopted (agents' test runs: <work>/ondevice/test-pack, so the user's pack is never written) */
    public static void fromIntent(HomeScreen a, Intent i) {
        if (panel != null && panel.a != a) return;   // a panel of an activity gone (the launcher was recreated on its Settings page)
        // Tests over adb on a locked phone: the launcher shows over the lock screen (it stays locked; only this screen shows), so its screen can be checked and captured
        if (i.getBooleanExtra("show_when_locked", false)) { a.setShowWhenLocked(true); a.setTurnScreenOn(true); a.getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON); }
        String dump = i.getStringExtra("ondevice_dump");
        String pack = i.getStringExtra("ondevice_pack");
        if (dump != null && panel != null) panel.picked(new File(dump), i.getBooleanExtra("ondevice_start", false), pack == null ? null : new File(pack));
        if (i.getBooleanExtra("ondevice_pause", false) && panel != null) panel.pauseJob("adb");
    }

    /** Recheck the selected request after a dialog or a queue handover. Even the same file may now hold another job. */
    static int queuedTurn(Context c, Job selected) {
        List<String> paths = PrepareLine.queued(c);
        String path = selected.file.getPath();
        int at = paths.indexOf(path);
        if (at >= 0) try {
            if (selected.sameRequest(Job.queued(selected.file, PrepareQueue.request(paths, path)))) return at;
        } catch (IOException e) { android.util.Log.w("nx", "a queued job cannot be read: " + path, e); }
        return -1;
    }

    public static void first(HomeScreen a, Job selected) {
        if (queuedTurn(a, selected) > 0) a.startService(new Intent(a, PackService.class)
                .setAction(PackService.ACTION_QUEUE_FIRST).setIdentifier(PackService.identifier(selected)).putExtra(PackService.EXTRA_JOB, selected.file.getPath()));
    }

    public static void queuedDetails(HomeScreen a, Job selected) {
        if (panel != null && panel.a == a) panel.showQueued(selected);
    }

    private static final class Panel implements ServiceConnection {
        final HomeScreen a;
        final LinearLayout view, card;
        final TextView head, title, status, detail, tile;
        final ProgressBar bar;
        final Button go, anyway, update, skip, report;
        final Ui.Details why;   // a failed job's technical part (the tool's error, the folders, the logs), closed by default
        final Ui.Action play;
        final View more;
        final Button queueButton;
        /** The job (file and creation time) whose game this app put into the list ("added" in the ondevice prefs): once per job, so a game the user removed stays removed */
        static String addedKey(Job j) { return j.file.getPath() + "@" + j.created(); }
        final Handler h = new Handler(Looper.getMainLooper());
        final Messenger client = new Messenger(new Handler(Looper.getMainLooper(), this::onMessage));
        Messenger service;
        boolean bound, resumed, offerNotify;
        long resumedAt;
        Job job, finished;
        final java.util.Map<File, Job> gpuQueue = new java.util.LinkedHashMap<>();
        private String activeSeen;   // the job the service worked on at the last look
        File gpuSent, silentGpu;
        private String placedFor;   // which job the list was last built for
        private String metaLine;   // the game's version and publisher from its .nup, shown before the state
        boolean notIncluded;
        boolean jobAlive;   // the service said its worker runs this job

        Panel(HomeScreen a) {
            this.a = a;
            // A card while there is a job: its heading, a line on what preparing is, then the job in a soft inner card: its name and ⋯ Manage at the top right,
            // the state, the progress, then Pause / Resume / Retry and Play. Forget and the deletes are in Manage, never beside Play. No job, no card: "+ Add game"
            // is where preparing starts
            view = Ui.card(a);
            card = view;   // one card: the heading and ⋯ Manage, the state, the progress, the buttons
            LinearLayout top = Ui.row(a);
            top.setGravity(android.view.Gravity.TOP);
            // laid out as a game card (MainActivity.gameCard): the game's tile, its name and state line, ⋯; MainActivity puts it into the game list
            tile = Ui.tile(a, "", 52);
            top.addView(tile);
            head = Ui.text(a, "", 17, R.color.bn_text, 700);
            head.setMaxLines(2);
            head.setEllipsize(android.text.TextUtils.TruncateAt.END);
            title = Ui.small(a, "");
            LinearLayout tc = new LinearLayout(a);   // in a column of its own, as the game cards: a bare TextView with weight kept its first (one-line) height
            tc.setOrientation(LinearLayout.VERTICAL);
            tc.setPadding(dp(14), 0, dp(4), 0);
            tc.addView(head);
            tc.addView(title);
            top.addView(tc, Ui.weight());
            // ⋯: a listed game's own Manage (Game settings, saves, packs ... and Preparing, which leads here: manageJob); a game not listed yet: the job's
            more = Ui.more(a, Tx.s(R.string.prepare_manage), v -> { Game g = job != null ? listedGame(job) : null; if (g != null) a.manageGame(g); else manage(); });
            LinearLayout.LayoutParams mp = (LinearLayout.LayoutParams) more.getLayoutParams();
            mp.leftMargin = dp(8);
            top.addView(more, mp);
            card.addView(top);
            status = Ui.body(a, "");
            status.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);   // what the job does, said when it changes (step, pause, stop)
            Ui.add(card, status, 10);
            bar = Ui.progress(a);
            bar.setMax(100);
            Ui.add(card, bar, 10);
            detail = Ui.small(a, "");
            Ui.add(card, detail, 8);
            why = Ui.details(a, "");
            Ui.add(card, why, 4);
            go = Ui.button(a, "", Ui.Kind.TONAL, v -> goOrPause());
            go.setPadding(dp(12), 0, dp(12), 0);   // "Prepare again" fits half a narrow card
            go.setMinHeight(dp(56));
            go.setMinimumHeight(dp(56));
            play = Ui.action(a, R.drawable.ic_play, Tx.s(R.string.common_play), Ui.Kind.PRIMARY, v -> play());
            play.label.setSingleLine(false);
            Ui.add(card, Ui.pair(a, go, play), 16);
            // a failed job whose check can be relaxed (PrepareText.FIX_ANYWAY): asked first, with what may go wrong
            anyway = Ui.button(a, Tx.s(R.string.prepare_try_anyway_3), Ui.Kind.SOFT, v -> tryAnyway());
            anyway.setVisibility(View.GONE);
            Ui.add(card, anyway, 8);
            // a whole Prepare of a game the layer covers that stopped in its shader translation: finish with the code only and play (canSkip)
            skip = Ui.button(a, PrepareText.SKIP_SHADERS(), Ui.Kind.SOFT, v -> { if (canSkip(job)) skipShaders(job); });
            skip.setVisibility(View.GONE);
            Ui.add(card, skip, 8);
            // a failed job that this app build cannot finish (PrepareText.FIX_UPDATE): the release app's updater, where it has one
            update = Ui.button(a, Tx.s(R.string.common_check_for_updates), Ui.Kind.SOFT, v -> Updater.checkNow(a));
            update.setVisibility(View.GONE);
            Ui.add(card, update, 8);
            report = Ui.button(a, Tx.s(R.string.report_problem), Ui.Kind.SOFT, v -> ReportUi.of(a).prepare(job));
            report.setVisibility(View.GONE);
            Ui.add(card, report, 8);
            queueButton = Ui.button(a, Tx.s(R.string.prepare_queue), Ui.Kind.SOFT, v -> showQueue());
            for (TextView label : new TextView[]{go, anyway, skip, update, report, queueButton, why.toggle, why.copy}) {
                label.setEllipsize(null);
                label.setMaxLines(Integer.MAX_VALUE);
            }
            refreshQueue();
            load();
            show();
        }

        int dp(int v) { return Math.round(v * a.getResources().getDisplayMetrics().density); }

        void detach() {
            keepScreen(false);
            pause();
        }

        /** Settings › Keep the screen on while preparing: the window's FLAG_KEEP_SCREEN_ON while the job runs (or waits to go on by itself) and Home shows its card */
        private boolean screenKept;
        void keepScreen(boolean on) {
            if (on == screenKept) return;
            screenKept = on;
            if (on) a.getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            else a.getWindow().clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            android.util.Log.i("nxpack", "keep screen on while preparing: " + (on ? "on" : "off"));
        }

        void resume() {
            resumed = true;
            if (offerNotify) offerNotifications();
            gpuSent = null;
            resumedAt = SystemClock.elapsedRealtime();
            if (!bound) bound = a.bindService(new Intent(a, PackService.class), this, 0);   // 0: only while the service runs; never starts it
            tick();
            if (job != null && job.interruptedGpuPass()) queueGpuRecheck(a, job);
            h.postDelayed(this::resumeCutOff, 2600);   // after alive()'s wait for the binding
        }

        /**
         * A Prepare cut off while it ran by an app update (Android brings its service back only after a kill): it still holds the line's first place, so every other game's
         * update waits for it. It goes on by itself, and is tried again only if it was seen running since; the service takes the next one, or frees the place, when it cannot
         */
        private void resumeCutOff() { resumeCutOff(CHECKS_S); }

        /** Home first looks at every game, as long as that takes no more than the seconds left: the updates it finds are in the line then, and the service puts the short ones first */
        private void resumeCutOff(int left) {
            String active = PrepareLine.active(a);
            if (active == null || alive() || ExitWatch.gameRunning(a) || PrepareLine.awaitingCharge(a)) return;
            if (left > 0 && (a.checking() || !lining.isEmpty())) { h.postDelayed(() -> resumeCutOff(left - 1), 1000); return; }
            if (!autoTried.add("cut:" + active)) return;
            try { a.startForegroundService(new Intent(a, PackService.class).setAction(PackService.ACTION_RESUME_QUEUE)); }
            catch (IllegalStateException e) { android.util.Log.w("nxpack", "the cut-off Prepare waits: " + e); return; }
            h.postDelayed(() -> {
                if (alive()) autoTried.remove("cut:" + active);   // it goes on: cut off once more, it is started once more
                if (!occupied()) a.refresh();   // nothing to go on with: the place is free now
            }, 3000);
            scheduleTick();
        }

        void pause() {
            resumed = false;
            h.removeCallbacksAndMessages(null);
            if (bound) {
                if (service != null) {
                    Message m = Message.obtain(null, PackService.MSG_UNREGISTER);
                    m.replyTo = client;
                    try { service.send(m); } catch (RemoteException e) { /* gone */ }
                }
                a.unbindService(this);
                bound = false;
                service = null;
                jobAlive = false;
            }
        }

        private final Runnable poll = this::tick;

        void scheduleTick() {
            if (resumed && !h.hasCallbacks(poll)) h.postDelayed(poll, 1000);
        }

        // Read the job and receipts on Resume, then only while a job or queue needs attention.
        void tick() {
            if (!resumed) return;
            collectCompleted();
            refreshQueue();
            if (service == null || !jobAlive) load();
            show();
            drainGpuQueue();
            if (jobAlive || view.getVisibility() == View.VISIBLE || queueButton.getVisibility() == View.VISIBLE
                    || !gpuQueue.isEmpty() || gpuSent != null) scheduleTick();
        }

        void refreshQueue() {
            List<String> waiting = PrepareLine.queued(a);
            String active = PrepareLine.active(a);
            if (activeSeen != null && !activeSeen.equals(active)) worked(new File(activeSeen));
            activeSeen = active;
            queueButton.setVisibility(waiting.isEmpty() ? View.GONE : View.VISIBLE);
            String now = active + " " + waiting + " " + gpuQueue.keySet();
            if (!now.equals(lineSeen)) { lineSeen = now; a.lineChanged(); }
        }

        /** A preparation that ended made the shader parts too: its game does not wait to have them gone over any more */
        private void worked(File f) {
            if (!gpuQueue.containsKey(f)) return;
            try { if (!Job.read(f).homeGpuPass(a)) gpuQueue.remove(f); }
            catch (IOException e) { gpuQueue.remove(f); }   // its job is gone
        }

        void showQueue() {
            List<String> paths = PrepareLine.queued(a);
            if (paths.isEmpty()) { refreshQueue(); return; }
            String[] labels = new String[paths.size()];
            Job[] jobs = new Job[paths.size()];
            for (int i = 0; i < labels.length; i++) {
                try {
                    jobs[i] = Job.queued(new File(paths.get(i)), PrepareQueue.request(paths, paths.get(i)));
                    labels[i] = jobs[i].name();
                }
                catch (IOException e) { labels[i] = paths.get(i); }
            }
            PadFocus.Builder dialog = new PadFocus.Builder(a);
            dialog.setTitle(Tx.s(R.string.prepare_queue))
                    .setItems(labels, (d, i) -> {
                        if (jobs[i] != null) showQueued(jobs[i]);
                        else removeQueued(null, paths.get(i));
                    })
                    .setNegativeButton(Tx.s(R.string.common_close), null);
            if (!alive()) dialog.setPositiveButton(Tx.s(R.string.prepare_resume), (d, w) -> resumeQueue(null));
            dialog.show();
        }

        void showQueued(Job selected) {
            List<String> paths = PrepareLine.queued(a);
            List<Job> waiting = line(paths);
            int at = 0;
            while (at < waiting.size() && !selected.sameRequest(waiting.get(at))) at++;
            if (at == waiting.size()) { refreshQueue(); return; }
            String path = selected.file.getPath();
            String turn = Tx.s(at == 0 ? R.string.groups_next : R.string.groups_waiting);
            PadFocus.Builder dialog = new PadFocus.Builder(a);
            dialog.setTitle(selected.name())
                    .setMessage(turn + "  " + (at + 1) + " / " + waiting.size() + "\n\n" + selected.dump())
                    .setNegativeButton(Tx.s(R.string.common_close), null);
            if (paths.contains(path)) {
                dialog.setNeutralButton(Tx.s(R.string.common_remove), (d, w) -> removeQueued(selected, path));
                if (at > 0) dialog.setPositiveButton(Tx.s(R.string.groups_first), (d, w) -> first(a, selected));
                else if (!alive() && PrepareLine.active(a) == null)
                    dialog.setPositiveButton(Tx.s(R.string.prepare_resume), (d, w) -> {
                        if (queuedTurn(a, selected) == 0 && PrepareLine.active(a) == null) resumeQueue(selected);
                    });
            }
            dialog.show();
        }

        private void removeQueued(Job selected, String path) {
            String name = selected != null ? selected.name() : path;
            confirm(name, Tx.s(R.string.prepare_cancel_queued_name, name), Tx.s(R.string.common_remove), () -> {
                if (selected != null && queuedTurn(a, selected) < 0) return;
                a.startService(new Intent(a, PackService.class).setAction(PackService.ACTION_CANCEL_QUEUED)
                        .setIdentifier(selected == null ? null : PackService.identifier(selected)).putExtra(PackService.EXTRA_JOB, path));
            });
        }

        private void resumeQueue(Job selected) {
            if (alive()) return;
            boolean inPack = android.os.Build.VERSION.SDK_INT >= 35;
            Intent start = new Intent(a, inPack ? PrepareResumeActivity.class : PackService.class).setAction(PackService.ACTION_RESUME_QUEUE);
            if (selected != null) start.setIdentifier(PackService.identifier(selected)).putExtra(PackService.EXTRA_JOB, selected.file.getPath());
            if (inPack) a.startActivity(start);
            else a.startForegroundService(start);
        }

        void collectCompleted() {
            File[] receipts = Job.completedDir(a).listFiles((dir, name) -> name.endsWith(".job"));
            if (receipts == null) return;
            for (File receipt : receipts) {
                try {
                    Job done = Job.readCompleted(receipt);
                    if (done == null && Job.completedAway(a, receipt)) continue;   // its card is out: asked again
                    if (done != null && (ready(done) || playable(done))) { if (!addedKey(done).equals(Prefs.open(a, "ondevice").getString("added", ""))) addGame(done); }
                    else if (done != null && Job.unfinished(done.file)) keepCard(done);
                    java.nio.file.Files.deleteIfExists(receipt.toPath());
                } catch (IOException e) {
                    android.util.Log.w("nxpack", "Could not read finished Prepare", e);
                }
            }
        }

        /** Look only at queued work. The service rereads the job and receipt before taking ownership. */
        void drainGpuQueue() {
            if (gpuQueue.isEmpty() || gpuSent != null || !a.homeForeground() || !resumed || alive()
                    || PrepareLine.awaitingCharge(a) || !PrepareLine.queued(a).isEmpty() || sampleAny() || GameCopy.running()
                    || SystemClock.elapsedRealtime() < sampleNotBefore || ExitWatch.gameRunning(a)) return;
            Job j = job != null && !"done".equals(job.state()) && !job.stopped()
                    ? (job.interruptedGpuPass() ? gpuQueue.get(job.file) : null) : gpuQueue.values().iterator().next();
            if (j == null || PackUi.busy(j.titleId())) return;
            gpuQueue.remove(j.file);
            if (!listed(j) || !gpuAccess(a, j.dump().getPath(), j.pack().getPath())) return;
            Intent i = new Intent(a, PackService.class).setAction(PackService.ACTION_GPU_RECHECK).setIdentifier(PackService.identifier(j)).putExtra(PackService.EXTRA_JOB, j.file.getPath())
                    .putExtra(PackService.EXTRA_RECHECK_REPLY, new android.os.ResultReceiver(h) {
                        @Override protected void onReceiveResult(int result, Bundle data) {
                            if (j.file.equals(gpuSent)) gpuSent = null;
                        }
                    });
            try {
                a.startForegroundService(i);
                gpuSent = silentGpu = j.file;
                if (!bound) bound = a.bindService(new Intent(a, PackService.class), this, 0);
            } catch (IllegalStateException e) { android.util.Log.i("nxpack", "GPU recheck deferred: " + e); }
        }

        void load() {
            String active = PrepareLine.active(a);
            File f = active == null ? Job.remembered(a) : new File(active);
            if (f == null) { job = null; return; }
            try {
                job = active == null ? Job.read(f) : PackService.queuedJob(a, active);
            } catch (IOException e) {
                job = null;
            }
        }

        @Override public void onServiceConnected(ComponentName n, IBinder b) {
            service = new Messenger(b);
            Message m = Message.obtain(null, PackService.MSG_REGISTER);
            m.replyTo = client;
            try { service.send(m); } catch (RemoteException e) { service = null; }
        }

        @Override public void onServiceDisconnected(ComponentName n) {   // the :pack process died
            service = null;
            jobAlive = false;
            gpuSent = null;
            if (resumed && job != null && job.interruptedGpuPass()) queueGpuRecheck(a, job);
            show();
        }

        @Override public void onBindingDied(ComponentName n) {
            service = null;
            jobAlive = false;
            if (bound) { a.unbindService(this); bound = false; }
            if (resumed) bound = a.bindService(new Intent(a, PackService.class), this, 0);
        }

        boolean onMessage(Message m) {
            if (m.what != PackService.MSG_STATE) return false;
            Bundle d = m.getData();
            Job j = Job.of(new File(d.getString("file", "")), d.getString("job", "{}"));
            boolean changed = j != null && (job == null || !j.sameRequest(job));
            if (j != null) job = j;
            boolean ran = jobAlive;
            jobAlive = d.getBoolean("alive");
            if (changed) refreshQueue();
            if (ran && !jobAlive && silentGpu == null) h.postDelayed(a::refresh, 1500);   // done, paused or failed: the line is free, the cards whose update waited are checked again
            scheduleTick();   // also pick up the final receipt when the service announces completion
            show();
            return true;
        }

        /** Whether the service's worker is running the job now (or may be: just resumed, the binding not yet answered) */
        boolean alive() { return jobAlive || (service == null && SystemClock.elapsedRealtime() - resumedAt < 2500 && job != null && "running".equals(job.state())); }

        private String needSeen;   // the last "needs a tap" kind of the job shown (null: none); needBase: a job has been shown already, so a change is news
        private boolean needBase;

        /**
         * What the job waits on the player for, in its state and never its words: it failed (Retry, Try anyway, Skip, Check for updates).
         * A running or deliberately paused job needs nothing: the tile's ring is enough
         */
        static String needsTap(Job j) {
            String st = j.state();
            if ("failed".equals(st)) return "failed";
            return null;
        }

        /** A job that newly needs a tap while Home shows opens its sheet by itself (once per change; a job already waiting when Home was built does not, its tile shows the ring) */
        private void autoSheet(String need) {
            if (job != null && (job.gpuRecheck() || job.file.equals(silentGpu))) need = null;
            boolean news = needBase && need != null && !need.equals(needSeen);
            needSeen = need;
            needBase = true;
            if (news && resumed && !sheetShowing()) reveal(a);
        }

        void show() {
            boolean alive = job != null && alive();
            boolean ready = job != null && ready(job);
            if (ready && !job.gpuPhase()) finished = job;
            else if (job != null && finished != null && job.sameRequest(finished)) finished = null;
            // A finished job: its game goes into the list with its pack (once), and the card goes: Play is on the game's card
            // (also one that ended while Home was closed and whose shaders an app update has made old since: playable)
            if (job != null && (job.gpuPhase() || !alive) && !addedKey(job).equals(Prefs.open(a, "ondevice").getString("added", "")) && (ready || playable(job))) addGame(job);
            boolean was = view.getVisibility() == View.VISIBLE;
            if (job == null || onGameCard(job, ready, alive)) { keepScreen(false); view.setVisibility(View.GONE); placedFor = null; needSeen = null; needBase = false; closeSheet(); if (was) a.refresh(); return; }
            view.setVisibility(View.VISIBLE);
            // The list puts this card where its game's card would be. When the card switches to another game's job, the list has to be rebuilt too.
            // That happens after an APK update: the card first shows another game's finished job, then a background shader update takes it over,
            // and without a rebuild the card stays in the first game's spot, hiding that game's card while the updated game shows twice
            String key = addedKey(job);
            if (!was || !key.equals(placedFor)) {
                if (was) closeSheet();
                placedFor = key;
                oldAt = 0;
                a.refresh();   // this also hides the "no games yet" card while this one shows
                Ui.tileIcon(tile, null);   // the picture the game's card shows (the player's cover, its own, else the kept or online one), and its version and publisher before the state
                metaLine = null;
                Game g = game(job);
                boolean ownCover = Covers.show(tile, g);
                GameMeta.loadControl(job.dump(), Edition.control(a, g), ownCover ? null : g.titleId, null, m -> {
                    if (!key.equals(placedFor)) return;
                    if (m.icon != null && !ownCover) Ui.tileIcon(tile, m.icon);
                    metaLine = m.line();
                    if (metaLine != null) show();
                });
            }
            String st = job.state();
            String sim = "fake".equals(BuildConfig.NX_PACK_ENGINE) ? "  (simulated engine)" : "";
            head.setText(job.name());
            String n = job.name().trim();
            tile.setText(n.isEmpty() ? "?" : n.substring(0, n.offsetByCodePoints(0, 1)).toUpperCase(Locale.ROOT));
            // A job of a game this app version does not include (made by an APK that had it): one sentence, nothing to press but ⋯ (Forget, the deletes)
            String notIncluded = Profile.missing(job.titleId(), job.name());
            this.notIncluded = notIncluded != null;
            boolean failed = "failed".equals(st), outdated = job.outdated();   // outdated: finished for an earlier app version, its update not begun
            title.setText((metaLine != null ? metaLine + " \u00b7 " : "") + (notIncluded != null ? Tx.s(R.string.common_not_in_this_app_version) : outdated ? Tx.s(R.string.game_update_shaders) : "done".equals(st) ? Tx.s(R.string.prepare_prepared) : "pending".equals(st) ? Tx.s(R.string.prepare_ready_to_prepare) : failed ? Tx.s(R.string.prepare_could_not_prepare)
                    : "paused".equals(st) ? Tx.s(R.string.prepare_paused) : Tx.s(R.string.common_preparing)) + (job.tryAnyway() ? Tx.s(R.string.prepare_tried_anyway) : "") + sim);
            boolean optionalGpu = job.gpuPhase() && "running".equals(st);
            ComputeProgress compute = job.driverProgress();
            status.setText(notIncluded != null ? notIncluded : optionalGpu ? job.gpuStepText() : job.statusText(alive));
            boolean measuring = optionalGpu && (compute == null || !compute.measures());   // it runs, so a full count is not the end: no 100 %
            bar.setProgress(job.percent());
            String pct = Tx.percent(part(job));
            String progress = compute != null && !measuring ? compute.detail(pct) : job.gpuPhase() ? pct : job.detailText(alive);
            bar.setStateDescription(progress);
            detail.setText(progress);
            bar.setVisibility(notIncluded != null || outdated ? View.GONE : View.VISIBLE);
            detail.setVisibility(notIncluded != null || outdated ? View.GONE : View.VISIBLE);
            why.set(failed || notIncluded != null ? job.errorDetail() : "");
            report.setVisibility(Reports.enabled() && !"done".equals(st) ? View.VISIBLE : View.GONE);
            boolean running = pausable(job, alive);
            boolean noFix = notIncluded != null || failed && PrepareText.FIX_NONE.equals(job.fix());   // nothing in this app can make it work: no Retry that cannot succeed
            boolean broken = failed && !alive && job.brokenApk(Job.installed(a));   // this app build cannot do it: no Retry until another install; an older pack may still play
            go.setText(running ? Tx.s(R.string.prepare_pause) : outdated ? Tx.s(R.string.settings_update) : "done".equals(st) && !job.apkChanged() ? Tx.s(R.string.common_prepare_again) : failed ? Tx.s(R.string.prepare_retry) : "pending".equals(st) ? Tx.s(R.string.prepare_start) : Tx.s(R.string.prepare_resume));
            go.setEnabled(!"done".equals(st) || job.apkChanged());
            go.setVisibility(noFix || broken ? View.GONE : View.VISIBLE);
            update.setVisibility(broken && Updater.available(a) ? View.VISIBLE : View.GONE);
            anyway.setVisibility(!alive && failed && !noFix && PrepareText.FIX_ANYWAY.equals(job.fix()) && !job.tryAnyway() ? View.VISIBLE : View.GONE);
            skip.setVisibility(notIncluded == null && !broken && canSkip(job) ? View.VISIBLE : View.GONE);
            keepScreen(running && Setting.KEEP_SCREEN_ON.get(a));
            play.setEnabled(ready && (!running || job.gpuPhase()) || !ready && playsOld(job));
            play.setVisibility(noFix ? View.GONE : View.VISIBLE);   // Play stays (disabled while it cannot start) so the card's layout does not jump; gone only when it never can
            autoSheet(needsTap(job));
        }

        /** Try anyway…: the warning first, then the job goes on with its checks relaxed (Job.tryAnyway) from where it stopped */
        void tryAnyway() {
            Job j = job;
            if (j == null || alive()) return;
            if (!"done".equals(j.stepState("identify")) && !Profile.anywayHolds(j.titleId())) { picked(j.dump(), true, null, false, false, false, j.program()); return; }   // asks with what it gives up (untested)
            new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_try_anyway_2)).setMessage(PrepareText.ANYWAY_WARNING())
                    .setPositiveButton(Tx.s(R.string.prepare_try_anyway_3), (d, w) -> {
                        if (a.needAccess(j.dump())) return;
                        try {
                            j.tryAnyway(true);
                            j.save();
                        } catch (IOException e) {
                            a.error(Tx.s(R.string.err_could_not_save_job, e.getMessage()));
                            return;
                        }
                        show();
                        startService(j);
                    })
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        }

        // A listed game whose shaders are being updated plays with its older library of the same ABI meanwhile (Pack.playableLibrary), as its own card did: the list
        // leaves that card out while this one shows (shows). Checked at most every 5 s: show runs every second and both read files
        private long oldAt; private boolean oldOk;
        boolean playsOld(Job j) {
            long now = android.os.SystemClock.uptimeMillis();
            if (oldAt == 0 || now - oldAt > 5000) { oldAt = now; oldOk = listedGame(j) != null && (Pack.playableLibrary(j.pack(), j.titleId()) != null || playsOnLayer(j)); }
            return oldOk;
        }

        /**
         * The job's pack plays as it is with no library, the shader layer building what the game asks for (Pack.shadersOnDemand): a Build all (Prepare shaders for the
         * whole set) of a game prepared without shaders, while it runs, waits or after it failed. Its code is complete, of this title
         */
        boolean playsOnLayer(Job j) {
            try {
                Pack p = Pack.read(j.pack());
                return p.unfinishedModule() == null && p.titleId.equals(j.titleId()) && Pack.shadersOnDemand(j.pack(), j.titleId(), Prefs.layerEnv(a, j.titleId()));
            } catch (IOException e) {
                return false;
            }
        }

        /**
         * A job that stopped in its shader translation (Job.canSkipShaders) may finish without it (ShaderState.canSkipShaders) when the game plays without the set: the layer
         * covers it, or the pack has an older library the host plays (kept by the code-only pack step). A shaders-only update of a pack that plays already is just paused
         */
        boolean canSkip(Job j) {
            if (j == null || j.buildKey() != null || !j.canSkipShaders() || alive()) return false;
            boolean older = Pack.playableLibrary(j.pack(), j.titleId()) != null;
            return ShaderState.canSkipShaders(ShaderLibs.layerCovers(j.titleId(), Prefs.layerEnv(a, j.titleId())), older, j.redoesCode(), playsOld(j));
        }

        /** Finish without the shader set: the job goes on with its pack step, packing with no library (Job.codeOnly); the game then builds its shaders as it plays */
        void skipShaders(Job j) {
            if (!current(j) || !canSkip(j) || !idle(j)) return;
            if (a.needAccess(j.dump())) return;
            try {
                j.codeOnly(true);
                j.save();
                Prefs.dismissShaderUpdate(a, j.titleId(), BuildConfig.NX_DMSH_VK_CHAIN);   // the player's choice: not started again by itself (shadersRenew)
            } catch (IOException | RuntimeException e) {
                a.error(Tx.s(R.string.err_could_not_save_job, e.getMessage()));
                return;
            }
            show();
            startService(j);
        }
        /** The list's card of this job's game with its pack; for a job of program n &gt; 0 (prepareProgram) the dump's card, whose edition switch plays that pack (Edition.forPlay) */
        Game listedGame(Job j) {
            for (Game g : Game.load(a)) if (GameList.samePath(g.gameDir, j.dump().getPath()) && (j.program() > 0 || GameList.samePath(g.packDir, j.pack().getPath()))) return g;
            return null;
        }

        /** Whether the list has this job's game with its pack (listedGame) */
        boolean listed(Job j) { return listedGame(j) != null; }

        private boolean onGameCard(Job j, boolean ready, boolean alive) {
            if (ready && !j.gpuPhase()) return listed(j) || relinked(j);
            return !alive && j.lostPack() && listed(j);
        }

        /** A relink can keep the playable pack while the finished job still names the old file.
         * Editions, repairs and work in progress still need the original source match. */
        private boolean relinked(Job j) {
            if (j.program() != 0 || !"done".equals(j.state()) || j.version() < 0) return false;
            for (Game g : Game.load(a)) {
                if (!g.titleId.equalsIgnoreCase(j.titleId()) || !GameList.samePath(g.packDir, j.pack().getPath())) continue;
                if (GameList.version(Game.key(g)) == j.version() && Game.ready(g)) return true;
            }
            return false;
        }

        /** The finished job's game into the list (its dump and pack); a picked pack folder (Folders) follows to the new pack */
        void addGame(Job j) {
            Prefs.open(a, "ondevice").edit().putString("added", addedKey(j)).apply();
            if (j.program() > 0) {   // program n's pack: no card of its own (it would replace the game's card, the same dump: GameList); the game's card plays it (Edition.forPlay)
                Game c = listedGame(j);
                if (c == null && Edition.isPack(j.dump(), j.pack())) c = editionCard(j);
                if (c != null && Edition.offered(c)) android.widget.Toast.makeText(a, Tx.s(R.string.groups_ready_to_play) + " · " + Edition.name(c), android.widget.Toast.LENGTH_LONG).show();
                return;
            }
            if (listed(j) || !j.dump().exists() && relinked(j)) return;   // a late receipt must not restore a missing file
            Pack p;
            try { p = Pack.read(j.pack()); } catch (IOException e) { return; }
            if (p.simulated) return;
            Game g = new Game(j.titleId(), p.name.isEmpty() || j.buildKey() != null && p.name.equals(j.titleId()) ? j.name() : p.name, j.dump().getPath(), j.pack().getPath());
            Game.put(a, g);   // one card per game: replaces the entries of the same file or the same title and build (GameList)
            String picked = Folders.pickedPack(a, g.titleId);
            if (picked != null && !picked.equals(g.packDir)) Folders.pickedPack(a, g.titleId, g.packDir);
            a.refresh();
            String ready = Tx.s(R.string.groups_ready_to_play);
            if (j.shadersMissing()[0] > 0) ready = Tx.s(R.string.job_incomplete);
            else if (j.codeOnly() && !ShaderLibs.layerCovers(j.titleId(), Prefs.layerEnv(a, j.titleId()))) ready = PrepareText.READY_OLDER();
            android.widget.Toast.makeText(a, ready + " · " + g.name, android.widget.Toast.LENGTH_LONG).show();
        }

        /** A new file whose Switch 2 Edition is prepared first: the card is the game's, with the Switch version's own pack or the place for it */
        private Game editionCard(Job j) {
            try {
                String app = Pack.titleIdOf(j.dump()), name = DumpLayout.title(j.dump());
                File own = Folders.packFor(a, j.dump(), app);
                Game c = Game.put(a, new Game(app, name == null ? j.name() : name, j.dump().getPath(), (own != null ? own : AppStorage.pack(a, j.dump(), app)).getPath()));
                a.refresh();
                return c;
            } catch (IOException e) { android.util.Log.w("nxpack", "no card for " + j.dump(), e); return null; }
        }

        /** An unfinished preparation whose place another game took: its game stays on Home, to go on from there (MainActivity.stoppedJob), and keeps the host it began with (AppStorage.ownPack) */
        private void keepCard(Job j) {
            for (Game g : Game.load(a)) if (g.titleId.equals(j.titleId()) || GameList.samePath(g.gameDir, j.dump().getPath())) return;
            if (j.program() > 0) { editionCard(j); return; }
            Game.put(a, game(j));
            a.refresh();
        }

        /** A finished job from before an app update, whose game plays on its older shaders until they are made anew (Game.ready) */
        private static boolean playable(Job j) { return ("done".equals(j.state()) || j.gpuPhase()) && Game.ready(new Game(j.titleId(), j.name(), j.dump().getPath(), j.pack().getPath())); }

        /** Play needs the pack (Pack.read: pack.tsv and its modules) and its shader library of this APK's version; a code-only job (Job.codeOnly) needs no library: the game builds its shaders while it plays */
        boolean ready(Job j) {
            return ("done".equals(j.state()) ? !j.outdated() : j.gpuPhase() && !j.apkChanged()) && j.publishedPack();
        }

        /** What a background check found beside a picked dump */
        static final class Found {
            DumpCheck.Result r;
            File existing;   // a job.json beside the dump
            File packDir;    // the pack Folders.packFor finds for it (null: none)
            Pack pack;       // that pack, when it reads as this game's pack
            String build;    // PackCheck.blocking: why its code cannot run with this dump (unfinished, another game build), null when it fits
            Boolean code;    // PackCheck.code: its code is this APK's rewriter's (null: cannot tell)
            boolean search;   // Refresh: its files are to be searched again; the driver's pass comes after that
            boolean wantShaders;   // the player asked for the shaders (Ondevice.prepareShaders)
        }

        /**
         * A picked dump: checked off the main thread (the dump, the pack beside it), then the job: a job in progress for it is resumed; a pack that fits is used
         * as it is; a pack that fits in part has only the rest redone; else the whole job. again: the user asked to prepare again (a game card's Manage): a pack
         * whose code another rewriter made has its code redone too
         */
        void picked(File dump, boolean start, File packOverride) { picked(dump, start, packOverride, false); }

        void picked(File dump, boolean start, File packOverride, boolean again) { picked(dump, start, packOverride, again, false); }

        /** card: an automatic update of a game card's pack: packOverride is that pack, checked as the pack to keep; nothing else is started or asked */
        void picked(File dump, boolean start, File packOverride, boolean again, boolean card) { picked(dump, start, packOverride, again, card, false); }

        /** anyBuild: Try anyway for a dump of a build this app does not list (asked first: untested); a job beside the dump that was tried anyway keeps it */
        void picked(File dump, boolean start, File packOverride, boolean again, boolean card, boolean anyBuild) { picked(dump, start, packOverride, again, card, anyBuild, 0); }

        /** asked: 0 the game (of a file with both versions the one Edition.preparesFirst says), n a Switch 2 Edition's program 1 or a collection's game on the generic host (prepareProgram): its ID names the job, the work and the pack folders */
        void picked(File dump, boolean start, File packOverride, boolean again, boolean card, boolean anyBuild, int asked) {
            picked(dump, start, packOverride, again, card, anyBuild, asked, null);
        }

        private void picked(File dump, boolean start, File packOverride, boolean again, boolean card, boolean anyBuild, int asked, Job resume) {
            boolean want = wantShaders && !card;
            wantShaders = false;
            if (a.backToOriginal(dump, !card)) return;
            if (a.needAccess(dump)) return;
            if (resume != null && !acceptTap(resume)) return;
            userAsked = !card && resume == null;
            if (card) lining.add(dump.getPath());
            else android.widget.Toast.makeText(a, Tx.s(R.string.home_checking_name, dump.getName()), android.widget.Toast.LENGTH_SHORT).show();
            Runnable look = () -> {
                Found f = new Found();
                f.wantShaders = want;
                boolean any = anyBuild;
                // a file with both versions: the Switch 2 Edition, and an update by itself is of the version its pack is
                int program = asked > 0 ? asked : (packOverride == null ? Edition.preparesFirst(a, dump) : card && Edition.isPack(dump, packOverride)) ? 1 : 0;
                try {
                    String id = program > 0 ? DumpLayout.programId(dump, program) : Pack.titleIdOf(dump);   // a .nup, a folder's base, or an update-only dump's newest update
                    File jf = id == null ? null : Job.fileOf(DumpCheck.workOf(dump, id));
                    if (jf != null && jf.isFile()) {
                        f.existing = jf;
                        try { any |= Job.read(jf).tryAnyway() && Profile.anywayHolds(id); } catch (IOException e) { /* another format: a new job replaces it */ }
                    }
                } catch (IOException e) {
                    // DumpCheck says what is wrong
                }
                f.r = DumpCheck.check(dump, f.existing == null, any, program);
                if (f.r.ok() && f.r.buildKey != null) {
                    File jobFile = Job.fileOf(f.r.work);
                    f.existing = jobFile.isFile() ? jobFile : null;
                }
                if (f.r.ok() && (packOverride == null || card)) {
                    f.packDir = card ? packOverride : Folders.packFor(a, f.r.dump, f.r.titleId);
                    try {
                        Pack p = f.packDir == null ? null : Pack.read(f.packDir);
                        if (p != null && !p.simulated && p.titleId.equals(f.r.titleId)
                                && (f.r.buildKey == null || f.r.buildKey.equals(p.generatedKey()))) {
                            f.pack = p;
                            f.build = PackCheck.blocking(a, p, f.r.dump);
                            if (f.build == null && f.r.buildKey == null && (!p.builds.isEmpty() || BuildCheck.parse(p.version) != f.r.version))
                                f.build = BuildCheck.target(p, f.r.dump, f.r.titleId, f.r.version);
                            if (f.build == null) f.code = PackCheck.code(a, p, f.r.dump);
                            f.search = f.build == null && new Refresh(a, f.r.dump, f.packDir, f.r.titleId, false, false).needed();
                        }
                    } catch (IOException e) {
                        // no usable pack: the whole job
                    }
                }
                if (f.r.ok() && f.pack == null && f.existing == null) {
                    File to = packOverride != null ? packOverride : AppStorage.pack(a, dump, f.r.titleId);
                    f.r.error = DumpCheck.room(f.r, true, to, AppStorage.root(a), a.getCacheDir(), a.getNoBackupFilesDir());
                    if (f.r.error != null && f.r.turned) Profile.back(f.r.titleId);
                }
                h.post(() -> {
                    if (resume != null && panel != this) return;
                    if (resume != null && f.r.ok()) resumeChecked(f, resume);
                    else checked(f, start, packOverride, again, card);   // an update behind another job: the service puts it in its line
                    if (card) sent.postDelayed(() -> lining.remove(dump.getPath()), SENT_MS);
                });
            };
            if (card) UPDATE_CHECKS.execute(look); else new Thread(look, "nxpack-check").start();
        }

        private void resumeChecked(Found f, Job paused) {
            if (paused.file.equals(f.existing) && paused.version() == f.r.version && paused.titleId().equals(f.r.titleId)) try {
                Job j = Job.read(f.existing);
                if (j.sameRequest(paused) && "paused".equals(j.state()) && ("user".equals(j.reason()) || j.gpuUserPaused())) {
                    String path = j.file.getPath();
                    if (PrepareLine.queued(a).contains(path) || path.equals(PrepareLine.active(a)) && alive()) return;
                    select(j);
                    show();
                    startService(j);
                    return;
                }
            } catch (IOException e) { /* the check outlived the job */ }
            a.refresh();
        }

        /** Whether the pack only stands in for the game's own, whose card is out (Folders.repack): an update by itself would make it the game's for good */
        private boolean standsIn(File dump, File pack) {
            for (Game g : Game.load(a)) if (GameList.samePath(g.gameDir, dump.getPath())) {
                String picked = Folders.pickedPack(a, g.titleId);
                for (String own : new String[] {g.packDir, picked}) if (own != null && !GameList.samePath(own, pack.getPath()) && AppStorage.away(a, new File(own))) return true;
            }
            return false;
        }

        void checked(Found f, boolean start, File packOverride, boolean again, boolean card) {
            DumpCheck.Result r = f.r;
            if (card && packOverride != null && standsIn(r.dump, packOverride)) return;
            boolean repair = card && r.dump != null && repairs.remove(r.dump.getPath());   // autoRepair
            if (!r.ok()) {
                if (card) return;
                if (r.otherBuild) untested(r, start, packOverride, again);   // a build this app does not list: say so, and offer Try anyway
                else ReportUi.of(a).beforeJob(r, Tx.s(R.string.prepare_cannot_prepare_this_dump), "identify", r.error, r.detail)
                        .setPositiveButton(android.R.string.ok, null).show();
                show();
                return;
            }
            if (f.existing != null && PrepareLine.queued(a).contains(f.existing.getPath())) {
                if (!card) showQueue();
                return;
            }
            // A job in progress for this dump is resumed
            if (f.existing != null) {
                try {
                    Job j = Job.read(f.existing);
                    boolean same = j.dump().getPath().equals(r.dump.getPath()) && j.version() == r.version && (packOverride == null || packOverride.equals(j.pack()));
                    String s = j.state();
                    if (same && !f.search && s.equals("done") && j.needsPublishedGpuPass(a) && f.build == null
                            && !Boolean.FALSE.equals(f.code) && f.packDir != null && f.packDir.equals(j.pack())) {
                        select(j);
                        show();
                        startService(j, card);
                        return;
                    }
                    if (same && (s.equals("running") || s.equals("paused") || s.equals("failed") || s.equals("pending"))) {
                        if (card && s.equals("paused") && "user".equals(j.reason())) return;   // the player paused it: an automatic update never starts it again (the sheet's Resume does)
                        if (card && s.equals("paused") && "storage".equals(j.reason())) return;   // wait for room and Resume
                        if (j.file.getPath().equals(PrepareLine.active(a)) && alive()) { if (!card) reveal(a); return; }
                        select(j);
                        show();
                        if (start) startService(j, card);
                        else {
                        // a failed job's text says "Tap Retry": the button has the same word
                        String title = s.equals("failed") ? j.name() : Tx.s(R.string.prepare_resume_preparing), go = Tx.s(s.equals("failed") ? R.string.prepare_retry : R.string.prepare_resume);
                        if (canSkip(j))   // stopped in the shader translation: it can also finish with the code only and play now
                            new PadFocus.Builder(a).setTitle(title).setMessage(j.summary(false) + "\n\n" + Tx.s(R.string.prepare_it_goes_on) + " " + PrepareText.SKIP_SHADERS_TEXT())
                                    .setPositiveButton(go, (d, w) -> startService(j)).setNeutralButton(PrepareText.SKIP_SHADERS(), (d, w) -> skipShaders(j))
                                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
                        else confirm(title, j.summary(false) + Tx.s(R.string.prepare_n_nit_goes_on_from), go, () -> startService(j));
                        }
                        return;
                    }
                    if (!s.equals("done") && !s.isEmpty()) {   // unfinished, for another pack folder: never written over (its job.json is this dump's)
                        if (card) return;   // an automatic update leaves it to the user
                        Ui.explain(a, Tx.s(R.string.prepare_preparing_is_not_finished), Tx.s(R.string.prepare_already_being_prepared), j.statusText(false) + "\n\n" + j.errorDetail())
                                .setPositiveButton(android.R.string.ok, null).show();
                        select(j);
                        show();
                        return;
                    }
                } catch (IOException e) {
                    // a damaged job.json or one of another format: a new job replaces it
                }
            }
            if (card && !repair && (f.pack == null || f.build != null)) return;   // an automatic update only updates the shaders of the card's own pack, when its code fits
            // A pack already there (the picked pack folder, else beside the dump): what fits is kept
            if (f.pack != null) {
                File pd = f.packDir;
                String lp = PackCheck.shaders(pd, r.titleId);
                String env = Prefs.layerEnv(a, r.titleId);
                // The packer requires current rewrite keys when it keeps a provisional build's code.
                boolean code = f.build != null || (again || r.buildKey != null) && !Boolean.TRUE.equals(f.code), shaders = lp != null;
                // Shaders are the player's choice whenever the game plays without them (ShaderState.need): the layer builds them all as it runs (Pack.shadersOnDemand), or
                // the host plays an older library of the pack meanwhile (the layer filling what it lacks when it covers the game). A code update keeps that library: the
                // shaders depend on the profile's shader inputs, not on the code. Only a pack nothing can play needs the shaders
                // an imported build (r.buildKey) is never on the shader layer: its generated profile has no layer coverage (this fork)
                boolean onLayer = !repair && r.buildKey == null && Pack.shadersOnDemand(pd, r.titleId, env);
                boolean older = Pack.libraryOf(pd) == null && (Pack.playableLibrary(pd, r.titleId) != null);
                boolean builds = onLayer || r.buildKey == null && Pack.shaderLayerFills(pd, r.titleId, env);   // what is missing is built while the game runs (else it plays on the older shaders as they are)
                ShaderState.Need need = ShaderState.need(onLayer, older, code, shaders);
                if (need == ShaderState.Need.NOTHING) { adopt(r, pd, false, false, card, start && f.wantShaders); return; }
                if (card && !repair && need == ShaderState.Need.CODE_AND_SHADERS) return;   // an automatic update never starts a whole Prepare: the card says what is needed
                String why = (f.build != null ? f.build + "\n\n" : code ? Tx.s(R.string.prepare_the_pack_s_game_code_2) : "") + (lp != null ? lp + "\n\n" : "");
                Profile scanned = Pack.profileFor(pd, r.titleId);
                int total = (scanned != null ? scanned : Profile.of(r.titleId)).shaderTotal;
                String minutes = ShaderLibs.minutesText(total);
                if (need == ShaderState.Need.CODE_SHADERS_OPTIONAL) {
                    // a code update of a pack that plays without new shaders: the code only, keeping the pack's older library; the shaders are recommended, not forced
                    if (card && start) { adopt(r, pd, true, false, true); return; }
                    if (start) { adopt(r, pd, true, f.wantShaders); return; }
                    askCode(r, pd, why, PrepareText.recommendText(minutes, builds), f.wantShaders);
                    return;
                }
                Runnable redo = () -> adopt(r, pd, code, shaders, card);
                if (start) { redo.run(); return; }
                boolean optional = need == ShaderState.Need.SHADERS_OPTIONAL;   // Prepare shaders for a pack that plays without them (code only, an older library): offered, recommended
                String what = optional ? PrepareText.recommendText(minutes, builds)
                        : code && shaders ? Tx.s(R.string.prepare_rewriting_the_game_s_code_2) + ShaderLibs.jobMinutesText(total) + Tx.s(R.string.prepare_in_the_background)
                        : code ? Tx.s(R.string.prepare_rewriting_the_game_s_code)
                        : shadersText(pd, r.titleId);
                Ui.explain(a, code ? Tx.s(R.string.prepare_update_the_pack) : optional ? Tx.s(R.string.prepare_build_all_shaders_now) : Tx.s(R.string.prepare_prepare_shaders), what, why + "Pack: " + pd)
                        .setPositiveButton(code ? Tx.s(R.string.common_prepare_again) : optional ? Tx.s(R.string.prepare_build_shaders) : Tx.s(R.string.common_prepare), (d, w) -> redo.run())
                        .setNeutralButton(Tx.s(R.string.prepare_pick_another_pack_folder), (d, w) -> Folders.pickPack(a))
                        .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
                return;
            }
            Profile prof = Profile.of(r.titleId);   // DumpCheck refused a dump without one
            // A game the shader layer covers (ShaderLibs.layerCovers) is prepared without shaders: it plays when its code is done and builds shaders while it runs; the whole set
            // is a later, optional step (or "Also build all shaders now"). Any other game keeps the whole Prepare
            boolean covered = r.buildKey == null && ShaderLibs.layerCovers(r.titleId, Prefs.layerEnv(a, r.titleId));
            // what it makes, how long, and the space it needs, plainly; where the files go is in Details
            String head = (r.version == 0 ? Tx.s(R.string.prepare_base_game) : DumpLayout.updateName(r.dump, prof, r.version)) + (r.untested ? Tx.s(R.string.prepare_untested_version_try_anyway) : "") + ", " + r.dlc + " DLC.\n\n";
            String space = Tx.s(R.string.prepare_n_nneeds_about_1_5) + String.format(Locale.getDefault(), "%.1f", r.free / 1073741824.0) + Tx.s(R.string.prepare_gb_free_now);
            String text = covered ? head + PrepareText.codeOnlyText(ShaderLibs.minutesText(prof.shaderTotal)) + space
                    : head + Tx.s(R.string.prepare_sheet, String.format(Locale.getDefault(), "%.1f", r.free / 1073741824.0));
            String where = "Dump: " + r.dump + "\nWorking files: " + r.work + "\nPack: " + AppStorage.pack(a, r.dump, r.titleId)
                    + (r.build >= 0 && r.build != r.version ? Tx.s(R.string.prepare_nits_code_is) + prof.buildName(r.build) : "") + (r.buildIds.isEmpty() ? "" : "\nBuild IDs: " + r.buildIds);
            java.util.function.Consumer<Boolean> go = all -> {   // all: the whole shader set in the same job (the checkbox)
                try {
                    Job j = Job.create(r, AppStorage.pack(a, r.dump, r.titleId), covered && !all);
                    if (packOverride != null) j.pack(packOverride);
                    if (!writable(j)) return;
                    j.automatic(card);
                    j.save();
                    select(j);
                    show();
                    startService(j, card);
                } catch (Exception e) {
                    if (r.turned && !Job.fileOf(r.work).isFile()) Profile.back(r.titleId);
                    ReportUi.of(a).beforeJob(r, Tx.s(R.string.game_error), "start", Tx.s(R.string.err_cannot_start_reason, e.getMessage()),
                            e.getClass().getName()).setPositiveButton(android.R.string.ok, null).show();
                }
            };
            if (start || !r.untested && prof.prepareOnImport(r.build)) go.accept(true);   // everything before the first play
            else askPrepare(r, prof, text, where, covered, go);
        }

        /**
         * Prepare's question for a dump with no pack that fits: Prepare or Cancel, and the two ways to a pack made elsewhere: "Use an existing pack…" (the folder
         * picker; the picked folder becomes the game's, MainActivity.pickPackFor) and "Import pack…" (a .zip from Export pack… or a pack folder into the app's
         * storage, PackUi; the game gets its card first, so the import has a game to go to)
         */
        void askPrepare(DumpCheck.Result r, Profile prof, String text, String where, boolean covered, java.util.function.Consumer<Boolean> go) {
            LinearLayout box = new LinearLayout(a);
            box.setOrientation(LinearLayout.VERTICAL);
            Ui.add(box, Ui.body(a, text), 0);
            Ui.Setting all = alsoShaders(covered, true);   // everything before the first play, unless the player unticks it
            if (all != null) Ui.add(box, all.view, 8);
            Ui.add(box, Ui.details(a, where), 8);
            Ui.add(box, Ui.small(a, Tx.s(R.string.prepare_have_a_pack_made_elsewhere)), 16);
            AlertDialog[] d = new AlertDialog[1];
            Ui.add(box, Ui.button(a, Tx.s(R.string.prepare_use_an_existing_pack), Ui.Kind.SOFT, v -> { d[0].dismiss(); a.pickPackFor(r.dump, r.titleId); }), 8);
            Ui.add(box, Ui.button(a, Tx.s(R.string.common_import_pack), Ui.Kind.SOFT, v -> { d[0].dismiss(); PackUi.importPick(a, a.cardFor(r.dump, r.titleId)); }), 8);
            d[0] = Ui.sheet(a, Tx.s(R.string.prepare_prepare_name, prof.name), box).setPositiveButton(Tx.s(R.string.common_prepare), (x, w) -> go.accept(all != null && all.toggle.isChecked())).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        }

        /** Prepare's "Also build all shaders now" box (PrepareText.ALSO_SHADERS()), ticked when on is; null when the shaders are not optional (that Prepare has them in it) */
        Ui.Setting alsoShaders(boolean optional, boolean on) {
            if (!optional) return null;
            return new Ui.Setting(a, "\uD83D\uDD28", PrepareText.ALSO_SHADERS(), null).toggle(a, on, null);   // the launcher's switch row (ring, pad focus), not a stock check box
        }

        /**
         * A code update of a pack that plays without new shaders (ShaderState.Need.CODE_SHADERS_OPTIONAL: the layer covers the game, or an older library plays): the code only,
         * keeping the pack's library, or with the shader build when the box is ticked. recommend: PrepareText.recommendText; tick: the player asked for the shaders (Update
         * shaders), so the box starts ticked
         */
        void askCode(DumpCheck.Result r, File pd, String why, String recommend, boolean tick) {
            LinearLayout box = new LinearLayout(a);
            box.setOrientation(LinearLayout.VERTICAL);
            Ui.add(box, Ui.body(a, Tx.s(R.string.prepare_rewriting_code_few_minutes) + " " + recommend), 0);
            Ui.Setting all = alsoShaders(true, tick);
            Ui.add(box, all.view, 8);
            Ui.add(box, Ui.details(a, why + "Pack: " + pd), 8);
            Ui.sheet(a, Tx.s(R.string.prepare_update_the_pack), box)
                    .setPositiveButton(Tx.s(R.string.common_prepare_again), (x, w) -> adopt(r, pd, true, all.toggle.isChecked()))
                    .setNeutralButton(Tx.s(R.string.prepare_pick_another_pack_folder), (x, w) -> Folders.pickPack(a))
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        }

        /** A pack that is already there (PackCheck): ready (a done job pointing at it, the game added to the list), or a job that redoes its code, its shaders or both */
        void adopt(DumpCheck.Result r, File packDir, boolean code, boolean shaders) {
            adopt(r, packDir, code, shaders, false);
        }

        void adopt(DumpCheck.Result r, File packDir, boolean code, boolean shaders, boolean card) { adopt(r, packDir, code, shaders, card, false); }

        /** gpu: also start the GPU's pass of a pack that fits (buildFirst) */
        void adopt(DumpCheck.Result r, File packDir, boolean code, boolean wanted, boolean card, boolean gpu) {
            try {
                Refresh refresh = new Refresh(a, r.dump, packDir, r.titleId, code, wanted);
                Job j = refresh.adopt(r, packDir);
                if (card && (PrepareLine.queued(a).contains(j.file.getPath()) || j.file.getPath().equals(PrepareLine.active(a)))) return;
                if (!writable(j)) return;
                j.automatic(card);
                j.save();
                select(j);
                if (refresh.needed() || gpu && j.needsPublishedGpuPass(a)) { show(); startService(j, card); return; }
                Prefs.open(a, "ondevice").edit().putString("added", addedKey(j)).apply();
                Pack p = Pack.read(packDir);
                Game g = new Game(r.titleId, p.name.isEmpty() || j.buildKey() != null && p.name.equals(j.titleId()) ? j.name() : p.name, r.dump.getPath(), packDir.getPath());
                if (r.program == 0) Game.put(a, g);   // one card per game (GameList); program n's pack is played by the game's card (addGame)
                a.refresh();
                show();
                new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_ready_to_play)).setMessage(Tx.s(R.string.prepare_pack_fits, packDir.toString())).setPositiveButton(android.R.string.ok, null).show();
            } catch (Exception e) {
                ReportUi.of(a).beforeJob(r, Tx.s(R.string.game_error), "adopt",
                        Tx.s(R.string.err_cannot_use_pack, packDir.toString(), e.getMessage()), e.toString())
                        .setPositiveButton(android.R.string.ok, null).show();
            }
        }

        /**
         * A dump of a build the game's profile does not list while a pack made with that profile is here (DumpCheck otherBuild): what each is, with the build IDs in Details; then
         * Prepare (its newest version as a game without a profile, in a pack folder of its own), a pack made elsewhere, or Cancel
         */
        void untested(DumpCheck.Result r, boolean start, File packOverride, boolean again) {
            Profile p = Profile.of(r.titleId);
            ReportUi.of(a).beforeJob(r, p != null ? p.name : r.titleId, "identify", r.error, r.detail)
                    .setPositiveButton(Tx.s(R.string.common_prepare), (d, w) -> picked(r.dump, start, null, again, false, true))
                    .setNeutralButton(Tx.s(R.string.prepare_use_a_pack), (d, w) -> a.pickPackFor(r.dump, r.titleId))
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        }

        void confirm(String t, String msg, String yes, Runnable r) {
            new PadFocus.Builder(a).setTitle(t).setMessage(msg).setPositiveButton(yes, (d, w) -> r.run()).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        }

        private static final int CHECKS_S = 20;
        private static final long SENT_MS = 3000;   // the service has it in its line or runs it by then
        private final Handler sent = new Handler(Looper.getMainLooper());   // (h is cleared when Home goes)
        private String lineSeen = "";
        boolean wantShaders;         // the next picked() comes from a button that asks for the shaders (prepareShaders)
        private boolean userAsked;   // the player started this Prepare (Add game, Prepare again): its sheet opens when the job starts, an automatic update never opens it

        boolean occupied() {
            return alive() || PrepareLine.active(a) != null || !PrepareLine.queued(a).isEmpty();
        }

        boolean writable(Job j) {
            String path = j.file.getPath();
            if (PrepareLine.queued(a).contains(path)) { showQueue(); return false; }
            if (path.equals(PrepareLine.active(a)) || alive() && job != null && job.file.equals(j.file)) {
                reveal(a);
                return false;
            }
            return true;
        }

        void select(Job next) {
            if (occupied()) return;
            Job.remember(a, next.file);
            job = next;
        }

        void startService(Job j) { startService(j, false); }

        void startService(Job j, boolean automatic) {
            if (!automatic && BigPages.asks(a, j.titleId())) {   // Cancel: the job waits with its Start button
                BigPages.ask(a, j.titleId(), R.string.big_pages_prepare, () -> startService(j, false), this::show);
                return;
            }
            silentGpu = null;
            if (userAsked) { userAsked = false;
                if (!sheetShowing() && job != null && job.file.equals(j.file)) h.post(() -> reveal(a));
            }
            boolean joining = PackService.joinsChargingQueue(a, j, automatic);
            if (!joining && PackPolicy.resumeInPack(android.os.Build.VERSION.SDK_INT, automatic, j.state(), j.reason())) {
                a.startActivity(new Intent(a, PrepareResumeActivity.class).setIdentifier(PackService.identifier(j)).putExtra(PackService.EXTRA_JOB, j.file.getPath()));
                return;   // resume() rebinds and reads the job when the progress dialog closes
            }
            Intent start = new Intent(a, PackService.class).setAction(PackService.ACTION_START)
                    .setIdentifier(PackService.identifier(j)).putExtra(PackService.EXTRA_JOB, j.file.getPath()).putExtra(PackService.EXTRA_AUTOMATIC, automatic);
            // Adding to a charging job must not require the service to take back the foreground.
            // The service still decides what to run if the head changes before delivery.
            if (joining) a.startService(start.putExtra(PackService.EXTRA_PLAIN_START, true));
            else a.startForegroundService(start);
            scheduleTick();
            if (!bound) bound = a.bindService(new Intent(a, PackService.class), this, Context.BIND_AUTO_CREATE);
            offerNotifications();
            resumedAt = SystemClock.elapsedRealtime();
        }

        /** Start the work first. Ask once, on screen, also when adding a game started the job. */
        private void offerNotifications() {
            offerNotify = !resumed;
            if (!resumed || android.os.Build.VERSION.SDK_INT < 33) return;
            String permission = Manifest.permission.POST_NOTIFICATIONS;
            if (a.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED) return;
            SharedPreferences prefs = Prefs.open(a, "ondevice");
            if (prefs.getBoolean("notifications_asked", false)) return;
            prefs.edit().putBoolean("notifications_asked", true).apply();
            a.requestPermissions(new String[] {permission}, ASK_NOTIFY);
        }

        /** from: who asked (PackService.EXTRA_FROM: launcher or adb), for the logs */
        void pauseJob(String from) {
            if (job != null) a.startService(new Intent(a, PackService.class).setAction(PackService.ACTION_PAUSE).putExtra(PackService.EXTRA_FROM, from)
                    .setIdentifier(PackService.identifier(job)).putExtra(PackService.EXTRA_JOB, job.file.getPath()));
        }

        private Job tapped;
        private long tappedAt;

        /** A second tap can arrive before the service replies or just as Resume changes to Pause. */
        private boolean acceptTap(Job j) {
            long now = SystemClock.elapsedRealtime();
            if (tapped != null && j.sameRequest(tapped) && now - tappedAt < 500) return false;
            tapped = j;
            tappedAt = now;
            return true;
        }

        private static boolean pausable(Job j, boolean alive) {
            return alive && ("running".equals(j.state()) || "paused".equals(j.state()) && !"user".equals(j.reason()) && !"timeout".equals(j.reason()) && !"storage".equals(j.reason()));
        }

        void goOrPause() {
            if (job == null || !acceptTap(job)) return;
            if (pausable(job, alive())) { pauseJob("launcher"); return; }
            String missing = Profile.missing(job.titleId(), job.name());
            if (missing != null) { a.error(missing); return; }   // the button is hidden then; a click queued before it was is answered the same way
            if (a.needAccess(job.dump())) return;
            startService(job);
        }

        void play() {
            if (job == null) return;
            if (!ready(job)) { Game g = playsOld(job) ? listedGame(job) : null; if (g != null) a.launch(g); return; }   // the older library while the update runs
            if (job.program() > 0) { Game c = listedGame(job); if (c != null) a.launch(c); return; }   // program n's pack plays from the game's card (Edition.forPlay), never a card of its own (addGame)
            Pack p;
            try { p = Pack.read(job.pack()); } catch (IOException e) { a.error(e.getMessage()); return; }
            if (p.simulated) {
                a.error(Tx.s(R.string.prepare_this_pack_was_made_by));
                return;
            }
            Game g = new Game(job.titleId(), p.name.isEmpty() ? job.name() : p.name, job.dump().getPath(), job.pack().getPath());
            g = Game.put(a, g);   // one card per game: replaces the entries of the same file or the same title and build (GameList)
            a.refresh();
            a.launch(g);
        }

        /**
         * The job's Manage sheet (⋯): Forget (nothing deleted), Delete working files (the job's own ondevice/ folder), and Delete the prepared pack as well (only
         * a pack this job made, never one it adopted). Each asks first and names every folder that goes; saves are never deleted. While the job runs, all wait.
         */
        void manage() {
            if (job == null) return;
            Job j = job;
            boolean running = alive() || j.file.getPath().equals(PrepareLine.active(a)) || PrepareLine.queued(a).contains(j.file.getPath());
            LinearLayout box = new LinearLayout(a);
            box.setOrientation(LinearLayout.VERTICAL);
            TextView info = Ui.small(a, j.statusText(alive()) + "\n\nDump: " + j.dump() + "\nWorking files: " + j.dir() + "\nPack: " + j.pack() + "\nLogs: " + new File(j.dir(), "logs"));
            info.setTextIsSelectable(true);
            box.addView(info);
            android.app.AlertDialog[] d = new android.app.AlertDialog[1];
            View line = new View(a);
            line.setBackgroundColor(Ui.col(a, R.color.bn_card_stroke));
            Ui.add(box, line, 20, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(1)));
            if (running) Ui.add(box, Ui.small(a, Tx.s(R.string.prepare_pause_first_to_forget_or)), 14);
            if (!alive() && j.file.getPath().equals(PrepareLine.active(a)) && PrepareLine.awaitingCharge(a)) Ui.add(box, Ui.button(a, Tx.s(R.string.prepare_pause), Ui.Kind.TONAL, v -> {
                d[0].dismiss();
                if (current(j)) pauseJob("launcher");
            }), 8, Ui.wrap());
            if (!running && canSkip(j)) {   // stopped in the shader translation of a game the layer covers: finish with the code only, play now
                Ui.add(box, Ui.small(a, PrepareText.SKIP_SHADERS_TEXT()), 14);
                Ui.add(box, Ui.button(a, PrepareText.SKIP_SHADERS(), Ui.Kind.TONAL, v -> { d[0].dismiss(); skipShaders(j); }), 8, Ui.wrap());
            }
            Button f = Ui.button(a, Tx.s(R.string.prepare_forget_this_job), Ui.Kind.QUIET, v -> { d[0].dismiss(); forget(j); });
            f.setEnabled(!running);
            Ui.add(box, f, 10, Ui.wrap());
            Button w = Ui.button(a, Tx.s(R.string.prepare_delete_working_files), Ui.Kind.DANGER, v -> { d[0].dismiss(); deleteWork(j, false); });
            w.setEnabled(!running);
            Ui.add(box, w, 8, Ui.wrap());
            if (ownPack(j) != null) {
                Button pk = Ui.button(a, Tx.s(R.string.prepare_delete_the_prepared_pack_too), Ui.Kind.DANGER, v -> { d[0].dismiss(); deleteWork(j, true); });
                pk.setEnabled(!running);
                Ui.add(box, pk, 8, Ui.wrap());
            }
            d[0] = Ui.sheet(a, Tx.s(R.string.prepare_preparing_name, j.name()), box).setPositiveButton(Tx.s(R.string.common_done), null).show();
        }

        private boolean idle(Job j) {
            String path = j.file.getPath();
            if (path.equals(PrepareLine.active(a)) || PrepareLine.queued(a).contains(path)) return false;
            try {
                Job saved = Job.read(j.file);
                return j.sameRequest(saved) && j.updated() == saved.updated() && j.state().equals(saved.state()) && j.reason().equals(saved.reason());
            } catch (IOException | SecurityException e) { return false; }
        }

        private void clearCard(Job j) {
            if (job != null && job.file.equals(j.file) && !job.sameRequest(j)) return;
            if (j.file.equals(Job.remembered(a))) Job.remember(a, null);
            if (current(j)) { job = null; show(); }
        }

        void forget(Job j) {
            Ui.confirmDanger(a, Tx.s(R.string.prepare_forget_this_job_2), Tx.s(R.string.prepare_forget_message, j.dir().toString()), Tx.s(R.string.prepare_forget), () -> {
                if (current(j) && !alive() && idle(j)) clearCard(j);
                else a.error(Tx.s(R.string.prepare_pause_first_to_forget_or));
            });
        }

        /** The pack folder this job made itself (the app's packs/<id>, an older job's <work>/android-pack, or the simulated engine's ondevice/fake-pack), else null: an adopted pack is the user's */
        File ownPack(Job j) {
            if (!j.ownsPack()) return null;   // a folder that was there before the job (an adopted one) is the user's
            File p = j.pack(), w = j.work();
            boolean ours = p.equals(AppStorage.pack(a, j.dump(), j.titleId())) || p.getParentFile() != null && (p.getParentFile().equals(w) || p.getParentFile().equals(j.dir()));
            return ours && new File(p, "pack.tsv").isFile() ? p : null;
        }

        static boolean inside(File f, File dir) {
            String fp = f.getAbsolutePath() + "/", dp = dir.getAbsolutePath() + "/";
            return fp.startsWith(dp) || dp.startsWith(fp);
        }

        /** Delete working files (and, when asked, the pack this job made): asked first, never a folder that holds or is inside the dump or the save folder */
        void deleteWork(Job j, boolean pack) {
            File dir = j.dir(), pk = pack ? ownPack(j) : null;
            File save = Folders.save(a, new Game(j.titleId(), j.name(), j.dump().getPath(), j.pack().getPath()));
            if (save == null) { a.error(Tx.s(R.string.err_cannot_be_read, j.name())); return; }
            java.util.List<File> gone = new java.util.ArrayList<>();
            gone.add(dir);
            if (pk != null && !inside(pk, dir)) gone.add(pk);
            for (File g : gone) {
                if (inside(g, j.dump()) || inside(g, save)) {
                    a.error(Tx.s(R.string.err_not_deleted_holds, g.toString(), inside(g, j.dump()) ? Tx.s(R.string.prepare_your_dump) : Tx.s(R.string.prepare_your_save_folder)));
                    return;
                }
            }
            StringBuilder m = new StringBuilder(Tx.s(R.string.prepare_deleted_n_the_working_files) + dir + Tx.s(R.string.prepare_rewritten_code_split_and_translate)
                    + Tx.s(R.string.prepare_n_the_split_s_kept));
            if (pk != null) m.append(inside(pk, dir) ? Tx.s(R.string.prepare_with_the_pack_inside_it) : Tx.s(R.string.prepare_n_the_prepared_pack_and) + pk);
            m.append(Tx.s(R.string.prepare_n_nkept_your_dump) + j.dump() + Tx.s(R.string.prepare_and_your_saves)).append(save != null ? " (" + save + ")" : "")
                    .append(pk == null ? Tx.s(R.string.prepare_and_the_pack) + j.pack() + ")" : "").append(Tx.s(R.string.prepare_saves_are_never_deleted_here));
            m.append(pk != null ? Tx.s(R.string.prepare_n_nthe_game_will_not) : Tx.s(R.string.prepare_n_na_new_prepare_starts));
            Ui.confirmDanger(a, pk != null ? Tx.s(R.string.prepare_delete_the_prepared_pack) : Tx.s(R.string.prepare_delete_working_files_2), m, Tx.s(R.string.prepare_delete), () -> {
                if (!current(j) || alive() || !idle(j) || pk != null && !pk.equals(ownPack(j))) {
                    a.error(Tx.s(R.string.prepare_pause_first_to_forget_or));
                    return;
                }
                android.app.AlertDialog wait = new android.app.AlertDialog.Builder(a).setMessage(Tx.s(R.string.prepare_deleting)).setCancelable(false).show();
                new Thread(() -> {
                    if (!idle(j)) {
                        h.post(() -> { wait.dismiss(); a.error(Tx.s(R.string.prepare_pause_first_to_forget_or)); });
                        return;
                    }
                    for (File g : gone) Job.deleteTree(g);
                    Job.deleteTree(j.splitScan(a));   // the split's kept scan results, in the app's own storage
                    j.deleteResults(a);   // the shaders step's results, in the app's own storage
                    h.post(() -> {
                        wait.dismiss();
                        clearCard(j);
                        a.refresh();
                        android.widget.Toast.makeText(a, Tx.s(R.string.prepare_deleted_your_dump_and_saves), android.widget.Toast.LENGTH_LONG).show();
                    });
                }, "nxpack-delete").start();
            });
        }
    }
}
