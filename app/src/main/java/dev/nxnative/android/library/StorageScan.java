package dev.nxnative.android.library;

import dev.nxnative.android.base.Words;
import dev.nxnative.android.formats.CopyPlan;

import java.io.File;
import java.io.IOException;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * Settings › Storage (StorageUi): what the app wrote that can go, found by name under the app's own folders only, and the deletion of what the player picked.
 * <ul>
 * <li>Only the kinds below are ever listed (an allow-list of names under known roots: the external files folder, the internal files folder, the cache, the
 *     no-backup folder). Nothing else in those folders is listed, whatever it is.</li>
 * <li>Saves are never listed or deleted: {@link #refuse} turns down any path that is a save root, lies inside one, holds one, or sits beside one with its name as a
 *     prefix (the save's working siblings: &lt;save&gt;.lock, _device, .restore, .pend1 …). The save roots are the fixed ones of {@link Roots} (saves/, save/,
 *     save-backups/, save-import/) and every save folder the caller adds (picked ones, the old defaults). It is checked when an item is listed and again right before it
 *     is deleted.</li>
 * <li>The pack of a listed game and the shader library it plays are not offered; {@link #gameData} lists them for one game when the player asks for exactly that.</li>
 * </ul>
 * Deletion does not follow symbolic links (a link is removed, never what it names). The caller refuses the scan while a game or Prepare runs.
 * No Android classes: the JVM test (StorageScanJvmTest, app/tests/test_android_storage.py) runs it on the Mac.
 */
public final class StorageScan {
    private StorageScan() {}

    public enum Kind {
        OLD_SHADERS(Words.s("game_old_shader_library_versions", "Old shader library versions"), true, Words.s("game_libraries_of_earlier_app_versions", "Libraries of earlier app versions in packs that already have this version's library.")),
        UNFINISHED(Words.s("game_unfinished_copies_and_imports", "Unfinished copies and imports"), true, Words.s("game_left_by_a_copy_pack", "Left by a copy, pack import, driver install or restamp that was stopped part way.")),
        DOWNLOADS(Words.s("game_downloads", "Downloads"), true, Words.s("game_update_and_driver_downloads_left", "Update and driver downloads left in the cache.")),
        FILEBACK(Words.s("game_ram_saver_files", "RAM saver files"), true, Words.s("game_memory_files_a_game_left", "Memory files a game left behind when it was stopped.")),
        OLD_LOGS(Words.s("game_old_logs", "Old logs"), true, Words.s("game_run_logs_except_the_newest", "Run logs, except the newest of each game.")),
        LAYER(Words.s("game_shader_cache_built_while_playing", "Shader cache built while playing"), false, Words.s("game_shaders_a_game_asked_for", "Shaders a game asked for that its library lacked, built while you played (each pack's shaders/layer). Rebuilt as you play: the first minutes after may stutter or look incomplete again.")),
        GAME_TEMP(Words.s("game_game_temporary_files", "Game temporary files"), false, Words.s("game_each_game_s_temporary_folder", "Each game's temporary folder and pipeline cache. They come back as you play; the first minutes may stutter again.")),
        UNUSED_PACKS(Words.s("game_packs_of_games_not_in", "Packs of games not in your list"), false, Words.s("game_adding_such_a_game_again", "Adding such a game again would need Prepare again.")),
        UNUSED_COPIES(Words.s("game_game_copies_not_in_your", "Game copies not in your list"), false, Words.s("game_copies_made_with_copy_into", "Copies made with Copy into the app that no game in the list uses.")),
        GAME_DATA(Words.s("game_game_data", "Game data"), false, Words.s("game_the_game_s_pack_with", "The game's pack with its shaders, temporary files, logs and DLC links. Play then needs Prepare again; saves stay."));

        public final String title, about;
        public final boolean preselected;
        Kind(String title, boolean preselected, String about) { this.title = title; this.preselected = preselected; this.about = about; }
    }

    /** One file or folder that can go */
    public static final class Item {
        public final Kind kind;
        public final File file;
        public final String label;
        public final long bytes;
        public Item(Kind kind, File file, String label, long bytes) { this.kind = kind; this.file = file; this.label = label; this.bytes = bytes; }
        @Override public String toString() { return kind + " " + label + " " + bytes; }
    }

    /** A game of the list: its title ID, game file or folder, pack folder */
    public static final class Listed {
        final String titleId, gameDir, packDir;
        public Listed(String titleId, String gameDir, String packDir) { this.titleId = titleId; this.gameDir = gameDir; this.packDir = packDir; }
    }

    /** Where the app writes, and the save folders that are never touched */
    public static final class Roots {
        public final File ext, files, cache, noBackup;
        public File unfinished;   // the copy named by GameCopy's record, if any
        public final List<File> saves = new ArrayList<>();
        final Set<File> parts = new HashSet<>();   // listed games, packs and their separate updates and DLC (Nup.companions)
        public final Set<File> preparing = new HashSet<>();   // unfinished jobs and the files they need, even before a game has a card
        public final Set<File> jobs = new HashSet<>();   // work folders of a preparation, beside the game's file (preparation): only the job's own files in them go
        /** ext: AppStorage.root; files: getFilesDir; cache: getCacheDir; noBackup: getNoBackupFilesDir (null for none) */
        Roots(File ext, File files, File cache, File noBackup) {
            this.ext = ext; this.files = files; this.cache = cache; this.noBackup = noBackup;
            for (File r : new File[] {ext, files}) {
                if (r == null) continue;
                for (String n : new String[] {"saves", "save", "save-backups", "save-import"}) saves.add(new File(r, n));
            }
        }
        /** A save folder elsewhere (picked in Folders, an older default): it, its insides and its siblings named after it are protected too */
        Roots save(File f) { if (f != null) saves.add(f); return this; }
        List<File> all() {
            List<File> l = new ArrayList<>();
            for (File f : new File[] {ext, files, cache, noBackup}) if (f != null) l.add(f);
            return l;
        }
    }

    // ---- The guard ----

    private static String canon(File f) throws IOException { return f.getCanonicalPath(); }

    private static boolean inside(String child, String parent) { return child.startsWith(parent.endsWith(File.separator) ? parent : parent + File.separator); }

    /**
     * null when f may be deleted, else why not: outside the app's roots (or a root itself), or a save (the folder, inside it, holding it, or a working sibling named
     * after it). Compared by canonical paths; a path that cannot be resolved is refused.
     */
    public static String refuse(Roots r, File f) {
        if (f == null) return Words.s("game_no_path", "no path");
        String c;
        try { c = canon(f); } catch (IOException e) { return "cannot resolve " + f; }
        boolean in = false;
        for (File root : r.all()) {
            try {
                String rc = canon(root);
                if (c.equals(rc)) return "an app folder itself: " + f;
                if (inside(c, rc)) in = true;
            } catch (IOException ignored) { /* a root that cannot be resolved holds nothing */ }
        }
        if (!in) return Words.s("game_outside_the_app_s_folders", "outside the app's folders: ") + f;
        String name = new File(c).getName(), parent = new File(c).getParent();
        // A whole work folder is never an unused copy. Only explicit removal can take the job's own files (preparation).
        if (r.ext != null && name.matches(TITLE + "-work") && same(CopyPlan.games(r.ext), parent))
            return Words.s("prepare_notification_channel", "Preparing a game") + ": " + f;
        for (File w : r.preparing) {
            String wc;
            try { wc = canon(w); } catch (IOException e) { return "cannot resolve " + w; }
            if (c.equals(wc) || inside(c, wc) || inside(wc, c)) return Words.s("prepare_preparing_is_not_finished", "Preparing is not finished") + ": " + f;
        }
        c = c.toLowerCase(Locale.ROOT);   // a picked path on shared storage may use different case
        for (File s : r.saves) {
            String sc;
            try { sc = canon(s).toLowerCase(Locale.ROOT); } catch (IOException e) { return Words.s("game_a_save_folder_cannot_be", "a save folder cannot be resolved: ") + s; }
            if (c.equals(sc) || inside(c, sc)) return "a save: " + f;
            if (inside(sc, c)) return "holds a save: " + f;
            File sf = new File(sc);
            if (parent != null && parent.equalsIgnoreCase(sf.getParent()) && name.toLowerCase(Locale.ROOT).startsWith(sf.getName())) return "beside a save, named after it: " + f;
        }
        return null;
    }

    // ---- Sizes and deletion (no link followed) ----

    public static long size(File f) {
        Path p = f.toPath();
        if (Files.isSymbolicLink(p)) return 0;
        if (!Files.isDirectory(p)) return f.length();
        long[] n = {0};
        try {
            Files.walkFileTree(p, new SimpleFileVisitor<Path>() {
                @Override public FileVisitResult visitFile(Path x, BasicFileAttributes a) { if (a.isRegularFile()) n[0] += a.size(); return FileVisitResult.CONTINUE; }
                @Override public FileVisitResult visitFileFailed(Path x, IOException e) { return FileVisitResult.CONTINUE; }
            });
        } catch (IOException ignored) { /* what was counted */ }
        return n[0];
    }

    // After the caller's path checks. Count logical bytes at removal, even if a later entry fails.
    static void deleteTree(Path p, Result res) throws IOException {
        if (Files.notExists(p, LinkOption.NOFOLLOW_LINKS)) return;
        Files.walkFileTree(p, new SimpleFileVisitor<Path>() {   // walkFileTree does not follow links: a link inside is visited as a file and removed itself
            @Override public FileVisitResult visitFile(Path x, BasicFileAttributes a) throws IOException {
                if (Files.deleteIfExists(x) && a.isRegularFile()) res.freed += a.size();
                return FileVisitResult.CONTINUE;
            }
            @Override public FileVisitResult postVisitDirectory(Path d, IOException e) throws IOException { if (e != null) throw e; Files.deleteIfExists(d); return FileVisitResult.CONTINUE; }
        });
    }

    /** The result of a deletion: bytes freed, and a line for each item that was refused or not fully deleted */
    public static final class Result {
        public long freed;
        public final List<String> problems = new ArrayList<>();
    }

    /** Deletes the items, each checked by the guard again first */
    public static Result delete(Roots r, List<Item> items) {
        Result res = new Result();
        for (Item it : items) {
            boolean job = r.jobs.contains(it.file);
            String why = job ? refuseJob(r, it.file) : refuse(r, it.file);
            if (why == null && r.ext != null && CopyPlan.games(r.ext).equals(it.file.getParentFile())) {
                if (it.kind == Kind.UNFINISHED && !it.file.equals(r.unfinished)) why = "no longer the unfinished copy: " + it.file;
                if (copyInUse(r, it.file)) why = "still used: " + it.file;
            }
            if (why != null) { res.problems.add("not removed (" + why + ")"); continue; }
            try {
                if (job) deleteJob(it.file, res); else deleteTree(it.file.toPath(), res);
            } catch (IOException | SecurityException e) {
                res.problems.add(Words.s("game_not_all_of", "not all of ") + it.label + Words.s("game_could_be_removed", " could be removed: ") + e.getMessage());
            }
        }
        return res;
    }

    // ---- The scan ----

    public static final String TITLE = "[0-9A-Fa-f]{16}";
    // The names other classes give their files, repeated so this class compiles alone (no Android class): PACK_PARTIAL / REPLACED, DRIVER_INSTALLING / REPLACED,
    // LogProvider.DIGEST; StorageScanJvmTest checks they still match
    static final String PACK_PARTIAL = ".partial", PACK_REPLACED = ".replaced", DRIVER_INSTALLING = ".installing", DRIVER_REPLACED = ".replaced-", DIGEST = ".digest.txt";

    private static File[] list(File d) {
        File[] l = d == null ? null : d.listFiles();
        if (l == null) return new File[0];
        Arrays.sort(l);
        return l;
    }

    private static void add(Roots r, List<Item> out, Kind k, File f, File root) {
        if (!f.exists() && !Files.isSymbolicLink(f.toPath())) return;
        if (refuse(r, f) != null) return;   // never listed: the deletion would refuse it anyway
        String label = root != null && f.getPath().startsWith(root.getPath() + File.separator) ? f.getPath().substring(root.getPath().length() + 1) : f.getPath();
        out.add(new Item(k, f, label, size(f)));
    }

    private static boolean same(File a, String b) {
        if (b == null) return false;
        try { return a.getCanonicalFile().equals(new File(b).getCanonicalFile()); } catch (IOException e) { return a.getAbsoluteFile().equals(new File(b).getAbsoluteFile()); }
    }

    private static boolean within(String path, File dir) {
        if (path == null) return false;
        try { String p = canon(new File(path)), d = canon(dir); return p.equals(d) || inside(p, d); } catch (IOException e) { return false; }
    }

    static boolean copyInUse(Roots r, File dir) {
        Path path = dir.toPath().toAbsolutePath().normalize();
        for (File part : r.parts)   // keep both the path the list uses and the file it leads to
            if (part.toPath().toAbsolutePath().normalize().startsWith(path) || within(part.getPath(), dir)) return true;
        return false;
    }

    /** Whether the player's own file or folder f must stay: a listed game, a pack or a save is it or lies in it, or it is the app's */
    static boolean needed(Roots r, File f) {
        for (File root : r.all()) if (within(f.getPath(), root)) return true;
        for (File s : r.saves) if (within(s.getPath(), f)) return true;
        return copyInUse(r, f);
    }

    /**
     * What can go. current: this APK's DMSH_VK_CHAIN; keep: an update download waiting for its install (not listed), or null; listed: the game list (their packs and
     * copies are not offered)
     */
    public static List<Item> scan(Roots r, List<Listed> listed, String current, File keep) {
        List<Item> out = new ArrayList<>();
        File packs = r.ext == null ? null : new File(r.ext, "packs");
        // Packs in app storage: unfinished imports, a replaced pack whose successor is in place, old library versions and restamp leftovers, packs of no listed game
        for (File p : list(packs)) {
            String n = p.getName();
            if (n.endsWith(PACK_PARTIAL) && n.substring(0, n.length() - PACK_PARTIAL.length()).matches(TITLE)) { add(r, out, Kind.UNFINISHED, p, r.ext); continue; }
            if (n.endsWith(PACK_REPLACED)) {
                String id = n.substring(0, n.length() - PACK_REPLACED.length());   // put back by PackZip.recover when the pack itself is missing: only then is it still needed
                if (id.matches(TITLE) && new File(new File(packs, id), "pack.tsv").isFile()) add(r, out, Kind.UNFINISHED, p, r.ext);
                continue;
            }
            if (!n.matches(TITLE) || !p.isDirectory()) continue;
            boolean used = false;
            for (Listed g : listed) used |= g.titleId.equalsIgnoreCase(n) || within(g.packDir, p);
            if (!used) { add(r, out, Kind.UNUSED_PACKS, p, r.ext); continue; }
            File sh = new File(p, "shaders");
            // Never offer the same libraries again through a linked pack or shader folder.
            if (Files.isSymbolicLink(p.toPath()) || Files.isSymbolicLink(sh.toPath())) continue;
            boolean haveCurrent = current != null && !current.isEmpty() && new File(new File(sh, "v-" + current), "dmsh_vk.lib").isFile();
            for (File v : list(sh)) {
                String vn = v.getName();
                if (vn.startsWith(".restamp-")) add(r, out, Kind.UNFINISHED, v, r.ext);
                // only once this version's library is there: until then an older one is what the game plays, and what a delta update starts from
                else if (haveCurrent && vn.startsWith("v-") && !vn.equals("v-" + current) && v.isDirectory()) add(r, out, Kind.OLD_SHADERS, v, r.ext);
            }
        }
        // The shader layer of each listed game's pack (shaders/layer: built while playing, kept between runs; its own item, never part of the temporary files), each once
        Set<String> layers = new HashSet<>();
        for (Listed g : listed) {
            if (g.packDir == null) continue;
            File l = new File(g.packDir, "shaders/layer");
            if (!l.isDirectory()) continue;
            String key;
            try { key = canon(l); } catch (IOException e) { continue; }
            if (layers.add(key)) add(r, out, Kind.LAYER, l, r.ext);
        }
        // Only the recorded copy is known to be unfinished. Older leftovers are offered unchecked.
        for (Listed l : listed) {
            if (l.gameDir != null) r.parts.add(new File(l.gameDir));
            if (l.packDir != null) r.parts.add(new File(l.packDir));
        }
        for (File g : list(r.ext == null ? null : CopyPlan.games(r.ext))) {
            if (!copyInUse(r, g)) add(r, out, g.equals(r.unfinished) ? Kind.UNFINISHED : Kind.UNUSED_COPIES, g, r.ext);
        }
        // Logs: all but the newest of each game (names sort by time: <title ID>-yyyyMMdd-HHmmss.log), each with its digest
        Map<String, List<File>> logs = new HashMap<>();
        for (File f : list(r.ext == null ? null : new File(r.ext, "logs"))) {
            String n = f.getName();
            if (!n.endsWith(".log") || n.indexOf('-') <= 0) continue;
            logs.computeIfAbsent(n.substring(0, n.indexOf('-')), x -> new ArrayList<>()).add(f);
        }
        for (List<File> l : logs.values()) {
            l.sort(null);
            for (File f : l.subList(0, l.size() - 1)) {
                add(r, out, Kind.OLD_LOGS, f, r.ext);
                add(r, out, Kind.OLD_LOGS, new File(f.getParentFile(), f.getName().replaceFirst("\\.log$", "") + DIGEST), r.ext);
            }
        }
        // The games' temporary folders (DM_TEMP: temp/<title ID>); never temp/<id>_cache* (the game's cache storage) or anything else there
        for (File t : list(r.ext == null ? null : new File(r.ext, "temp"))) if (t.getName().matches(TITLE) && t.isDirectory()) add(r, out, Kind.GAME_TEMP, t, r.ext);
        // A blocked rename can leave the only installed driver in .replaced-<name> (DriverZip.recover).
        File drivers = r.files == null ? null : new File(r.files, "gpu_drivers");
        for (File d : list(drivers)) {
            String n = d.getName();
            if (n.equals(DRIVER_INSTALLING)) add(r, out, Kind.UNFINISHED, d, r.files);
            else if (n.startsWith(DRIVER_REPLACED)) {
                File dir = new File(drivers, n.substring(DRIVER_REPLACED.length())), meta = new File(dir, "meta.json");
                if (Files.isDirectory(dir.toPath(), LinkOption.NOFOLLOW_LINKS)
                        && Files.isRegularFile(meta.toPath(), LinkOption.NOFOLLOW_LINKS) && meta.length() > 0) add(r, out, Kind.UNFINISHED, d, r.files);
            }
        }
        // The packer's unpacked tools: a stopped unpack (PackEngine: pack/<version>.tmp)
        for (File d : list(r.files == null ? null : new File(r.files, "pack"))) if (d.getName().endsWith(".tmp")) add(r, out, Kind.UNFINISHED, d, r.files);
        // The cache: update downloads (Updater: cache/updates/, not the one waiting for its install), driver downloads (DriverFetch: cache/driver-*.zip),
        // RAM saver files a stopped game left (the host's file-backed pools: cache/dm_fileback_*, unlinked at once while it runs)
        for (File f : list(r.cache == null ? null : new File(r.cache, "updates"))) if (keep == null || !same(f, keep.getPath())) add(r, out, Kind.DOWNLOADS, f, r.cache);
        for (File f : list(r.cache)) {
            String n = f.getName();
            if (n.startsWith("driver-") && n.endsWith(".zip")) add(r, out, Kind.DOWNLOADS, f, r.cache);
            else if (n.startsWith("dm_fileback_")) add(r, out, Kind.FILEBACK, f, r.cache);
        }
        return out;
    }

    /**
     * What "Remove game data" takes for one listed game: its pack when it is in the app's storage (with every shader library in it), its temporary folder, its logs and
     * its DLC links. Never its saves (the guard), never the game itself (Remove on its card takes a copy), never a pack another listed entry uses too.
     */
    public static List<Item> gameData(Roots r, Listed g, List<Listed> listed) {
        List<Item> out = new ArrayList<>();
        File packs = r.ext == null ? null : new File(r.ext, "packs");
        if (packs != null && g.packDir != null && within(g.packDir, packs)) {
            boolean shared = false;
            for (Listed o : listed) if (o != g && !o.gameDir.equals(g.gameDir) && same(new File(g.packDir), o.packDir)) shared = true;
            if (!shared) add(r, out, Kind.GAME_DATA, new File(g.packDir), r.ext);
        }
        if (r.ext != null) {
            add(r, out, Kind.GAME_DATA, new File(r.ext, "temp/" + g.titleId), r.ext);
            for (File f : list(new File(r.ext, "logs"))) if (f.getName().startsWith(g.titleId + "-")) add(r, out, Kind.GAME_DATA, f, r.ext);
        }
        if (r.files != null) add(r, out, Kind.GAME_DATA, new File(r.files, "aoc/" + g.titleId), r.files);
        return out;
    }

    // What a preparation writes into its job's folder (Job, PackService, Outputs), job.json last: until it is gone the rest can still be tied to the game
    private static final String[] JOB_FILES = {"split", "split.tmp", "lib", "xlate", "logs", "pack-process", "pack-process.new", "pack-process.bak", "job.json.tmp", "job.json"};

    /**
     * What a preparation of g left besides its pack, for "Remove game...": the app's private results and the packs of earlier versions under the game's title ID (none when another listed entry has that ID), and the
     * job's own files in jobs, the job folders whose job.json names this game and this game file (Ondevice.jobsOf). Not for a game that stays listed: it needs its registration.
     */
    public static List<Item> preparation(Roots r, Listed g, List<Listed> listed, List<File> jobs) {
        List<Item> out = new ArrayList<>();
        boolean only = g.titleId != null && g.titleId.matches(TITLE);
        for (Listed o : listed) if (!g.gameDir.equals(o.gameDir) && g.titleId != null && g.titleId.equalsIgnoreCase(o.titleId)) only = false;
        if (only) {
            for (String n : new String[] {"split.scan", "xlate", "shader-index", "gpu-leases", "glslc", "generated-profiles"}) named(r, out, r.noBackup, n, g.titleId);
            named(r, out, r.cache, "prepare", g.titleId);
            named(r, out, r.files, "auto-mode", g.titleId);
            for (File p : list(r.ext == null ? null : new File(r.ext, "packs"))) {   // of the versions before an update too: each has a pack of its own (packs/&lt;title ID&gt;-&lt;build&gt;)
                boolean used = same(p, g.packDir);   // (gameData's)
                for (Listed o : listed) used |= same(p, o.packDir);
                if (!used && (p.getName().equals(g.titleId) || p.getName().startsWith(g.titleId + "-"))) add(r, out, Kind.GAME_DATA, p, r.ext);
            }
            add(r, out, Kind.GAME_DATA, new File(r.ext, "readiness-" + g.titleId + ".txt"), r.ext);
        }
        for (File d : jobs) {
            r.jobs.add(d);
            if (refuseJob(r, d) != null) continue;
            long n = 0;
            for (String f : JOB_FILES) n += size(new File(d, f));
            out.add(new Item(Kind.GAME_DATA, d, d.getPath(), n));
        }
        return out;
    }

    /** root/folder/&lt;title ID&gt;, and with a build's key or an ending after it */
    private static void named(Roots r, List<Item> out, File root, String folder, String id) {
        for (File f : list(root == null ? null : new File(root, folder))) {
            String n = f.getName();
            if (n.equals(id) || n.startsWith(id + "-") || n.equals(id + ".mem")) add(r, out, Kind.GAME_DATA, f, root);
        }
    }

    /** null when the job's own files in d may go: d is reached by no link, and none of them is, holds or lies in a save */
    private static String refuseJob(Roots r, File d) {
        try {
            String c = canon(d);
            for (File f = d; ; f = f.getParentFile()) {
                if (Files.isSymbolicLink(f.toPath())) return "a link: " + f;
                if (f.getName().endsWith("-work")) break;
            }
            for (File s : r.saves) {
                String sc = canon(s);
                if (sc.equals(c) || inside(sc, c) || inside(c, sc)) return "holds a save: " + d;
            }
            return null;
        } catch (IOException e) { return "cannot resolve " + d; }
    }

    /** The job's own files, then its folder and the work folders above it (&lt;title ID&gt;-work/&lt;build&gt;) as far as nothing else is in them */
    private static void deleteJob(File d, Result res) throws IOException {
        for (String f : JOB_FILES) deleteTree(new File(d, f).toPath(), res);
        for (File f = d; f.delete() && !f.getName().endsWith("-work"); ) f = f.getParentFile();
    }

    // ---- Words ----

    public static long total(List<Item> l) { long n = 0; for (Item i : l) n += i.bytes; return n; }

    public static String bytes(long b) {
        if (b < 1024) return b + " B";
        if (b < 1L << 20) return String.format(Locale.ROOT, "%.0f KB", b / 1024.0);
        if (b < 1L << 30) return String.format(Locale.ROOT, "%.1f MB", b / (double) (1L << 20));
        return String.format(Locale.ROOT, "%.2f GB", b / (double) (1L << 30));
    }

    /** The items grouped by kind, in the kinds' order */
    public static Map<Kind, List<Item>> byKind(List<Item> l) {
        Map<Kind, List<Item>> m = new java.util.EnumMap<>(Kind.class);
        for (Item i : l) m.computeIfAbsent(i.kind, x -> new ArrayList<>()).add(i);
        return m;
    }

    /** Distinct files (an item listed twice is deleted once) */
    public static List<Item> distinct(List<Item> l) {
        Set<String> seen = new HashSet<>();
        List<Item> out = new ArrayList<>();
        for (Item i : l) if (seen.add(i.file.getAbsolutePath())) out.add(i);
        return out;
    }
}
