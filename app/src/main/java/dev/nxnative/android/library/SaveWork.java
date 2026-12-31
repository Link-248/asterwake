package dev.nxnative.android.library;

import dev.nxnative.android.settings.Prefs;

import android.content.Context;
import android.os.Environment;
import java.io.File;
import java.util.HashSet;
import java.util.Set;

/** Which saves are being copied, restored or moved now, and where a game's backups go (SaveUi, UpdateBackupUi, Folders) */
public final class SaveWork {
    private SaveWork() {}

    private static final Set<String> busy = new HashSet<>();
    private static long finished;

    public static synchronized boolean busy() { return !busy.isEmpty(); }

    public static synchronized long finished() { return finished; }

    /** Whether a save operation of this game is running (MainActivity.launch waits) */
    public static synchronized boolean busy(String titleId) { return busy.contains(titleId); }

    public static synchronized boolean take(String titleId) { return busy.add(titleId); }

    public static synchronized void give(String titleId) { busy.remove(titleId); finished++; }

    /** The shared backups folder: &lt;Switch2 root&gt;/save-backups/&lt;id&gt; (Prefs.backupsDir) */
    public static File backups(Game g) { return Prefs.backupsDir(new File(g.gameDir), g.saveId()); }

    /** The app's own backups folder (SaveZip.appBackups) */
    public static File appBackups(Context c, Game g) { return SaveZip.appBackups(AppStorage.root(c), g.saveId()); }

    /** Whether Back up saves exports a zip (SaveZip.export: no shared folder the app may write, or it is inside app storage) */
    public static boolean exports(Context c, Game g) {
        File s = backups(g);
        return SaveZip.export(s, AppStorage.root(c), Environment.isExternalStorageManager() && SaveZip.writable(s));
    }

    /** Where backups go and where a restore's automatic backup goes: the shared folder, or the app's own when the backup is exported */
    public static File target(Context c, Game g) { return exports(c, g) ? appBackups(c, g) : backups(g); }
}
