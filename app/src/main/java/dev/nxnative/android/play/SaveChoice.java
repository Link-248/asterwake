package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.GameFile;
import dev.nxnative.android.library.SaveMigrate;
import dev.nxnative.android.library.SaveStore;
import dev.nxnative.android.settings.Prefs;

import android.widget.Toast;

import java.io.File;
import java.io.IOException;

public final class SaveChoice {
    private final GameActivity act;

    public SaveChoice(GameActivity act) {
        this.act = act;
    }

    private String saveHow = "new", saveNote;

    /**
     * The game's save folder: the one picked in Folders, else the app's own saves/&lt;id&gt; (AppStorage.save; the device save beside it). An older version's save in
     * the old default folder beside the game (&lt;Switch2 root&gt;/saves/&lt;id&gt; for the play app, saves-test/&lt;id&gt; for the test app: Prefs.oldSaveDefault) is
     * copied in once, when the app's save is empty (defaultSave, SaveMigrate). Next in line is the private save of the first versions
     * (&lt;app files&gt;/save/&lt;id&gt;), then &lt;Switch2 root&gt;/save-seed/&lt;id&gt; if no account or device has a save. Falls back to that private folder.
     */
    public File saveDir(File game, String id, String testSave) throws IOException {
        File priv = AppStorage.firstSave(act, id);
        String chosen = Prefs.folder(act, "save_" + id);   // the user's pick (Folders…): used as it is, never migrated into or seeded (the launcher asked about copying)
        File dir = testSave != null ? new File(testSave) : chosen != null ? new File(chosen) : defaultSave(game, id, priv);
        // A picked save folder that is gone is never made again here: that would start a new empty save in its place (the launcher asks: the app's save, or pick it again)
        if (testSave == null && chosen != null && !dir.isDirectory()) throw new IOException(GameFile.saveGoneText(dir.getName()));
        // The save's lock first (kept while the game runs), then a restore (Restore saves…) or swap stopped part way is finished (SaveStore's journal, the host's
        // rules); one that cannot be finished stops the start: never a half save
        holdLock(dir);
        boolean own = testSave == null && chosen == null && dir.equals(AppStorage.save(act, id));
        boolean used = own && Prefs.saveInitialized(act, id);
        // A journal may be the last evidence of a clear. Remember it under the lock, before recovery removes it.
        if (own && !used && SaveMigrate.hasSave(dir)) {
            if (!Prefs.markSaveInitialized(act, id)) throw new IOException(Tx.s(R.string.err_save_record, dir));
            used = true;
        }
        try {
            if (SaveStore.recoverAll(dir)) saveNote = "a save restore or swap that was stopped was finished first";
        } catch (IOException e) {
            throw new IOException("The save folder has an unfinished restore that cannot be finished: " + e.getMessage());
        }
        if (own) SaveMigrate.finish(dir, path -> Prefs.migratedFrom(act, id, path));
        if (testSave != null) {   // a test run's own save folder (env.txt, test app only): used as it is
            if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create the test save folder " + dir);
            saveHow = "DM_SAVE from env-" + id + ".txt (test app)";
            return dir;
        }
        try {
            File root = game.getAbsoluteFile().getParentFile();
            for (String x : new String[] {".pend1", ".pend2"})   // a commit was interrupted: the host finishes it at mount (plat_swap_recover), before anything is migrated or seeded
                if (new File(dir.getPath() + x).exists()) { saveHow = "recovering"; return dir; }
            // A save folder that is there but the app cannot list or write (made or replaced outside the app) stops the start: the fallback below would play an
            // empty folder instead, and the real save would look deleted (issues 428, 451)
            if (GameFile.saveLocked(dir.isDirectory(), dir.list() != null, dir.canWrite())) throw new SaveLocked(GameFile.saveLockedText(dir.getPath()));
            if (!dir.isDirectory() && !dir.mkdirs() || !dir.canWrite()) throw new IOException("cannot create " + dir);
            if (chosen != null) { saveHow = isEmpty(dir) ? "chosen, new" : "chosen"; return dir; }
            if (used || !isEmpty(dir) || SaveMigrate.hasSave(dir)) { saveHow = "existing"; return dir; }
            File seed = new File(root, "save-seed/" + id);
            if (!isEmpty(seed)) {
                SaveStore.copyWhole(seed, dir);
                if (own && !Prefs.markSaveInitialized(act, id)) throw new SaveLocked(Tx.s(R.string.err_save_record, dir));
                saveHow = "seeded";
            }
            return dir;
        } catch (IOException | RuntimeException e) {
            if (e instanceof SaveLocked) throw (SaveLocked) e;
            if (used || SaveMigrate.hasSave(dir)) throw new IOException(e);   // even a failed sync can leave the seed in place
            holdLock(priv);
            SaveStore.recoverAll(priv);
            saveNote = "save folder " + dir + " unusable (" + e.getMessage() + "), using the app's private folder";
            saveHow = isEmpty(priv) ? "new" : "existing";
            return GameEnv.mkdirs(priv);
        }
    }

    /**
     * The default save: the app's saves/&lt;id&gt;, after the one-time copy of the old default's save into it (SaveMigrate: checked file by file, under both saves'
     * locks, never over a save the app has, the old folder only read). If the copy fails and the app save is still empty, this start plays the old folder and the next start
     * tries again. Once copied (Prefs.migratedFrom), the app's save is the game's for good
     */
    private File defaultSave(File game, String id, File priv) throws IOException {
        File app = AppStorage.save(act, id), old = SaveMigrate.source(Prefs.oldSaveDefault(game, id), priv, app, Prefs.saveInitialized(act, id));
        if (old == null) return app;
        SaveMigrate.Result r = SaveMigrate.migrate(old, app);
        switch (r.state) {
            case COPIED:
                saveNote = "copied once from " + old + " (" + r.copied.files + " files, " + SaveStore.size(r.copied.bytes) + ", checked); that folder is kept as it was";
                Toast.makeText(act, Tx.s(R.string.game_save_copied_to_app, app, old), Toast.LENGTH_LONG).show();
                return app;
            case FAILED:
                if (SaveMigrate.hasSave(app, true)) throw new IOException(r.message);   // never play another copy after possible publication
                saveNote = "not copied into the app's storage (" + r.message + "): this start plays the save in " + old + "; the next start tries again";
                Toast.makeText(act, Tx.s(R.string.game_save_copy_failed, r.message, old), Toast.LENGTH_LONG).show();
                return old;
            default:   // the app has a save already, or there is none to copy
                return app;
        }
    }

    /** A save folder the app cannot use (GameFile.saveLocked): the start stops with its sentence, never falling back to another folder */
    private static final class SaveLocked extends IOException {
        private static final long serialVersionUID = 1L;
        SaveLocked(String m) { super(m); }
    }

    private static boolean isEmpty(File d) { String[] l = d.list(); return l == null || l.length == 0; }

    void note(File save) {
        Native.note("[nxlaunch] save: " + save + " (" + saveHow + ")" + (saveNote != null ? "; " + saveNote : ""));
    }

    // ---- The save's lock (SaveStore.Lock on <save>.lock): taken before the save is recovered and kept while this process lives, so a backup or restore of this save
    // never runs beside the game (SaveUi asks SaveStore.inUse); the process ending releases it ----
    private static SaveStore.Lock saveLock;
    private static File saveLocked;

    private static synchronized void holdLock(File save) throws IOException {
        if (saveLock != null && SaveStore.same(saveLocked, save)) return;   // this process holds it already (the game's screen opened again)
        SaveStore.Lock l = SaveStore.tryLock(save);
        if (l == null) throw new IOException("The save " + save + " is in use: a backup or restore of it is working. Try again when it is done.");
        if (saveLock != null) saveLock.close();
        saveLock = l;
        saveLocked = save;
    }
}
