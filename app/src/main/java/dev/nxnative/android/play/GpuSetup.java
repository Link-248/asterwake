package dev.nxnative.android.play;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.NpuLink;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.library.PackCheck;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.devices.Fsr4Payload;
import dev.nxnative.android.devices.NpuDevice;
import dev.nxnative.android.devices.NpuHelper;
import dev.nxnative.android.devices.NpuPolicy;
import dev.nxnative.android.devices.NpuSettings;
import dev.nxnative.android.devices.NpuSetup;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.library.GpuCacheLease;
import dev.nxnative.android.library.PackPolicy;
import dev.nxnative.android.library.LayerDir;
import dev.nxnative.android.library.LayerGuard;
import dev.nxnative.android.library.LayerPending;
import dev.nxnative.android.library.ShaderLibs;
import dev.nxnative.android.settings.Lsfg;
import dev.nxnative.android.settings.Prefs;

import android.os.Bundle;
import android.os.Handler;

import java.io.File;
import java.io.IOException;
import java.util.List;

public final class GpuSetup {
    private final GameActivity act;
    private final Handler ui;
    private final PrepareOverlay hud;

    public GpuSetup(GameActivity act, Handler ui, PrepareOverlay hud) {
        this.act = act;
        this.ui = ui;
        this.hud = hud;
    }

    private static final int HELPER_REQUEST = 7843;
    private NpuPolicy.Workloads npu;
    private File npuRoot, motionDll;
    // The renderer lives for one game process, including activity recreation.
    private static boolean preparedLite;
    private boolean supportReady;
    private int motionSession = -1;
    private String activationStatus = "off";
    private boolean preparingNpu, awaitingHelper, npuReturned, npuAllowed, npuTransport;

    public boolean liteReady() {
        return preparedLite;
    }

    public boolean awaitingHelper() { return awaitingHelper; }

    // Android can deliver a restored helper result while this screen is still loading the host.
    private boolean hostLoaded;

    public void loading(boolean helper, boolean returned) {
        awaitingHelper = helper;
        npuReturned = returned;
        preparingNpu = true;
    }

    public void loaded() {
        hostLoaded = true;
        if (!awaitingHelper) prepareAccelerator(!npuReturned);
    }

    public void save(Bundle out) {
        out.putBoolean("npuHelper", awaitingHelper);
        out.putBoolean("npuPreparing", preparingNpu);
        out.putBoolean("npuReturned", npuReturned);
    }

    public void result(int request) {
        if ((request == HELPER_REQUEST || request == NpuSetup.REQUEST) && awaitingHelper) {
            awaitingHelper = false;
            npuReturned = true;
            if (hostLoaded) prepareAccelerator(false);
        }
    }

    private void prepareAccelerator(boolean allowHelper) {
        npu = NpuSettings.workloads(act, act.titleId());
        if (!npu.upscale && !npu.motion && !npu.mlfg) { preparingNpu = false; act.start(); return; }
        preparingNpu = true;
        npuReturned = !allowHelper;
        boolean missing = NpuSetup.missing(act, npu);
        if (missing && allowHelper && !NpuSetup.deferred(act)) {
            awaitingHelper = true;
            NpuSetup.feature(act, true);
            return;
        }
        new Thread(() -> {
            File dll = npu.motion ? Lsfg.find(act) : null;
            File payload = null;
            try {
                if (npu.upscale || npu.mlfg || dll != null) payload = Fsr4Payload.ensure(act);
            } catch (IOException e) {
                android.util.Log.e("nxlaunch", "Accelerator files", e);
            }
            File root = payload;
            boolean graphics = root != null && npu.graphics(dll != null, !missing);
            NpuHelper.Plan plan = graphics ? NpuHelper.prepare(act, root, true, allowHelper && !NpuHelper.GUARDED) : null;
            int session = NpuHelper.motionSession(plan, root, dll != null);
            ui.post(() -> {
                if (act.isFinishing() || act.isDestroyed()) return;
                motionDll = dll;
                motionSession = session;
                npuRoot = root;
                preparedLite = npu.liteReady(root);
                if (plan == null) { finishPreparation(false); return; }
                if (plan.access != NpuPolicy.Access.READY) {
                    if (allowHelper) {
                        awaitingHelper = true;
                        NpuSetup.open(act, true);
                    } else {
                        activationStatus = "compute DSP " + (plan.access == NpuPolicy.Access.BLOCKED ? "stopped" : "unconfirmed");
                        finishPreparation(false);
                    }
                    return;
                }
                if (plan.helper != null) {
                    try {
                        awaitingHelper = true;
                        act.startActivityForResult(plan.helper, HELPER_REQUEST);
                        plan.launched(act);
                        return;
                    } catch (android.content.ActivityNotFoundException | SecurityException e) {
                        awaitingHelper = false;
                        android.util.Log.w("nxlaunch", "NPU helper", e);
                    }
                }
                finishPreparation(true);
            });
        }, "nx-accelerator").start();
    }

    private boolean graphicsTransport() {
        try {
            return NpuDevice.fastRpc();
        } catch (UnsatisfiedLinkError | SecurityException e) {
            android.util.Log.w("nxlaunch", "Cannot check graphics transport", e);
            return false;
        }
    }

    private void finishPreparation(boolean allowed) {
        if (!preparingNpu || act.isFinishing() || act.isDestroyed()) return;
        npuAllowed = allowed;
        if (allowed) activationStatus = "driver requested";
        if (allowed) {
            // A visible transport is a prerequisite. The specific workload still has to run.
            new Thread(() -> {
                boolean visible = graphicsTransport();
                boolean ready = visible && (!npu.needsSupport() || BuildConfig.NX_SUPPORT_SHA256.isEmpty()
                        || NpuLink.connect(act));
                ui.post(() -> {
                    if (act.isFinishing() || act.isDestroyed() || !preparingNpu) return;
                    npuTransport = visible;
                    supportReady = ready;
                    preparingNpu = false;
                    act.start();
                });
            }, "nx-npu-transport").start();
        } else {
            preparingNpu = false;
            act.start();
        }
    }

    // After a shader update the quota scan can visit thousands of files. Keep focus and input
    // responsive, but finish cleanup before opening the save or starting the host and its watcher.
    private boolean layerStarted, layerReady;
    String verifyScan;
    File olderLib;   // the library to play instead of this version's (PackCheck.olderWhileBuilding)
    private static final int SWAP_WAIT_MS = 30_000;

    public void prepareLayer(String id, File packDir, File temp, GameEnv settings) {
        if (layerStarted) return;
        layerStarted = true;
        LayerPending.selfPackage = act.getPackageName();
        boolean enabled = ShaderLibs.layerCovers(id, Prefs.layerEnv(act, id));
        File game = new File(act.getIntent().getStringExtra("game"));
        new Thread(() -> {
            try {
                // An update may be replacing the pack's code (renames, a moment). This game's record is written (ExitWatch.game), so none starts from here on
                for (long end = System.currentTimeMillis() + SWAP_WAIT_MS; Pack.swapping(packDir); android.os.SystemClock.sleep(100))
                    if (System.currentTimeMillis() > end) throw new IllegalStateException("The pack's game code is unfinished: an update of the pack was stopped while it replaced the code. Prepare again finishes it.");
                File older = PackCheck.olderWhileBuilding(act, packDir, game, id);
                // another app's pack is only read: nothing is moved into it, made or tidied there
                boolean foreign = CopyPlan.otherApp(packDir.getPath(), act.getPackageName()) != null;
                File root = foreign ? new File(temp, LayerDir.TEMP_NAME) : LayerDir.resolve(packDir, temp);
                boolean stale = LayerPending.clearStale(root, System.currentTimeMillis());
                String tidy = LayerDir.tidy(root, BuildConfig.NX_DMSH_VK_CHAIN);
                File hostLib = older != null ? older : ShaderLibs.hostLibrary(packDir, id, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI);
                String scan = Pack.verifyScan(packDir, id, older != null ? null : hostLib, enabled && LayerDir.inPack(root, temp), null);
                int dropped = enabled && scan == null ? LayerGuard.dropCovered(root, hostLib, id) : 0;
                File kept = scan != null || ShaderLibs.keptVerifies(hostLib) ? hostLib : null;
                ui.post(() -> {
                    if (act.isFinishing() || act.isDestroyed()) return;
                    PrepareOverlay.layer(root, enabled, hostLib != null, kept);
                    verifyScan = scan;
                    olderLib = older;
                    if (older != null) settings.addLaunchNote("[nxlaunch] an update is still building the new shaders: playing on " + older.getParentFile().getName());
                    if (stale) settings.addLaunchNote("[nxlaunch] shader layer: the marker of a stopped build is removed");
                    if (!tidy.isEmpty()) settings.addLaunchNote("[nxlaunch] shader layer: " + tidy);
                    if (dropped > 0) settings.addLaunchNote("[nxlaunch] shader layer: " + dropped + " requests the shader library already has are dropped");
                    layerReady = true;
                    act.start();
                });
            } catch (RuntimeException e) {
                ui.post(() -> { if (!act.isFinishing() && !act.isDestroyed()) act.fail(String.valueOf(e.getMessage())); });
            }
        }, "nx-layer-prepare").start();
    }

    private static GpuCacheLease gpuCacheLease;
    private static boolean nativeStartAttempted;

    public void releaseUnstartedGpu() {
        if (!nativeStartAttempted) GameWork.execute(() -> {
            if (gpuCacheLease != null) gpuCacheLease.close();
            gpuCacheLease = null;
        });
    }

    /** The file worker owns the reservation through the handoff. Neither the filesystem nor
     * the process list query should hold up input on the game screen. */
    boolean takeGpuCache(File scope) throws IOException {
        if (gpuCacheLease == null) gpuCacheLease = new GpuCacheLease(scope);
        return gpuCacheLease.tryPlay() && jobsGaveWay();
    }

    private boolean waitingForGpu;

    public void waitForCache() {
        if (!waitingForGpu) hud.message(Tx.s(R.string.prepare_gpu_handoff));
        waitingForGpu = true;
        ui.postDelayed(act::start, 80);
    }

    private static final long JOBS_MS = 8_000;
    private static long jobsUntil;

    /** Every job pauses when a game starts (PackService, ModBuildService, NxConvertService). The host starts once their memory is free. A process that still holds it after JOBS_MS is ended: its job goes on from what it saved */
    private boolean jobsGaveWay() {
        long now = android.os.SystemClock.uptimeMillis();
        if (jobsUntil == 0) jobsUntil = now + JOBS_MS;
        List<android.app.ActivityManager.RunningAppProcessInfo> all = act.getSystemService(android.app.ActivityManager.class).getRunningAppProcesses();
        if (all != null) for (android.app.ActivityManager.RunningAppProcessInfo p : all) {
            if (p.uid != android.os.Process.myUid()) continue;
            long kb;
            try { kb = PackPolicy.privateKb(java.nio.file.Files.readAllLines(new File("/proc/" + p.pid + "/status").toPath())); }
            catch (IOException | RuntimeException e) { continue; }   // it ended meanwhile
            if (!PackPolicy.holdsForPlay(p.processName, kb)) continue;
            if (now < jobsUntil) return false;
            android.util.Log.w("nxnative", p.processName + " still held " + (kb >> 10) + " MB: ended for the game");
            android.os.Process.killProcess(p.pid);
        }
        return true;
    }

    void note() {
        if (npuRoot != null)
            Native.note("accelerator: " + NpuDevice.soc() + ", allowed=" + npuAllowed +
                    ", graphics transport=" + npuTransport);
        if (npu.graphics(motionDll != null, true))
            Native.note("activation: " + activationStatus + ", support=" + supportReady + ", motion session=" + motionSession);
    }

    void frameGeneration(List<String> env) {
        Lsfg.env(act, env, npu.mlfg ? null : npu.motion ? motionDll : Lsfg.find(act));   // frame generation: the user's Lossless.dll and the settings
    }

    void acceleratorEnv(List<String> env) {
        npu.env(npuRoot, motionDll != null && motionSession <= 0, npuAllowed, npuTransport, supportReady, env);
    }

    public boolean layerReady() { return layerReady; }

    /** played: the game, its pack and its shader cache. The cached files of everything else go while the host starts, well before the game loads (PackPolicy.cachedByJobs) */
    public void startingHost(File files, File... played) {
        nativeStartAttempted = true;
        new Thread(() -> {
            for (File f : PackPolicy.cachedByJobs(files, java.util.Arrays.asList(played))) Native.dropCache(f.getPath());
        }, "nx-file-cache").start();
    }
}
