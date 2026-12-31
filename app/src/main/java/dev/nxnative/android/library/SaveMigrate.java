package dev.nxnative.android.library;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.function.Consumer;

/**
 * The one-time copy of a game's save from its old default folder on shared storage (&lt;Switch2 root&gt;/saves/&lt;id&gt; for the play app, saves-test/&lt;id&gt; for
 * the test app, the root being the folder that holds the game folder or the .nup: Prefs.oldSaveDefault) into the app's own storage (AppStorage.save:
 * Android/data/&lt;package&gt;/files/saves/&lt;id&gt;), or from the first versions' private save, with the device save and other users. No Android classes: the JVM test (LauncherJvmTest, run by
 * app/tests/test_android_saves.py) runs it on the Mac.
 * <ul>
 * <li>The old folder is only read: never written, moved or deleted (a lock file &lt;old&gt;.lock beside it, as every game start and backup of it took before, is all
 *     that is made there). An old save with an unfinished commit or restore (the host's or SaveStore's journal) is not copied: the start uses the old folder, whose
 *     recovery finishes it, and the next start copies.</li>
 * <li>Never over a save: an app save whose main folder holds a file is left as it is (APP_HAS_SAVE), and so is one with a journal of its own.</li>
 * <li>Under both saves' locks (SaveStore.Lock), so no backup, restore or game of either runs beside the copy.</li>
 * <li>The copy goes into a staging folder beside the app save (&lt;saves&gt;/.&lt;id&gt;.migrate/main, device, _user_&lt;uid&gt;), is checked file by file (path, size, SHA-256) against
 *     the old save and the old save scanned again. The manifest beside the staging folder records which copy is in progress, even when an earlier migration is
 *     already in the preferences. The main save goes in last. On a retry a part already in place is checked and kept. The caller can fall back only if the app save is known to be empty.</li>
 * </ul>
 */
public final class SaveMigrate {
    public enum State {
        /** the old save was copied in and checked: play the app save */
        COPIED,
        /** the app save has a save already (or a journal): nothing copied, play it */
        APP_HAS_SAVE,
        /** the old folder has no save: nothing copied, play the app save (empty: a new save) */
        NO_OLD_SAVE,
        /** copy failed, possibly after a part reached the app folder */
        FAILED
    }

    public static final class Result {
        public final State state;
        public final String message;
        public final SaveStore.Manifest copied;   // COPIED: what was copied (main/…, device/…)

        public Result(State s, String m, SaveStore.Manifest c) { state = s; message = m; copied = c; }

        @Override public String toString() { return state + (message != null ? ": " + message : ""); }
    }

    static final String STAGING = ".migrate";

    private SaveMigrate() {}

    /** An account can be the only save of a game. A journal can be all that tells us where it is. */
    public static boolean hasSave(File save) { return hasSave(save, false); }

    /** An unreadable old folder cannot claim a new game. An unreadable destination cannot be ruled out after a failed move. */
    public static boolean hasSave(File save, boolean onListError) {
        if (SaveStore.pending(save) || SaveStore.hasFiles(save) || SaveStore.hasFiles(SaveStore.device(save))) return true;
        try {
            for (File u : SaveStore.users(save)) if (SaveStore.pending(u) || SaveStore.hasFiles(u)) return true;
        } catch (IOException e) { return onListError; }
        return false;
    }

    /** Device and account siblings. Use only names the host mounts, never paths read from a migration record. */
    private static Map<String, File> siblings(File save) throws IOException {
        Map<String, File> parts = SaveStore.parts(save);
        parts.remove(SaveStore.MAIN);
        for (File u : SaveStore.users(save)) {
            if (SaveStore.pending(u)) throw new IOException("unfinished commit or restore of " + u);
            if (!Files.notExists(u.toPath())) parts.put(u.getName().substring(save.getName().length()), u);
        }
        return parts;
    }

    /** A pending save is used in place first: stage 1 may have deleted its last file, and the next start must finish the journal under its lock */
    static boolean needed(File old, File app) {
        return !SaveStore.same(old, app) && !SaveStore.pending(app) && !SaveStore.hasFiles(app) && hasSave(old);
    }

    /** Each part is published by a directory rename. A different nonempty part belongs to the player. */
    private static boolean changed(SaveStore.Manifest want, SaveStore.Manifest have, Map<String, File> live) {
        for (String k : live.keySet()) {
            SaveStore.Manifest part = have.sub(k);
            if (part.files > 0 && want.sub(k).diff(part) != null) return true;
        }
        return false;
    }

    /** The old default once, else the first versions' private save. Never take a device save played since for half a copy */
    public static File source(File old, File priv, File app, boolean done) {
        if (SaveStore.pending(app) || SaveStore.hasFiles(app)) return null;
        try {
            File record = record(app);
            if (record.isFile()) {
                SaveStore.Manifest m = SaveStore.readManifest(record);
                File from = m.source.equals(priv.getAbsolutePath()) ? priv : m.source.equals(old.getAbsolutePath()) ? old : null;
                if (from == null || !needed(from, app)) return null;
                Map<String, File> live = siblings(app);
                SaveStore.Manifest have = SaveStore.scanParts(live);
                return changed(m, have, live) || m.diff(have) == null ? null : from;
            }
            File from = !done && needed(old, app) ? old : needed(priv, app) ? priv : null;
            if (from == null) return null;
            for (File u : SaveStore.users(app)) if (SaveStore.pending(u) || SaveStore.hasFiles(u)) return null;
            File mine = SaveStore.device(app);
            // After play, even an empty save is the player's. A missing app folder can still need the private fallback.
            if (!SaveStore.hasFiles(mine)) return done && app.isDirectory() ? null : from;
            // Earlier copies had no record. A previous preference needs evidence of another copy stopped after the device rename.
            if (done) {
                File stage = staging(app), main = new File(stage, SaveStore.MAIN);
                if (!main.isDirectory() || new File(stage, SaveStore.DEVICE).exists() || SaveStore.scan(main).diff(SaveStore.scan(from)) != null) return null;
            }
            File theirs = SaveStore.device(from);
            return SaveStore.hasFiles(from) && SaveStore.hasFiles(theirs) && SaveStore.scan(mine).diff(SaveStore.scan(theirs)) == null ? from : null;
        } catch (IOException | RuntimeException e) { return null; }
    }

    /** The staging folder beside the app save: &lt;parent&gt;/.&lt;id&gt;.migrate */
    static File staging(File app) { return new File(app.getAbsoluteFile().getParentFile(), "." + app.getName() + STAGING); }

    /** Launcher only. Older launchers ignore it, the host only sees the ordinary save folders */
    private static File record(File app) { return new File(staging(app).getPath() + SaveStore.MANIFEST); }

    /** With the app save locked, remember a completed copy before retiring its record. A stop just after the last rename also comes here. */
    public static void finish(File app, Consumer<String> remember) throws IOException {
        File record = record(app);
        if (!record.isFile()) return;
        SaveStore.Manifest want = SaveStore.readManifest(record);
        Map<String, File> now = siblings(app);
        now.put(SaveStore.MAIN, app);
        SaveStore.Manifest have = SaveStore.scanParts(now);
        if (!changed(want, have, now)) {
            if (have.files < want.files) throw new IOException("unfinished save copy from " + want.source + ": the original is needed to finish it");
            remember.accept(want.source);
        }
        // A save played on since wins too. Never leave an old record for a later start to replay.
        File stage = staging(app);
        stage.delete();   // only if empty
        if (!record.delete()) throw new IOException("cannot remove " + record);
        SaveStore.dirSync(app);
    }

    /** Copies under both locks. The game calls finish when it has the app save locked for play. */
    public static Result migrate(File old, File app) {
        if (SaveStore.same(old, app)) return new Result(State.APP_HAS_SAVE, null, null);
        if (SaveStore.hasFiles(app) || SaveStore.pending(app)) return new Result(State.APP_HAS_SAVE, null, null);
        if (!hasSave(old)) return new Result(State.NO_OLD_SAVE, null, null);
        try (SaveStore.Lock la = SaveStore.lock(app); SaveStore.Lock lo = SaveStore.lock(old)) {
            // again under the locks: a restore or a game may have written either before they were taken
            if (SaveStore.hasFiles(app) || SaveStore.pending(app)) return new Result(State.APP_HAS_SAVE, null, null);
            if (SaveStore.pending(old)) return new Result(State.FAILED, "the save in " + old + " has an unfinished commit or restore: it is finished at this start, and copied at the next", null);
            if (!hasSave(old)) return new Result(State.NO_OLD_SAVE, null, null);
            File stage = staging(app);
            try {
                return copy(old, app, stage);
            } finally {
                if (stage.exists()) SaveStore.deleteTree(stage);   // only while we hold both locks
            }
        } catch (IOException | RuntimeException e) {
            return new Result(State.FAILED, e.getMessage(), null);
        }
    }

    private static Result copy(File old, File app, File stage) throws IOException {
        Map<String, File> parts = siblings(old);
        if (!Files.notExists(old.toPath())) parts.put(SaveStore.MAIN, old);   // last, after all users and the shared device save
        SaveStore.Manifest want = SaveStore.scanParts(parts);
        want.source = old.getAbsolutePath();
        Map<String, File> ready = new LinkedHashMap<>(), now = new LinkedHashMap<>();
        for (Map.Entry<String, File> e : siblings(app).entrySet()) {
            if (!SaveStore.hasFiles(e.getValue())) continue;
            if (want.sub(e.getKey()).diff(SaveStore.scan(e.getValue())) != null)
                throw new IOException(e.getValue() + " already holds a different save");
            ready.put(e.getKey(), e.getValue());   // already published by a stopped copy: keep it in place
        }
        SaveStore.writeManifest(want, record(app));
        if (stage.exists()) SaveStore.deleteTree(stage);
        if (stage.exists() || !stage.mkdirs()) throw new IOException("cannot create " + stage);
        for (Map.Entry<String, File> e : parts.entrySet()) {
            String k = e.getKey();
            now.put(k, k.equals(SaveStore.MAIN) ? app : k.equals(SaveStore.DEVICE) ? SaveStore.device(app) : new File(app.getPath() + k));
            if (ready.containsKey(k)) continue;
            File copy = new File(stage, k);
            SaveStore.copyTree(e.getValue(), copy);
            ready.put(k, copy);
        }
        String d = want.diff(SaveStore.scanParts(ready));
        if (d != null) throw new IOException("the copy does not match the save (" + d + ")");
        String changed = want.diff(SaveStore.scanParts(parts));
        if (changed != null) throw new IOException("the save changed while it was copied (" + changed + ")");
        for (Map.Entry<String, File> e : now.entrySet()) {
            File to = e.getValue(), copy = ready.get(e.getKey());
            if (to.equals(copy)) continue;
            if (SaveStore.hasFiles(to)) throw new IOException(to + " already holds a save");
            if (to.exists()) SaveStore.deleteTree(to);   // only empty folders
            if (!copy.renameTo(to)) throw new IOException("cannot move " + copy + " to " + to);
        }
        if (!app.isDirectory() && !app.mkdirs()) throw new IOException("cannot create " + app);
        SaveStore.dirSync(app);
        String after;
        try { after = want.diff(SaveStore.scanParts(now)); } catch (IOException e) { after = e.toString(); }
        if (after != null) {
            // Undo the main rename as a unit. A stop during a file-by-file delete would look like a save played since the move.
            if (now.containsKey(SaveStore.MAIN)) {
                File main = new File(stage, SaveStore.MAIN);
                if (!app.renameTo(main)) throw new IOException("cannot move " + app + " to " + main);
                SaveStore.dirSync(app);
            }
            throw new IOException("the app's copy does not match the save after the move (" + after + ")");
        }
        return new Result(State.COPIED, null, want);
    }
}
