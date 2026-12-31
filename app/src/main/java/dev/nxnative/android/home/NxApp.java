package dev.nxnative.android.home;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.base.App;
import dev.nxnative.android.base.Words;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.LayerPending;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.library.SaveStore;
import dev.nxnative.android.library.ShaderLibs;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.settings.Readiness;
import dev.nxnative.android.ui.AppVolume;
import dev.nxnative.android.ui.Look;
import dev.nxnative.android.ui.Sky;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.ui.UiSound;
import dev.nxnative.android.updates.UpdateCheck;

import android.app.Application;
import android.system.Os;
import android.system.OsConstants;

/** Runs first in every process of the app (the launcher, :game, :pack, :readiness, :selftest): a .nup picked in place opens there as any .nup (PickedNup); the shader layer's fallback folder is known (ShaderLibs.appFiles) */
public final class NxApp extends Application {
    @Override public void onCreate() {
        super.onCreate();
        App.context = this;
        // As in swap_tree.h, some storage refuses directory sync even when all the files were synced.
        java.util.concurrent.atomic.AtomicBoolean warned = new java.util.concurrent.atomic.AtomicBoolean();
        SaveStore.syncFolder = dir -> {
            try {
                java.io.FileDescriptor fd = Os.open(dir.getPath(), OsConstants.O_RDONLY | OsConstants.O_CLOEXEC, 0);
                try { Os.fsync(fd); } finally { Os.close(fd); }
            } catch (android.system.ErrnoException e) {
                int n = e.errno;   // ENOTSUP is EOPNOTSUPP on Android
                if (n != OsConstants.EINVAL && n != OsConstants.EOPNOTSUPP && n != OsConstants.EROFS
                        && n != OsConstants.ENOSYS && n != OsConstants.EACCES && n != OsConstants.EPERM) throw new java.io.IOException("cannot sync " + dir + " (" + e.getMessage() + ")", e);
                if (!warned.getAndSet(true)) android.util.Log.w("SaveStore", "Storage cannot sync folders, continuing with files synced", e);
            }
        };
        // Whether the process named in a build marker lives (LayerPending.building, clearStale): a null signal, which needs only the same uid. The app's processes are not
        // dumpable, so with /proc mounted hidepid=invisible no process of the app sees another's /proc/<pid>: from the game every running build of :pack looked gone, the watcher
        // removed its marker each tick and asked for another run (refused, counted as an empty run: the 30 s retry; Ocarina, 2026-11-28: idle 46 % of the time between runs)
        LayerPending.alive = pid -> {
            try { android.system.Os.kill(pid, 0); return true; }
            catch (android.system.ErrnoException e) { return e.errno != android.system.OsConstants.ESRCH; }   // (EPERM: a process lives there)
        };
        Words.source = new Words.Source() {   // the pure classes' text (Words) reads the same resources as Tx
            @Override public String string(String key) {
                int id = getResources().getIdentifier(key, "string", getPackageName());
                return id == 0 ? null : getResources().getString(id);
            }
            @Override public String plural(String key, int count) {
                int id = getResources().getIdentifier(key, "plurals", getPackageName());
                return id == 0 ? null : getResources().getQuantityText(id, count).toString();
            }
        };
        Ui.haptics = Setting.UI_HAPTICS::get;
        UiSound.on = Setting.UI_SOUNDS::get;
        UiSound.volume = c -> AppVolume.gain(Setting.VOLUME.get(c));
        Sky.preparing = () -> Ondevice.showing() && Ondevice.tileState() == Ondevice.TILE_RUNNING;   // (without a job the tile's state says running too)
        NxPlayback.busy = StorageUi::busy;
        NxPlayback.preparing = Ondevice::shows;
        Profile.registry = new java.io.File(getNoBackupFilesDir(), "generated-profiles");
        Profile.packs = AppStorage.packs(this);
        Profile.owned = id -> AppStorage.ownPack(this, id);
        PickedNup.install(this);
        Nup.imports = CopyPlan.games(AppStorage.root(this));
        Nup.records = game -> NxPlayback.records(this, game);
        ShaderLibs.appFiles = getExternalFilesDir(null);   // where the games' temporary folders are: the shader layer's fallback (ShaderLibs.layerWritable)
        Profile.chooseHosts();
        Readiness.minSdk = BuildConfig.NX_MIN_SDK;
        UpdateCheck.android12 = BuildConfig.NX_MIN_SDK < 33;
        if (getPackageName().equals(getProcessName())) Prefs.newLookOnce(this);   // the launcher only: the game and the preparation have processes of their own
        applyTheme(this);
    }

    /** The theme the user picked (Setting.THEME): the app's night mode, for every screen of the launcher (minSdk 33: UiModeManager.setApplicationNightMode) */
    public static void applyTheme(android.content.Context c) {
        boolean groups = HomeLayout.mode(c) == HomeLayout.GROUPS;   // it has colours of its own, always on night
        Ui.groups(c, groups);
        Look.follow(Setting.GAME_COLOURS.get(c), false);
        int t = groups ? 2 : Setting.THEME.get(c);
        android.app.UiModeManager m = c.getSystemService(android.app.UiModeManager.class);
        if (m != null) m.setApplicationNightMode(t == 1 ? android.app.UiModeManager.MODE_NIGHT_NO : t == 2 ? android.app.UiModeManager.MODE_NIGHT_YES : android.app.UiModeManager.MODE_NIGHT_AUTO);
    }
}
