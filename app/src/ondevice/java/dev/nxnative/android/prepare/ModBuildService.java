package dev.nxnative.android.prepare;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.library.PackCheck;
import dev.nxnative.android.PackNative;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Logs;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.DumpCheck;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.ModVariant;
import dev.nxnative.android.library.PackLock;
import dev.nxnative.android.library.PackZip;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.updates.ExitWatch;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.os.IBinder;
import android.os.ParcelFileDescriptor;
import android.os.PowerManager;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;

/** Build from the selected dump in the packer's process. Publish only a complete variant. */
public final class ModBuildService extends Service {
    private static final String CHANNEL = "mod-build";
    private static final int NOTE = 714;
    private Thread worker;
    private volatile boolean timedOut, runningTool;

    public static Intent intent(Context c, Game g, ModVariant v) {
        return new Intent(c, ModBuildService.class).putExtra("title", g.titleId).putExtra("name", g.name)
                .putExtra("dump", g.gameDir).putExtra("normal", g.packDir).putExtra("selection", v.selection);
    }

    public static File log(Context c, Game g) {
        return new File(AppStorage.moddedPack(c, g).getParentFile(), "build.log");
    }

    @Override public IBinder onBind(Intent intent) { return null; }

    private Notification note(String game, int state, String detail) {
        return new Notification.Builder(this, CHANNEL).setSmallIcon(android.R.drawable.stat_sys_download)
                .setContentTitle(game).setContentText(Tx.s(state)).setStyle(new Notification.BigTextStyle().bigText(detail)).build();
    }

    @Override public int onStartCommand(Intent i, int flags, int startId) {
        if (i == null) { stopSelf(startId); return START_NOT_STICKY; }
        if (worker != null) {
            android.widget.Toast.makeText(this, Tx.s(R.string.mods_busy), android.widget.Toast.LENGTH_LONG).show();
            return START_NOT_STICKY;
        }
        Game g = new Game(i.getStringExtra("title"), i.getStringExtra("name"), i.getStringExtra("dump"), i.getStringExtra("normal"));
        NotificationManager nm = getSystemService(NotificationManager.class);
        nm.createNotificationChannel(new NotificationChannel(CHANNEL, Tx.s(R.string.mods_build), NotificationManager.IMPORTANCE_LOW));
        try { startForeground(NOTE, note(g.name, R.string.job_setup, Tx.s(R.string.mods_build))); }
        catch (RuntimeException e) {
            nm.notify(NOTE + 1, note(g.name, R.string.job_failed, e.toString()));
            stopSelf(startId);
            return START_NOT_STICKY;
        }
        timedOut = false;
        worker = new Thread(() -> {
            File log = log(this, g);
            int state;
            String detail;
            try {
                Files.createDirectories(log.getParentFile().toPath());
                Files.write(log.toPath(), new byte[0]);
                PowerManager.WakeLock wake = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "nxnative:mods");
                for (boolean built = false; !built; ) {   // a game that starts stops the build, which is made again once the game has ended
                    if (ExitWatch.gameRunning(this)) nm.notify(NOTE, note(g.name, R.string.job_setup, Tx.s(R.string.prepare_wait_play)));
                    while (ExitWatch.gameRunning(this) && !timedOut) Thread.sleep(PLAY_POLL_MS);
                    if (timedOut || !PackLock.tryLayer()) throw new IOException(Tx.s(R.string.mods_busy));
                    nm.notify(NOTE, note(g.name, R.string.job_setup, Tx.s(R.string.mods_build)));
                    try {
                        wake.acquire();
                        built = build(g, i.getStringExtra("selection"), log);
                    } finally {
                        if (wake.isHeld()) wake.release();
                        PackLock.endLayer();
                    }
                }
                state = R.string.home_ready;
                detail = Tx.s(R.string.mods_play);
            } catch (Exception | UnsatisfiedLinkError e) {
                state = R.string.job_failed;
                String title = Tx.s(R.string.prepare_could_not_prepare_name, g.name);
                detail = String.valueOf(e.getMessage());
                try {
                    Files.write(log.toPath(), ("\n" + title + "\n" + detail + "\n").getBytes(StandardCharsets.UTF_8), StandardOpenOption.APPEND);
                } catch (IOException ignored) { }
            }
            Notification result = note(g.name, state, detail);
            getMainExecutor().execute(() -> {
                nm.notify(NOTE + 1, result);
                worker = null;
                stopForeground(STOP_FOREGROUND_REMOVE);
                stopSelf();
            });
        }, "mod-build");
        worker.start();
        return START_NOT_STICKY;
    }

    private static final long PLAY_POLL_MS = 500;

    /** false: a game started, so nothing was made */
    private boolean build(Game g, String selection, File log) throws Exception {
        File dump = new File(g.gameDir);
        Pack normal = Pack.read(new File(g.packDir));
        if (!normal.titleId.equals(g.titleId) || normal.simulated || "fake".equals(BuildConfig.NX_PACK_ENGINE))
            throw new IOException(Tx.s(R.string.mods_need_pack));
        String problem = PackCheck.blocking(this, normal, dump);
        if (problem != null) throw new IOException(problem);
        ModVariant variant = new ModVariant(this, g, normal, ModVariant.enabled(this, g));
        if (!selection.equals(variant.selection)) throw new IOException(Tx.s(R.string.mods_build_first));
        File part = new File(variant.pack.getParentFile(), "building");
        Job.deleteTree(part);
        try (ParcelFileDescriptor fd = Nup.picked(dump) ? PickedNup.descriptor(this, dump) : null) {
            DumpCheck.Result r = new DumpCheck.Result();
            r.dump = dump;
            r.titleId = g.titleId;
            r.version = Long.parseLong(normal.program > 0 ? normal.version : normal.gameVersion(dump));
            r.program = normal.program;
            r.work = variant.pack.getParentFile();
            Job job = Job.create(r, part, true);
            job.modArgs = variant.args.toArray(new String[0]);
            job.reuseShaders(normal.dir);
            PackNative.context(this);
            File tool = new File(PackNative.repo(), "prepare/pack/pack_android.py");
            Profile profile = Pack.profileFor(normal.dir, g.titleId);   // a game without a profile: the one its normal pack was made with, which the tool only reads
            boolean generated = profile != null && profile.generated;
            String[] env = java.util.Arrays.asList("DM_GAME=" + g.titleId, "DM_GAMES_DIR=" + (generated ? profile.gamesDir : ""), "DM_GAMES_FIRST=" + (generated ? "1" : ""), "DM_REWRITE_J=1",
                    "DM_PACKER_COMMIT=" + BuildConfig.NX_COMMIT, "TMPDIR=" + getCacheDir(),
                    "DM_NUP_FD=" + (fd == null ? "" : fd.getFd() + ":" + dump.getAbsolutePath())).toArray(new String[0]);
            if (timedOut || PackLock.layerStopAsked()) throw new IOException(Tx.s(R.string.mods_busy));
            int rc;
            runningTool = true;
            Thread play = new Thread(() -> {
                try {
                    while (!ExitWatch.gameRunning(this)) Thread.sleep(PLAY_POLL_MS);
                    if (runningTool) PackNative.packInterrupt();
                } catch (InterruptedException e) { /* the tool ended */ }
            }, "mod-play");
            play.start();
            try { rc = PackNative.run0(tool.getPath(), job.rewriteArgs(), env, log.getPath()); }
            finally { runningTool = false; play.interrupt(); }
            if (!timedOut && (rc == PackEngine.INTERRUPTED || ExitWatch.gameRunning(this))) return false;
            if (rc != 0) {
                String tail = Logs.tail(log, 4096).trim();
                int red = tail.lastIndexOf("[RED] ");
                throw new IOException(red >= 0 ? tail.substring(red + 6) : tail);
            }
            Pack made = Pack.read(part);
            if (!g.titleId.equals(made.titleId) || made.unfinishedModule() != null || !BuildCheck.builds(made).equals(BuildCheck.builds(normal))
                    || !selection.equals(new ModVariant(this, g, normal, ModVariant.enabled(this, g)).selection))
                throw new IOException(Tx.s(R.string.mods_build_first));
            if (timedOut) throw new IOException(Tx.s(R.string.mods_busy));
            if (ExitWatch.gameRunning(this)) return false;
            Files.write(new File(part, "selection").toPath(), selection.getBytes(StandardCharsets.US_ASCII));
            PackZip.swapIn(part, variant.pack);
            return true;
        } finally {
            Job.deleteTree(part);
        }
    }

    @Override public void onTimeout(int startId, int type) {
        timedOut = true;
        if (runningTool) PackNative.packInterrupt();
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
    }
}
