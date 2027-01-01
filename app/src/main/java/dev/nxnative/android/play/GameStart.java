package dev.nxnative.android.play;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.formats.PickedPath;
import dev.nxnative.android.library.GpuCacheLease;
import dev.nxnative.android.library.OrigFill;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.updates.ExitWatch;

import android.content.Intent;
import android.os.Handler;
import android.os.ParcelFileDescriptor;

import java.io.File;
import java.io.IOException;

/** Everything that can wait on a provider, storage or a game file before the one host thread starts.
 * GameWork runs open and prepare in order. Readiness and shader checks go between them, before
 * taking the save lock. The activity accepts each result back on the main thread. */
public final class GameStart {
    private final GameActivity act;
    private final GameEnv settings;
    private final GpuSetup gpu;
    private final PrepareOverlay hud;
    private final SaveChoice saves;
    private final String id, name;
    public final File game, packDir;

    private File files, temp, scope, save;
    private String saveId, romfs, lacks;
    private boolean nxOnly;
    private volatile boolean discarded;
    private Pack pack;
    private GameEnv.Launch env;
    private int nupFd = -1;
    private NxPlayback.Selection nx;
    private static NxPlayback.Selection runningNx;   // the host duplicates the descriptor as it opens each image

    public GameStart(GameActivity act, GameEnv settings, GpuSetup gpu, PrepareOverlay hud) {
        this.act = act;
        this.settings = settings;
        this.gpu = gpu;
        this.hud = hud;
        saves = new SaveChoice(act);
        Intent intent = act.getIntent();
        id = intent.getStringExtra("title_id");
        name = intent.getStringExtra("name");
        game = new File(intent.getStringExtra("game"));
        packDir = new File(intent.getStringExtra("pack"));
    }

    /** Keep the same checked pack through GPU handoff, readiness and shader preparation. */
    public boolean open() throws IOException {
        if (pack == null) {
            nxOnly = NxPlayback.only(act, id, game);
            if (!nxOnly && CopyPlan.otherApp(packDir.getPath(), BuildConfig.APPLICATION_ID) == null)
                OrigFill.startIfNeeded(act, id, game, packDir);
            files = act.getExternalFilesDir(null);
            pack = Pack.read(packDir);
            saveId = pack.saveId(id);
            String build = settings.configureHost(pack);
            romfs = nxOnly ? null : pack.romfsPath(game);
            if (!nxOnly && romfs == null) throw new IOException(Nup.isNup(game) ? game.getName() + " has no " + pack.romfsSelector() + " with a RomFS" : "no RomFS in " + game);
            temp = GameEnv.mkdirs(GpuCacheLease.cacheDirectory(files, id, build));
            scope = GpuCacheLease.scope(act.getNoBackupFilesDir(), id, build);
        }
        return gpu.takeGpuCache(scope);
    }

    public void checkLayer() { gpu.prepareLayer(id, packDir, temp, settings); }

    /** A provider can return after the activity has gone. Discard closes its descriptors on this same worker. */
    String openInputs(String path) throws IOException {
        if (!nxOnly && PickedNup.is(act, game.getPath())) nupFd = PickedNup.detachedFd(act, game);
        if (nupFd >= 0) path = PickedPath.forHost(path, game, nupFd);
        nx = NxPlayback.selection(act, id, game, pack);
        return path;
    }

    /** Called only after the checks pass and the game screen is resumed. May span another pause. */
    public Void prepare() throws IOException {
        String original = romfs;
        romfs = openInputs(romfs);
        if (discarded) return null;   // closed while the provider was opening, before locking its save
        if (nx != null) romfs = nx.spec();
        if (romfs == null) throw new IOException(Tx.s(R.string.nx_only_unavailable));

        env = settings.new Launch(id, game, packDir, files, pack, nxOnly, nupFd);
        // A program pack shares its application's save. Its log, temp and host are its own.
        save = saves.saveDir(game, saveId, env.readOverrides());
        if (discarded) return null;
        env.folders();
        File log = hud.openLog(id);
        WebPage.of(id, nxOnly || nx != null ? null : original);
        env.configure(save, temp, romfs, nx != null);
        lacks = Pack.incomplete(packDir, id);
        if (lacks != null) settings.addLaunchNote("[nxlaunch] " + lacks);
        for (String why : Pack.notConverted(packDir, id)) settings.addLaunchNote("[nxlaunch] not converted: " + why);
        env.applyOverrides();
        env.tagRun();
        if ("0".equals(pack.version)) ExitWatch.baseOnly();
        int r = Native.prepareStart(new String[]{"nxhost", packDir.getPath()}, env.lines(), log.getPath(), files.getPath());
        if (r != 0) throw failure(r);
        return null;
    }

    public static IOException failure(int r) {
        return new IOException("the host did not start (" + r + (r == -1 ? ": a start was already tried in this process" : "") + ")");
    }

    public void show(TouchControls controls) {
        hud.skipStart();
        if (lacks != null) hud.notice(lacks);
        hud.prepareStart();
        hud.layerStart();
        env.showPicture(controls);
        gpu.startingHost(files, game, packDir, temp);
    }

    /** Transfer ownership before any further UI work. The host keeps both descriptors for its lifetime. */
    public void started(ReadinessHold readiness, Handler ui) {
        runningNx = nx;
        nx = null;
        nupFd = -1;
        GameWork.execute(() -> env.log(name, romfs, save, saves, readiness, ui));
        Companion.start(act, id, pack, game);
        HomeKeeper.start(act);
    }

    /** Queued behind any pending provider open. A close can itself wait on the provider. */
    public void discard() {
        if (discarded) return;
        discarded = true;
        GameWork.execute(() -> {
            if (nx != null) {
                try { nx.close(); } catch (IOException ignored) {}
                nx = null;
            }
            if (nupFd >= 0) {
                try { ParcelFileDescriptor.adoptFd(nupFd).close(); } catch (IOException ignored) {}
                nupFd = -1;
            }
        });
    }
}
