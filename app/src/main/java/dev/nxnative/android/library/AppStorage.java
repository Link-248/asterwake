package dev.nxnative.android.library;

import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.base.Verdict;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.settings.Prefs;

import java.util.Set;
import java.util.LinkedHashSet;
import android.content.Context;

import java.io.File;
import java.util.ArrayList;
import java.util.List;

/**
 * The app's own data root: getExternalFilesDir(null) (/storage/emulated/0/Android/data/&lt;package&gt;/files; the app's private folder when shared storage is not
 * there), as Eden keeps its user folder. Each app (test, play, release) has its own. It holds:
 * <ul>
 * <li>{@code saves/<title ID>} (and its device save {@code saves/<title ID>_device}): a game's save when no save folder was picked in Folders (Folders.save,
 *     GameActivity.saveDir; an older version's save beside the game is copied in once: SaveMigrate)</li>
 * <li>{@code packs/<title ID>/}: the pack Prepare makes (pack.tsv, the modules, shaders/v-&lt;V&gt;/), and the one Import pack… puts in (PackZip); Folders.packFor
 *     looks here after a picked pack folder and before the older places beside the game (Pack.find), which keep working</li>
 * </ul>
 * The host gets these as plain paths (DM_SAVE, the pack folder), as before. Android removes the folder with the app; the manifest's hasFragileUserData lets the user
 * keep it on uninstall. Save backups stay on shared storage (&lt;Switch2&gt;/save-backups/&lt;id&gt;: Prefs.backupsDir), so they outlive an uninstall either way.
 */
public final class AppStorage {
    private AppStorage() {}

    public static File root(Context c) {
        File f = c.getExternalFilesDir(null);
        return f != null ? f : c.getFilesDir();
    }

    public static File moddedPack(Context c, Game g) {
        String slot = Verdict.stamp(g.gameDir, g.titleId);
        return new File(c.getNoBackupFilesDir(), "code-packs/" + slot + "/pack");
    }

    /** A game's save in app storage (the default save folder) */
    public static File save(Context c, String titleId) { return new File(root(c), "saves/" + titleId); }

    /** The private save of the first versions, copied into save() at a start (SaveMigrate.source) and the place a start falls back to when save() can't be used */
    public static File firstSave(Context c, String titleId) { return new File(root(c), "save/" + titleId); }

    /** The folder that holds the packs (packs/&lt;title ID&gt;) */
    public static File packs(Context c) { return new File(root(c), "packs"); }

    public static File pack(Context c, File dump, String id) {
        String key = Profile.dumpKey(dump, id);
        if (key == null) return pack(c, id);
        File dir = new File(packs(c), id + "-" + key);
        PackZip.recover(dir);
        return dir;
    }

    /** Whether a pack made with the game's own profile is here: in the app's packs/&lt;title ID&gt;, listed on Home, or beside a listed file for its Switch 2 Edition (AppStorage.programPack) */
    public static boolean ownPack(Context c, String id) {
        if (new File(pack(c, id), "pack.tsv").isFile()) return true;
        List<Game> games = Game.load(c);
        List<String> jobs = new ArrayList<>(PrepareLine.queued(c));   // a first preparation that isn't finished has no pack yet, only its job
        jobs.add(PrepareLine.active(c));
        if (Job.remembered(c) != null) jobs.add(Job.remembered(c).getPath());
        jobs.addAll(Job.receipts(c));
        for (Game g : games) if (g.titleId.equals(id)) jobs.add(Job.fileOf(new File(new File(g.gameDir).getAbsoluteFile().getParentFile(), id + "-work")).getPath());
        if (PrepareQueue.ownJob(id, jobs, f -> Job.unfinished(f) || !f.isFile() && away(c, f))) return true;
        for (Game g : games) {
            File dir = null;
            if (g.titleId.equals(id)) dir = new File(g.packDir);
            else if (Profile.program(id) > 0 && g.titleId.regionMatches(2, id, 2, 12)) {
                dir = AppStorage.programPack(c, new File(g.gameDir), id);
                if (dir == null) dir = new File(new File(g.gameDir).getAbsoluteFile().getParentFile(), id + "-work/android-pack");   // (not to be seen while its card is out)
            }
            if (dir != null && !dir.getName().matches(id + "-[0-9]+-[0-9a-f]{64}")
                    && (new File(dir, "pack.tsv").isFile() || away(c, dir))) return true;
        }
        return false;
    }

    /** Whether a file can't be told to be gone: its storage is out, or this app may not look there (CopyPlan.unseen) */
    public static boolean away(Context c, File f) { return CopyPlan.ownHidden(f.getPath(), c.getPackageName()) || CopyPlan.unseen(f, CopyPlan.inApp(root(c), f.getPath()) || android.os.Environment.isExternalStorageManager()); }

    /** A game's pack folder in app storage; a swap that stopped part way (PackZip.swapIn) is put back first */
    public static File pack(Context c, String titleId) {
        File p = new File(packs(c), titleId);
        PackZip.recover(p);
        return p;
    }

    /** The app's folders, with every save folder the app knows of protected */
    public static StorageScan.Roots roots(Context c, List<Game> games) {
        StorageScan.Roots r = new StorageScan.Roots(root(c), c.getFilesDir(), c.getCacheDir(), c.getNoBackupFilesDir());
        r.unfinished = GameCopy.unfinished(c);
        File ready = GameCopy.waitingForHome(c);
        if (ready != null) r.parts.add(ready);
        Set<String> ids = new LinkedHashSet<>();
        for (Profile p : Profile.all()) ids.add(p.titleId);
        for (Game g : games) {
            ids.add(g.titleId);
            r.parts.add(new File(g.gameDir));
            if (g.packDir != null) r.parts.add(new File(g.packDir));
            for (Nup n : Nup.companions(new File(g.gameDir))) r.parts.add(n.file);
            r.save(Folders.save(c, g));
            r.save(Prefs.oldSaveDefault(new File(g.gameDir), g.titleId));
            String owner = g.saveId();
            if (owner != null && !owner.equals(g.titleId)) {
                ids.add(owner);
                r.save(Prefs.oldSaveDefault(new File(g.gameDir), owner));
            }
        }
        // A picked save outlives a removed game, even when that game's profile is gone.
        for (java.util.Map.Entry<String, ?> e : Prefs.of(c).getAll().entrySet())
            if (e.getKey().startsWith("folder_save_") && e.getValue() instanceof String) r.save(new File((String)e.getValue()));
        for (String id : ids) r.save(save(c, id));
        return r;
    }

    /**
     * The pack of program n &gt; 0 of a game: the app's packs/&lt;its ID&gt;, else &lt;its ID&gt;-work/android-pack beside the game as pack_android.py writes it, else
     * the one the phone prepared for the generic host, packs/&lt;its ID&gt;-&lt;build&gt; (not the wider Folders.packFor, whose Pack.find takes any pack inside the
     * dump folder, program 0's too). null when it has none yet
     */
    public static File programPack(Context c, File game, String id) {
        File g = game.getAbsoluteFile();
        for (File d : new File[] {pack(c, id), new File(g.getParentFile(), id + "-work/android-pack"), pack(c, g, id)})
            if (new File(d, "pack.tsv").isFile()) return d;
        return null;
    }
}
