package dev.nxnative.android.library;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;

/**
 * A game's save backups and restores (the game card's Manage sheet: Back up saves, Restore saves…, Import save…). No Android classes: the JVM test
 * (app/src/jvmtest, run by app/tests/test_android_saves.py) runs it on the Mac, and checks its journal against the host's (plat_android.c).
 * <p>
 * <b>The save</b> is the folder the app gives the host as DM_SAVE (the app's saves/&lt;id&gt;, AppStorage; the old default beside the game until it is copied in,
 * SaveMigrate; or the folder picked in Folders). Other users have &lt;DM_SAVE&gt;_user_&lt;uid&gt;. For a game whose main imports both MountSaveData and
 * MountDeviceSaveData, all users share &lt;DM_SAVE&gt;_device (hle_fs.c h_fs_MountDeviceSave). The selected account and the shared device save go into the
 * same backup (main/ and device/) and are restored together.
 * <ul>
 * <li><b>Lock</b>: every backup, restore and recover holds &lt;save&gt;.lock (FileChannel.lock), which a game start takes too and keeps while its process lives
 *     (GameActivity), so a backup or restore never meets a running game of that save, and two never meet each other.</li>
 * <li><b>Back up</b> copies into &lt;Switch2&gt;/save-backups/&lt;id&gt;/.partial-&lt;name&gt;/ (main/, device/), checks the copy file by file against the save (path,
 *     size, SHA-256) and scans the save again (a save that changed during the copy fails), writes the manifest &lt;name&gt;.manifest.tsv beside it, and only then gives
 *     the folder its name &lt;yyyyMMdd-HHmmss&gt;. The save is only read. Nothing ever deletes a finished backup.</li>
 * <li><b>Restore</b> (or Import from a folder): the source is checked against its manifest (a damaged backup is refused); the current save, when it has anything, is
 *     backed up first as &lt;stamp&gt;-before-restore (verified as above; when that fails nothing else happens); each part of the source is copied into
 *     &lt;part&gt;.restore beside its target (the same filesystem) and checked. The synced &lt;save&gt;.restore-set names the pairs and guards stage 1, which deletes
 *     what the target has and the copy lacks. Once each part has its .pend2 the set goes. Stage 2 renames the copy's files over the target's (each rename atomic,
 *     as in plat_android.c plat_rename_swap). A stop before the set leaves the save untouched. After it, recovery finishes both parts before the save is used.</li>
 * <li><b>Journal rules</b>, the same as plat_swap_recover's: a legacy &lt;b&gt;.old comes back when b is missing and stays untouched when b is there; an empty marker is dropped
 *     and the next looked at; a marker naming anything but b's own b.new / b.re / b.restore is refused, and so is .pend1 whose folder is gone (stage 1 would empty
 *     b): b and the marker are then left as they are. Only an explicit clear can replace live files with an empty copy in stage 1.</li>
 * </ul>
 */
public final class SaveStore {
    public static final String MANIFEST = ".manifest.tsv", PARTIAL = ".partial-", BEFORE_RESTORE = "-before-restore", RESTORE_SUFFIX = ".restore", DEVICE_SUFFIX = "_device",
            SET_SUFFIX = ".restore-set", LOCK_SUFFIX = ".lock", COMMIT_SET = ".commit-set", COMMIT_MOVE = ".commit-move";
    public static final String MAIN = "main", DEVICE = "device";
    private static final String CLEAR_MARKER = "clear\t";
    /** b's siblings a marker may name (plat_android.c swap_marker_ok) */
    static final String[] SWAP_SOURCES = {".new", ".re", RESTORE_SUFFIX};
    /** The working folders beside a save (the host's transaction, the journal, the launcher's copy): never a source to restore from */
    private static final String[] SIBLINGS = {".new", ".re", ".work", ".old", RESTORE_SUFFIX};
    static final String HEAD = "# nxnative save backup 1";
    /** A .partial-* folder or a manifest without its folder this old is left over from a stopped backup */
    static final long STALE_MS = 24L * 3600 * 1000;

    private SaveStore() {}

    /** The device save beside a save (hle_fs.c: <DM_SAVE>_device) */
    public static File device(File save) { return new File(save.getPath() + DEVICE_SUFFIX); }

    /** The lock and device save belong to DM_SAVE even when the account save is another user's. A picked folder can itself have any name. */
    public static final class Target {
        public final File base, main;

        public Target(File base, File main) { this.base = base; this.main = main; }

        File part(String name) { return MAIN.equals(name) ? main : device(base); }

        @Override public String toString() { return main.toString(); }
    }

    /** The parts of a save: main, and the device save when it exists */
    public static Map<String, File> parts(File save) { return parts(new Target(save, save)); }

    public static Map<String, File> parts(Target save) {
        Map<String, File> m = new LinkedHashMap<>();
        m.put(MAIN, save.main);
        File dev = device(save.base);
        if (!Files.notExists(dev.toPath())) m.put(DEVICE, dev);
        return m;
    }

    // ---- The lock ----

    /**
     * &lt;save&gt;.lock, held: close() releases it (the process ending does too). One FileChannel per lock file and process, kept open for the process's life: a POSIX
     * record lock belongs to the process and goes when the process closes ANY descriptor of that file, so a second channel opened and closed beside a held lock (a check
     * that the save is in use) would drop it. Within the process the held set answers instead
     */
    public static final class Lock implements AutoCloseable {
        private final String key;
        private final FileLock lock;

        private Lock(String key, FileLock l) { this.key = key; lock = l; }

        @Override public void close() {
            synchronized (CHANNELS) {
                try { lock.release(); } catch (IOException e) { /* the process ending releases it */ }
                HELD.remove(key);
            }
        }
    }

    private static final Map<String, FileChannel> CHANNELS = new java.util.HashMap<>();
    private static final java.util.Set<String> HELD = new java.util.HashSet<>();

    public static File lockFile(File save) { return new File(save.getAbsoluteFile().getPath() + LOCK_SUFFIX); }

    /** Takes the save's lock; null when another process (a running game, a backup or restore) or this one holds it. Never closes a channel (see Lock) */
    public static Lock tryLock(File save) throws IOException {
        File f = lockFile(save);
        String key = canon(f);
        synchronized (CHANNELS) {
            if (HELD.contains(key)) return null;   // this process holds it: asking the channel again would only throw OverlappingFileLockException
            FileChannel c = CHANNELS.get(key);
            if (c == null || !c.isOpen()) {
                File p = f.getParentFile();
                if (p != null && !p.isDirectory() && !p.mkdirs()) throw new IOException("cannot create " + p);
                c = new RandomAccessFile(f, "rw").getChannel();
                CHANNELS.put(key, c);
            }
            FileLock l;
            try {
                l = c.tryLock();
            } catch (OverlappingFileLockException e) {
                return null;   // held through this channel already: the channel stays open
            }
            if (l == null) return null;   // another process holds it
            HELD.add(key);
            return new Lock(key, l);
        }
    }

    /** The lock, or IOException with a sentence when the save is in use */
    static Lock lock(File save) throws IOException {
        Lock l = tryLock(save);
        if (l == null) throw new IOException("the save " + save + " is in use: its game is running (stop it first) or a backup or restore of it is working");
        return l;
    }

    /** Whether the save is in use now (its game runs, or a backup or restore of it works): takes the lock and lets it go at once, through the process's one channel */
    public static boolean inUse(File save) {
        try (Lock l = tryLock(save)) {
            return l == null;
        } catch (IOException e) {
            return false;   // no lock file can be made: nothing holds one either
        }
    }

    // ---- Manifests: every file (SHA-256, size) and directory under a folder, by relative path ----

    public static final class Manifest {
        final TreeMap<String, String> entries = new TreeMap<>();   // relative path → "f <sha> <size>" or "d"
        public long bytes;
        public int files;
        String source = "";
        int layout = 2;   // 2: main/ and device/ inside; 1 (the first backups): the main save's files themselves

        /** null when the two hold the same paths, kinds, sizes and hashes; else the first difference, in a sentence */
        public String diff(Manifest o) { return diff(o, false); }

        /** ignoreCase: paths compared without case (shared storage is case-insensitive: a rename onto another case may keep the old name) */
        public String diff(Manifest o, boolean ignoreCase) {
            Map<String, String> a = keyed(ignoreCase), b = o.keyed(ignoreCase);
            for (Map.Entry<String, String> e : a.entrySet()) {
                String v = b.get(e.getKey());
                if (v == null) return e.getKey() + " is missing";
                if (!v.equals(e.getValue())) return e.getKey() + " differs";
            }
            for (String k : b.keySet()) if (!a.containsKey(k)) return k + " is extra";
            return null;
        }

        private Map<String, String> keyed(boolean ignoreCase) {
            if (!ignoreCase) return entries;
            Map<String, String> m = new TreeMap<>();
            for (Map.Entry<String, String> e : entries.entrySet()) m.put(e.getKey().toLowerCase(Locale.ROOT), e.getValue());
            return m;
        }

        /** The entries under prefix/ (prefix removed); the whole manifest for prefix "" */
        Manifest sub(String prefix) {
            Manifest m = new Manifest();
            String p = prefix.isEmpty() ? "" : prefix + "/";
            for (Map.Entry<String, String> e : entries.entrySet()) {
                if (!e.getKey().startsWith(p) || e.getKey().length() == p.length()) continue;
                m.entries.put(e.getKey().substring(p.length()), e.getValue());
                if (e.getValue().startsWith("f ")) { m.files++; m.bytes += Long.parseLong(e.getValue().substring(e.getValue().lastIndexOf(' ') + 1)); }
            }
            return m;
        }

        void add(String prefix, Manifest m) {
            entries.put(prefix, "d");
            for (Map.Entry<String, String> e : m.entries.entrySet()) entries.put(prefix + "/" + e.getKey(), e.getValue());
            files += m.files;
            bytes += m.bytes;
        }
    }

    public static Manifest scan(File root) throws IOException {
        Manifest m = new Manifest();
        if (!root.isDirectory()) throw new IOException(root + " is not a folder");
        scan(root, "", m);
        return m;
    }

    /** A save's parts as one manifest: main/… and device/… */
    public static Manifest scanParts(Map<String, File> parts) throws IOException {
        Manifest m = new Manifest();
        for (Map.Entry<String, File> e : parts.entrySet()) m.add(e.getKey(), Files.notExists(e.getValue().toPath()) ? new Manifest() : scan(e.getValue()));
        return m;
    }

    private static void scan(File dir, String rel, Manifest m) throws IOException {
        String[] names = dir.list();
        if (names == null) throw new IOException("cannot list " + dir);
        Arrays.sort(names);
        for (String n : names) {
            File f = new File(dir, n);
            String r = rel.isEmpty() ? n : rel + "/" + n;
            if (Files.isSymbolicLink(f.toPath())) throw new IOException(r + " is a link: a save folder holds files and folders only");
            if (Files.isDirectory(f.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                m.entries.put(r, "d");
                scan(f, r, m);
            } else if (Files.isRegularFile(f.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                long size = f.length();
                m.entries.put(r, "f " + sha256(f) + " " + size);
                m.bytes += size;
                m.files++;
            } else throw new IOException(r + " is neither a file nor a folder");
        }
    }

    public static String sha256(File f) throws IOException {
        MessageDigest h;
        try { h = MessageDigest.getInstance("SHA-256"); } catch (NoSuchAlgorithmException e) { throw new IOException(e); }
        try (InputStream in = new FileInputStream(f)) {
            byte[] b = new byte[1 << 16];
            int n;
            while ((n = in.read(b)) > 0) h.update(b, 0, n);
        }
        StringBuilder s = new StringBuilder();
        for (byte x : h.digest()) s.append(String.format(Locale.ROOT, "%02x", x & 0xff));
        return s.toString();
    }

    static void writeManifest(Manifest m, File to) throws IOException {
        StringBuilder s = new StringBuilder(HEAD + "\n");
        s.append("layout\t").append(m.layout).append('\n').append("source\t").append(m.source).append('\n').append("files\t").append(m.files).append('\n')
                .append("bytes\t").append(m.bytes).append('\n');
        for (Map.Entry<String, String> e : m.entries.entrySet()) s.append(e.getValue().replace(' ', '\t')).append('\t').append(e.getKey()).append('\n');
        writeSynced(to, s.toString().getBytes(StandardCharsets.UTF_8));
    }

    public static Manifest readManifest(File f) throws IOException {
        List<String> lines = Files.readAllLines(f.toPath(), StandardCharsets.UTF_8);
        if (lines.isEmpty() || !lines.get(0).equals(HEAD)) throw new IOException(f + " is not a save backup manifest");
        Manifest m = new Manifest();
        m.layout = 1;
        String files = null, bytes = null;
        for (String l : lines.subList(1, lines.size())) {
            String[] c = l.split("\t", -1);
            if (c[0].equals("source") && c.length == 2) m.source = c[1];
            else if (c[0].equals("files")) files = c.length == 2 ? c[1] : "";
            else if (c[0].equals("bytes")) bytes = c.length == 2 ? c[1] : "";
            else if (c[0].equals("layout") && c.length == 2) m.layout = Integer.parseInt(c[1]);
            else if (c[0].equals("f") && c.length == 4) { m.entries.put(c[3], "f " + c[1] + " " + c[2]); m.files++; m.bytes += Long.parseLong(c[2]); }
            else if (c[0].equals("d") && c.length == 2) m.entries.put(c[1], "d");
        }
        // First-layout backups did not have totals.
        if (files != null && !files.equals(Integer.toString(m.files)) || bytes != null && !bytes.equals(Long.toString(m.bytes)))
            throw new IOException("incomplete manifest " + f);
        return m;
    }

    // ---- Backups ----

    public static final class Backup {
        public final File dir;
        public final String name, source;
        public final long bytes;
        public final int files;
        public final boolean device;

        Backup(File dir, Manifest m) {
            this.dir = dir;
            name = dir.getName();
            source = m.source;
            bytes = m.bytes;
            files = m.files;
            device = m.layout >= 2 && m.entries.containsKey(DEVICE);
        }

        boolean beforeRestore() { return name.contains(BEFORE_RESTORE); }
    }

    /** The backups in a game's backups folder, newest first (their names start with the time; a folder without its manifest, or one still being made, is not one) */
    public static List<Backup> list(File backups) {
        List<Backup> out = new ArrayList<>();
        File[] l = backups.listFiles(f -> f.isDirectory() && !f.getName().startsWith("."));
        if (l == null) return out;
        Arrays.sort(l, (a, b) -> b.getName().compareTo(a.getName()));
        for (File d : l) {
            try { out.add(new Backup(d, readManifest(new File(backups, d.getName() + MANIFEST)))); } catch (IOException | RuntimeException e) { /* not a backup */ }
        }
        return out;
    }

    /** A name not taken in the backups folder: name, else name-2, name-3, … */
    static String freeName(File backups, String name) {
        String n = name;
        for (int k = 2; new File(backups, n).exists() || new File(backups, n + MANIFEST).exists() || new File(backups, PARTIAL + n).exists(); k++) n = name + "-" + k;
        return n;
    }

    /** A picked save can also start with .partial-. Require the name and layout written by backupLocked. */
    private static boolean partialBackup(File f) {
        String n = f.getName();
        if (!n.startsWith(PARTIAL) || !n.substring(PARTIAL.length()).matches("[0-9]{8}-[0-9]{6}(-before-restore|-before-update(-user-[0-9a-fA-F]{8})?)?(-[0-9]+)?")
                || Files.isSymbolicLink(f.toPath()) || lockFile(f).exists()) return false;
        File[] parts = f.listFiles();
        if (parts == null) return false;
        for (File p : parts)
            if (!(MAIN.equals(p.getName()) || DEVICE.equals(p.getName())) || !p.isDirectory() || Files.isSymbolicLink(p.toPath())) return false;
        return true;
    }

    /**
     * What a stopped backup left in the backups folder, older than STALE_MS: a partial backup that matches its manifest gets its name (the backup finished but for the
     * rename), and one that cannot be read or renamed now stays, with its manifest; other partial backups, and manifests (and their .tmp) without their folder, go. Never a finished backup (a folder with its manifest). Called under the
     * save's lock, so no backup of that save is being made; returns what was renamed or removed
     */
    static List<File> cleanStale(File backups, long now) {
        List<File> gone = new ArrayList<>(), keep = new ArrayList<>();
        File[] l = backups.listFiles();
        if (l == null) return gone;
        // a .partial-<name> whose manifest is beside it was checked and stopped before its rename: it matches its manifest, so it gets its name (a finished backup)
        for (File f : l) {
            String n = f.getName();
            if (!partialBackup(f) || now - f.lastModified() < STALE_MS) continue;
            String name = n.substring(PARTIAL.length());
            File mf = new File(backups, name + MANIFEST), dir = new File(backups, name);
            try {
                if (Files.notExists(mf.toPath()) || dir.exists() || readManifest(mf).diff(scan(f)) != null) continue;
                if (f.renameTo(dir)) { gone.add(f); continue; }
            } catch (IOException | RuntimeException e) {
                // cannot be read now: it may be a finished backup
            }
            keep.add(f);
            keep.add(mf);
        }
        l = backups.listFiles();
        if (l == null) return gone;
        for (File f : l) {
            String n = f.getName();
            if (keep.contains(f) || now - f.lastModified() < STALE_MS) continue;
            boolean partial = partialBackup(f);
            boolean orphan = f.isFile() && (n.endsWith(MANIFEST) && Files.notExists(new File(backups, n.substring(0, n.length() - MANIFEST.length())).toPath())
                    || n.endsWith(MANIFEST + ".tmp"));
            if (partial || orphan) { deleteTree(f); gone.add(f); }
        }
        return gone;
    }

    /** Copies the save (main and device) into backups/<name> (or name-2…), verified; the save is only read (after recover). Takes the save's lock */
    public static Backup backup(File save, File backups, String name) throws IOException {
        return backup(new Target(save, save), backups, name);
    }

    public static Backup backup(Target save, File backups, String name) throws IOException {
        try (Lock l = lock(save.base)) {
            recoverAll(save.base);
            return backupLocked(save, backups, name, null);
        }
    }

    public static Backup backupLocked(Target save, File backups, String name, Source replacing) throws IOException {
        Map<String, File> parts = parts(save);
        if (!save.main.isDirectory() && !parts.containsKey(DEVICE)) throw new IOException("there is no save folder at " + save);
        if (Files.notExists(save.main.toPath())) parts.remove(MAIN);
        // Only an undo needs an explicit empty part for a folder this restore will add.
        if (replacing != null) for (String p : replacing.parts.keySet()) parts.putIfAbsent(p, save.part(p));
        if (!backups.isDirectory() && !backups.mkdirs()) throw new IOException("cannot create " + backups);
        for (File p : parts.values()) if (inside(backups, p) || inside(p, backups)) throw new IOException("the backups folder " + backups + " and the save folder " + p + " overlap");
        String n = freeName(backups, name);
        File tmp = new File(backups, PARTIAL + n), dir = new File(backups, n);
        Manifest want = scanParts(parts);
        want.source = save.main.getAbsolutePath();
        try {
            if (!tmp.mkdirs()) throw new IOException("cannot create " + tmp);
            for (Map.Entry<String, File> e : parts.entrySet()) {
                File to = new File(tmp, e.getKey());
                if (replacing != null && Files.notExists(e.getValue().toPath(), LinkOption.NOFOLLOW_LINKS)) {
                    if (!to.mkdir()) throw new IOException("cannot create " + to);
                } else copyTree(e.getValue(), to);
            }
            String d = want.diff(scan(tmp));
            if (d != null) throw new IOException("the copy does not match the save (" + d + ")");
            Manifest again = scanParts(parts);
            String changed = want.diff(again);
            if (changed != null) throw new IOException("the save changed while it was copied (" + changed + "): is the game running?");
            writeManifest(want, new File(backups, n + MANIFEST));
            if (!tmp.renameTo(dir)) { new File(backups, n + MANIFEST).delete(); throw new IOException("cannot name the backup " + dir); }
            dirSync(dir);
            cleanStale(backups, System.currentTimeMillis());   // keep even an unfinished older copy until this one is complete
        } finally {
            if (tmp.exists()) deleteTree(tmp);   // a partial copy (never a finished backup: it has its own name by now)
        }
        return new Backup(dir, want);
    }

    /** A source's parts and their manifest: a backup's own (its files checked against it: a damaged backup is refused), else a folder to import (with a <folder>_device beside it, if any) */
    static final class Source {
        final Map<String, File> parts = new LinkedHashMap<>();
        Manifest manifest;   // main/…, device/…
    }

    public static final class EmptySave extends IOException {
        private static final long serialVersionUID = 1L;
        EmptySave() { super("there are no save files to import"); }
    }

    static Source source(File from) throws IOException {
        Source s = new Source();
        File mf = new File(from.getParentFile(), from.getName() + MANIFEST);
        if (mf.isFile()) {
            Manifest want = readManifest(mf);
            String d = want.diff(scan(from));
            if (d != null) throw new IOException("the backup " + from + " does not match its manifest (" + d + "): it is damaged, so it is not restored");
            if (want.layout >= 2) {
                for (String p : new String[] {MAIN, DEVICE}) if (want.entries.containsKey(p)) s.parts.put(p, new File(from, p));
                s.manifest = want;
            } else {   // a first-layout backup: the main save's files themselves
                s.parts.put(MAIN, from);
                s.manifest = new Manifest();
                s.manifest.add(MAIN, want);
            }
        } else {
            s.parts.put(MAIN, from);
            if (device(from).isDirectory()) s.parts.put(DEVICE, device(from));
            s.manifest = scanParts(s.parts);
        }
        // A part can be intentionally empty. The whole restore cannot be.
        for (String p : s.parts.keySet()) {
            String prefix = p + "/";
            for (Map.Entry<String, String> e : s.manifest.entries.entrySet())
                if (e.getKey().startsWith(prefix) && e.getValue().startsWith("f ")) return s;
        }
        throw new EmptySave();
    }

    /** What restore did: the automatic backup of the save it replaced (null when the save was empty), the parts restored, and the save now */
    public static final class Restored {
        public Backup before;
        public List<String> parts = new ArrayList<>();
        public Manifest now;
    }

    /** Why a folder may not be restored from into this save (it is the save, inside it, holds it, or is one of the working folders beside it); null when it may */
    public static String refuseSource(File from, File save) { return refuseSource(from, new Target(save, save)); }

    public static String refuseSource(File from, Target save) {
        for (File t : new File[] {save.main, device(save.base)}) {
            if (inside(from, t) || inside(t, from)) return "the folder to restore from (" + from + ") and the save folder (" + t + ") overlap";
            for (String x : SIBLINGS) if (same(from, new File(t.getPath() + x))) return from + " is a working folder of the save (" + x + "), not a save to restore";
        }
        return null;
    }

    /** How the one error of a restore begins after which the save is not as it was */
    public static final String UNVERIFIED = "The replacement was installed but could not be verified.";

    /**
     * Replaces the save (main, and device when the source has one) with a backup's (or a folder's: Import), after an automatic backup of the current save
     * (backups/<stamp>-before-restore). Verified at each step; see the class comment for the journal. Takes the save's lock: refused while its game runs
     */
    public static Restored restore(File from, File save, File backups, String stamp) throws IOException {
        return restore(from, new Target(save, save), backups, stamp);
    }

    public static Restored restore(File from, Target save, File backups, String stamp) throws IOException {
        if (!save.main.equals(save.base) && !userPart(save.base, save.main)) throw new IOException("not a user save of " + save.base);
        String why = refuseSource(from, save);
        if (why != null) throw new IOException(why);
        try (Lock l = lock(save.base)) {
            recoverAll(save.base);
            Source src = source(from);
            // A second user's account-only backup (including earlier versions') leaves the shared device save alone.
            if (save.main.equals(save.base) && !src.parts.containsKey(DEVICE) && hasFiles(device(save.base)))
                throw new IOException(from + " has no device save, but " + device(save.base) + " has one: restoring only the main save would pair it with another device save, so it is not "
                        + "restored. A backup made by this app holds both");
            Restored r = new Restored();
            boolean any = false;
            for (File p : parts(save).values()) { String[] c = p.list(); if (c == null ? !Files.notExists(p.toPath()) : c.length > 0) any = true; }
            if (any) r.before = backupLocked(save, backups, stamp + BEFORE_RESTORE, src);
            Map<File, File> pairs = new LinkedHashMap<>();   // target → its copy
            boolean clear = false;
            try {
                for (Map.Entry<String, File> e : src.parts.entrySet()) {
                    File target = save.part(e.getKey());
                    File a = new File(target.getAbsoluteFile().getParentFile(), target.getName() + RESTORE_SUFFIX);
                    if (a.exists()) deleteTree(a);   // left by a restore stopped before its set file: nothing names it (recover ran)
                    if (a.exists()) throw new IOException("cannot clear " + a);
                    copyTree(e.getValue(), a);
                    pairs.put(target, a);
                    Manifest part = src.manifest.sub(e.getKey());
                    String d = part.diff(scan(a));
                    if (d != null) throw new IOException("the copy beside the save does not match the backup (" + d + "): the save was not changed");
                    if (part.files == 0) clear = true;
                    if (!target.isDirectory() && !target.mkdirs()) throw new IOException("cannot create " + target);
                    r.parts.add(e.getKey());
                }
            } catch (IOException | RuntimeException e) {
                for (File a : pairs.values()) deleteTree(a);
                throw e;
            }
            // Count the rows so a complete main-only set is unambiguous even beside an abandoned _device.restore.
            // Earlier launchers skip the count, but refuse a clear row before touching either part. Their .pend1 recovery would keep old files.
            StringBuilder set = new StringBuilder(clear ? "clear\t" : "").append(pairs.size()).append('\n');
            for (Map.Entry<File, File> e : pairs.entrySet()) set.append(e.getKey().getAbsolutePath()).append('\t').append(e.getValue().getAbsolutePath()).append('\n');
            File journal = setFile(src.parts.containsKey(DEVICE) ? save.base : save.main);   // keep an account-only set beside its account
            writeSynced(journal, set.toString().getBytes(StandardCharsets.UTF_8));
            prepareMoves(journal, pairs);
            for (Map.Entry<File, File> e : pairs.entrySet()) { apply(e.getValue(), e.getKey(), false); deleteTree(e.getValue()); }
            Map<String, File> now = new LinkedHashMap<>();
            for (String p : r.parts) now.put(p, save.part(p));
            String failed = UNVERIFIED + (r.before == null ? "" : " Previous save: " + r.before.dir);
            try { r.now = scanParts(now); }
            catch (IOException e) { throw new IOException(failed + " (" + e.getMessage() + ")", e); }
            Manifest want = new Manifest();
            for (String p : r.parts) want.add(p, src.manifest.sub(p));
            String d = want.diff(r.now, true);
            if (d != null) throw new IOException(failed + " (" + d + ")");
            return r;
        }
    }

    // ---- The roll-forward journal (plat_android.c plat_rename_swap / plat_swap_recover, in Java) ----

    static File marker(File b, int k) { return new File(b.getPath() + ".pend" + k); }

    static File setFile(File save) { return new File(save.getPath() + SET_SUFFIX); }

    /**
     * While the set is there no file has moved out of a copy, so an empty copy really means clear this part. Finish stage 1 under the set, before handing off
     * to the ordinary .pend2 markers. With just a .pend1 an empty copy can also be what an older recovery left after moving every file (recoverPart).
     */
    private static void prepareMoves(File set, Map<File, File> pairs) throws IOException {
        for (File a : pairs.values()) if (!a.isDirectory() || Files.isSymbolicLink(a.toPath())) throw new IOException("missing restore folder " + a);
        dirSync(set);   // a previous sync of the record may have failed
        for (Map.Entry<File, File> e : pairs.entrySet()) {
            File b = e.getKey(), a = e.getValue();
            if (names(marker(b, 2), a, b)) continue;
            if (!b.isDirectory() && !b.mkdirs()) throw new IOException("cannot create " + b);
            stage1(a, b, true);
            writeSynced(marker(b, 2), a.getAbsolutePath().getBytes(StandardCharsets.UTF_8));
        }
        if (!set.delete()) throw new IOException("cannot remove " + set);
        dirSync(set);
    }

    /** A swap or restore can leave the live folder empty until recovery, even missing with the host's old rename scheme */
    public static boolean pending(File save) {
        for (File b : new File[] {save, device(save)}) if (marker(b, 1).exists() || marker(b, 2).exists() || !b.exists() && new File(b.getPath() + ".old").exists()) return true;
        return setFile(save).exists() || !Files.notExists(new File(save.getPath() + COMMIT_SET).toPath(), LinkOption.NOFOLLOW_LINKS)
                || !Files.notExists(new File(save.getPath() + COMMIT_MOVE).toPath(), LinkOption.NOFOLLOW_LINKS);
    }

    public static boolean pending(Target save) { return pending(save.base) || !save.main.equals(save.base) && pending(save.main); }

    /** b gets a's content: a must be complete. a is removed afterwards. The caller holds the save's lock */
    static void swap(File a, File b) throws IOException {
        writeSynced(marker(b, 1), a.getAbsolutePath().getBytes(StandardCharsets.UTF_8));   // from here on the swap is rolled forward, also after a crash
        apply(a, b, true);
        deleteTree(a);
    }

    /**
     * Stage 2 runs only with .pend1 gone from the storage (plat_android.c swap_apply): a .pend1 left beside a stage 2 that has emptied a would run stage 1 against the empty
     * a at the next recovery and delete everything in b. So .pend2 is written, .pend1 deleted and the folder synced, then stage 2; recovering from .pend2, a .pend1 beside
     * it (a stop between the two) goes first
     */
    private static void apply(File a, File b, boolean stage1) throws IOException {
        if (stage1) {
            dirSync(b);
            stage1(a, b, true);
            writeSynced(marker(b, 2), a.getAbsolutePath().getBytes(StandardCharsets.UTF_8));
        }
        if (!marker(b, 1).delete() && !Files.notExists(marker(b, 1).toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("cannot remove " + marker(b, 1));
        dirSync(b);
        stage2(a, b, true);
        if (!marker(b, 2).delete()) throw new IOException("cannot remove " + marker(b, 2));
        dirSync(b);
    }

    /** Whether a marker of b may name a: one of b's own siblings b.new / b.re / b.restore (plat_android.c swap_marker_ok) */
    static boolean markerOk(File a, File b) {
        boolean name = false;
        for (String x : SWAP_SOURCES) if (a.getName().equals(b.getName() + x)) name = true;
        File pa = a.getAbsoluteFile().getParentFile(), pb = b.getAbsoluteFile().getParentFile();
        return name && pa != null && pb != null && same(pa, pb);
    }

    /** Finishes what a stop left of a swap into the save (both parts) and of a restore (its set file). Takes the save's lock. True when there was something */
    static boolean recover(File save) throws IOException {
        try (Lock l = lock(save)) {
            return recoverAll(save);
        }
    }

    /** Users.saveDir and hle_account.c: only a sibling with this game's full name and a 32-digit Uid */
    private static boolean userPart(File save, File part) {
        String prefix = save.getName() + "_user_", name = part.getName();
        return name.startsWith(prefix) && name.substring(prefix.length()).matches("[0-9a-f]{32}")
                && same(save.getAbsoluteFile().getParentFile(), part.getAbsoluteFile().getParentFile()) && !Files.isSymbolicLink(part.toPath());
    }

    /** Includes a user's save whose folder is missing during recovery. Ignore working folders and other titles with similar names. */
    public static List<File> users(File save) throws IOException { return users(save, false); }
    public static List<File> users(File save, boolean forUpdate) throws IOException {
        List<File> out = new ArrayList<>();
        File dir = save.getAbsoluteFile().getParentFile();
        String[] names = dir.list();
        if (names == null) {
            if (Files.notExists(dir.toPath())) return out;
            throw new IOException("cannot list " + dir);
        }
        String prefix = save.getName() + "_user_";
        int end = prefix.length() + 32;
        for (String n : names) {
            if (n.length() < end || !n.regionMatches(forUpdate, 0, prefix, 0, prefix.length())) continue;
            if (forUpdate) {
                n = prefix + n.substring(prefix.length()).toLowerCase(java.util.Locale.ROOT);
                if (Files.notExists(new File(dir, n).toPath(), LinkOption.NOFOLLOW_LINKS)) continue;
            }
            String tail = n.substring(end);
            if (tail.startsWith(DEVICE_SUFFIX + ".")) tail = tail.substring(DEVICE_SUFFIX.length());   // older per-user device journal
            if (!(tail.isEmpty() || forUpdate && tail.equals(DEVICE_SUFFIX) || tail.equals(SET_SUFFIX) || tail.equals(".pend1") || tail.equals(".pend2") || tail.equals(".old"))) continue;
            File u = new File(dir, n.substring(0, end));
            if (forUpdate && Files.isSymbolicLink(new File(dir, n).toPath())) throw new IOException("link in save " + n);
            if (!forUpdate && tail.isEmpty() && !u.isDirectory()) continue;
            if (userPart(save, u) && !out.contains(u)) out.add(u);
        }
        return out;
    }

    /** A game start, backup or restore holds the game's lock. Finish each account even after the set went, before another backup or migration can read it. */
    public static boolean recoverAll(File save) throws IOException {
        boolean did = recoverLocked(save);
        for (File u : users(save)) if (pending(u)) {
            try (Lock l = lock(u)) { did |= recoverLocked(u); }   // older launchers also wrote sets beside the user, with their own _device
        }
        return did;
    }

    /** hle_fs.c recover_commit_set. The one record changes name before any file leaves a copy. Never repeat stage 1 after that. */
    private static boolean recoverCommit(File save) throws IOException {
        File set = new File(save.getPath() + COMMIT_SET), move = new File(save.getPath() + COMMIT_MOVE);
        boolean start = !Files.notExists(set.toPath(), LinkOption.NOFOLLOW_LINKS), moving = !Files.notExists(move.toPath(), LinkOption.NOFOLLOW_LINKS);
        if (!start && !moving) return false;
        File record = start ? set : move;
        if (start && moving || !Files.isRegularFile(record.toPath(), LinkOption.NOFOLLOW_LINKS) || record.length() >= 16 + 40 * 512)
            throw new IOException("invalid save commit " + record);
        String[] rows = new String(Files.readAllBytes(record.toPath()), StandardCharsets.UTF_8).split("\n", -1);
        int n = rows.length - 2;
        if (n < 2 || n > 512 || !rows[n + 1].isEmpty() || !rows[0].equals("commit\t" + n)) throw new IOException("invalid save commit " + record);
        Map<File, File> pairs = new LinkedHashMap<>();
        for (int i = 1; i <= n; i++) {
            String s = rows[i];
            if (!s.equals(MAIN) && !s.equals(DEVICE_SUFFIX) && !s.matches("_user_[0-9a-f]{32}")) throw new IOException("invalid save part in " + record);
            File b = s.equals(MAIN) ? save : new File(save.getPath() + s), a = new File(b.getPath() + ".new");
            if (pairs.put(b, a) != null || !Files.isDirectory(b.toPath(), LinkOption.NOFOLLOW_LINKS) || !Files.isDirectory(a.toPath(), LinkOption.NOFOLLOW_LINKS)
                    || marker(b, 1).exists() || marker(b, 2).exists()) throw new IOException("cannot finish " + record + " for " + b);
        }
        dirSync(record);
        if (start) {
            for (Map.Entry<File, File> e : pairs.entrySet()) stage1(e.getValue(), e.getKey(), true);
            if (!set.renameTo(move)) throw new IOException("cannot move " + set);
            dirSync(move);
        }
        for (Map.Entry<File, File> e : pairs.entrySet()) stage2(e.getValue(), e.getKey(), true);
        if (!move.delete()) throw new IOException("cannot remove " + move);
        dirSync(move);
        for (File a : pairs.values()) a.delete();
        return true;
    }

    /** recover, the caller holding the save's lock (a game start keeps it while the game runs) */
    public static boolean recoverLocked(File save) throws IOException {
        boolean did = recoverCommit(save);
        File set = setFile(save);
        if (!Files.notExists(set.toPath())) {
            byte[] raw = Files.readAllBytes(set.toPath());
            // 1.3.4 and earlier wrote it in place: one cut off in the middle is from before anything was changed, so the save stays as it is, with none of its parts restored
            boolean whole = raw.length > 0 && raw[raw.length - 1] == '\n';
            String[] rows = whole ? new String(raw, StandardCharsets.UTF_8).split("\n") : new String[0];
            Map<File, File> pairs = new LinkedHashMap<>();
            boolean account = false, shared = false;
            int count = rows.length - 1;
            boolean counted = rows.length > 0 && (rows[0].equals(Integer.toString(count)) || rows[0].equals("clear\t" + count));
            for (int i = counted ? 1 : 0; i < rows.length; i++) {
                String line = rows[i];
                String[] c = line.split("\t");
                if (c.length != 2) throw new IOException("invalid restore set " + set);
                File b = new File(c[0]), a = new File(c[1]);
                // One account and the game's device save. Older launchers refuse a set naming another user and leave it for this version.
                boolean dev = same(b, device(save));
                boolean user = counted && count == 2 && userPart(save, b);
                boolean allowed = dev ? !shared : !account && (same(b, save) || user);
                if (!allowed || !a.getName().equals(b.getName() + RESTORE_SUFFIX) || !markerOk(a, b))
                    throw new IOException(set + " names " + line.replace('\t', ' ') + ", not this save's parts: the save is left as it is; move that file away to use the save");
                if (dev) shared = true; else account = true;
                // A single uncounted row can also be a 1.3.4 pair cut off right after its first line.
                if (rows.length == 1 && same(b, save) && (hasFiles(device(save)) || new File(device(save).getPath() + RESTORE_SUFFIX).exists())) break;
                pairs.put(b, a);
            }
            prepareMoves(set, pairs);   // an older set may already have some .pend1 files, removed by apply before stage 2
            did = true;
        }
        for (File b : new File[] {save, device(save)}) did |= recoverPart(b);
        return did;
    }

    /** Whether marker m names a, a valid marker of b */
    private static boolean names(File m, File a, File b) {
        try {
            if (!m.isFile()) return false;
            File x = new File(new String(Files.readAllBytes(m.toPath()), StandardCharsets.UTF_8).trim());
            return markerOk(x, b) && same(x, a);
        } catch (IOException e) {
            return false;
        }
    }

    /** Whether a folder holds a file anywhere below it (folders alone do not count: stage 2 leaves a as empty folders). One that cannot be read counts as holding one */
    public static boolean hasFiles(File d) {
        String[] l = d.list();
        if (l == null) return !Files.notExists(d.toPath());
        for (String n : l) {
            File f = new File(d, n);
            if (!Files.isDirectory(f.toPath(), LinkOption.NOFOLLOW_LINKS) || hasFiles(f)) return true;
        }
        return false;
    }

    // An old .pend1 may name an emptied copy. A failed listing permits neither answer.
    private static boolean checkedFiles(File d) throws IOException {
        try (java.util.stream.Stream<java.nio.file.Path> files = Files.find(d.toPath(), Integer.MAX_VALUE, (p, attrs) -> !attrs.isDirectory())) {
            return files.findAny().isPresent();
        } catch (java.io.UncheckedIOException e) { throw e.getCause(); }
    }

    /** The folder holding f synced (Linux: a directory opens for reading and syncs), so a marker's delete is on the storage before the stage it guards */
    static void dirSync(File f) throws IOException {
        File d = f.getAbsoluteFile().getParentFile();
        if (d != null) syncFolder.sync(d);
    }

    public interface FolderSync { void sync(File dir) throws IOException; }
    public static FolderSync syncFolder = d -> {   // NxApp checks errno on Android
        try (FileChannel c = FileChannel.open(d.toPath(), java.nio.file.StandardOpenOption.READ)) { c.force(true); }
    };

    private static boolean recoverPart(File b) throws IOException {
        boolean did = false;
        File old = new File(b.getPath() + ".old");   // the host's earlier three-directory-rename scheme (b -> b.old, a -> b), as plat_swap_recover handles it
        // With b there too it stays: beside a folder the player picked, <folder>.old can be the player's own backup
        if (Files.exists(old.toPath(), LinkOption.NOFOLLOW_LINKS) && !Files.exists(b.toPath(), LinkOption.NOFOLLOW_LINKS)) {
            if (!old.renameTo(b)) throw new IOException("cannot move " + old + " back to " + b);
            did = true;
        }
        for (int k = 2; k >= 1; k--) {
            File m = marker(b, k);
            if (Files.notExists(m.toPath())) continue;
            String record = new String(Files.readAllBytes(m.toPath()), StandardCharsets.UTF_8);
            if (record.indexOf('\0') >= 0) throw new IOException("invalid record in " + m);
            boolean clear = record.startsWith(CLEAR_MARKER);
            String a = clear ? record.substring(CLEAR_MARKER.length()) : record.trim();
            if (!clear && a.isEmpty()) { m.delete(); did = true; continue; }   // written but empty: that stage had not started; the other marker may hold the swap
            File af = new File(a);
            if (!markerOk(af, b)) throw new IOException(m + " names " + a + ", not " + b.getName() + ".new / .re / .restore: the save is left as it is; move that marker away to use the save");
            // stage 1 deletes from b whatever a lacks: with a gone it would empty b, so it is never run then
            if ((k == 1 || clear) && !Files.isDirectory(af.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException(m + " names " + a + ", which is gone: the save is left as it is; move that marker away to use the save");
            if (clear && (a.endsWith("/") || a.endsWith(RESTORE_SUFFIX) || checkedFiles(af))) throw new IOException("invalid clear in " + m);
            if (k == 1 && !clear && !checkedFiles(af) && !Files.notExists(b.toPath()) && checkedFiles(b)) {   // a .pend1 left by an older recovery after its stage 2 emptied a: the swap was done, b is the new version
                if (!m.delete()) throw new IOException("cannot remove " + m);
                dirSync(b);
                deleteTree(af);
                return true;
            }
            if (!b.isDirectory() && !b.mkdirs()) throw new IOException("cannot create " + b);
            apply(af, b, k == 1);
            if (af.exists()) deleteTree(af);
            return true;
        }
        return did;
    }

    private static void stage1(File a, File b, boolean commit) throws IOException {   // remove from b what a does not have
        String[] names = b.list();
        if (names == null) throw new IOException("cannot list " + b);
        for (String n : names) {
            File pa = new File(a, n), pb = new File(b, n);
            boolean da = Files.isDirectory(pa.toPath(), LinkOption.NOFOLLOW_LINKS), db = Files.isDirectory(pb.toPath(), LinkOption.NOFOLLOW_LINKS);
            boolean gone = Files.notExists(pa.toPath(), LinkOption.NOFOLLOW_LINKS);
            if (!gone && !Files.exists(pa.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("cannot read " + pa);
            if (gone || da != db) {
                deleteTree(pb);
                if (!Files.notExists(pb.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("cannot remove " + pb);
            } else if (db) stage1(pa, pb, commit);
        }
        if (commit) dirSync(new File(b, "x"));
    }

    private static void stage2(File a, File b, boolean commit) throws IOException {   // move a's files over b's
        String[] names = a.list();
        if (names == null) {
            if (Files.notExists(a.toPath())) return;   // all of it was moved before the stop
            throw new IOException("cannot list " + a);
        }
        for (String n : names) {
            File pa = new File(a, n), pb = new File(b, n);
            if (Files.isDirectory(pa.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                if (!Files.isDirectory(pb.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                    if (!pb.mkdir()) throw new IOException("cannot create " + pb);
                    dirSync(pb);   // persist its name before moving the only copy
                }
                stage2(pa, pb, commit);
                pa.delete();
            } else if (!pa.renameTo(pb)) throw new IOException("cannot move " + pa + " to " + pb);
        }
        if (commit) dirSync(new File(b, "x"));
    }

    // ---- Files ----

    /** Copies a folder (files and folders only; no attributes: shared storage keeps none), each file and folder synced */
    static void copyTree(File from, File to) throws IOException {
        if (Files.isSymbolicLink(from.toPath())) throw new IOException(from + " is a link");
        if (from.isDirectory()) {
            if (!to.isDirectory() && !to.mkdirs()) throw new IOException("cannot create " + to);
            String[] l = from.list();
            if (l == null) throw new IOException("cannot list " + from);
            for (String n : l) copyTree(new File(from, n), new File(to, n));
            dirSync(new File(to, "x"));   // to itself
            return;
        }
        try (InputStream in = new FileInputStream(from); FileOutputStream out = new FileOutputStream(to)) {
            byte[] b = new byte[1 << 16];
            int n;
            while ((n = in.read(b)) > 0) out.write(b, 0, n);
            out.getFD().sync();
        }
    }

    /** copyTree into a folder that holds nothing, which gets the copy whole or not at all */
    public static void copyWhole(File from, File to) throws IOException {
        File part = new File(to.getAbsoluteFile().getParentFile(), "." + to.getName() + ".copy");
        deleteTree(part);
        copyTree(from, part);
        if (to.exists() && !to.delete() || !part.renameTo(to)) throw new IOException("cannot move " + part + " to " + to);
        dirSync(to);
    }

    /** Writes a file whole or not at all: a stop or a full disk leaves no half of a marker, which every later start would refuse */
    static void writeSynced(File f, byte[] data) throws IOException {
        File tmp = new File(f.getPath() + ".tmp");
        try {
            try (FileOutputStream out = new FileOutputStream(tmp)) {
                out.write(data);
                out.getFD().sync();
            }
            if (!tmp.renameTo(f)) throw new IOException("cannot write " + f);
        } catch (IOException e) {
            tmp.delete();
            throw e;
        }
        dirSync(f);
    }

    public static void deleteTree(File f) {
        if (Files.isDirectory(f.toPath(), LinkOption.NOFOLLOW_LINKS)) {
            File[] l = f.listFiles();
            if (l != null) for (File x : l) deleteTree(x);
        }
        f.delete();
    }

    /** The canonical path (links and /sdcard vs /storage/emulated/0 resolved), else the absolute one */
    public static String canon(File f) {
        try { return f.getCanonicalPath(); } catch (IOException e) { return f.getAbsolutePath(); }
    }

    public static boolean same(File a, File b) { return canon(a).equals(canon(b)); }

    /** Whether f is dir or inside it, by canonical paths */
    public static boolean inside(File f, File dir) {
        String fp = canon(f) + "/", dp = canon(dir) + "/";
        return fp.startsWith(dp);
    }

    /** "1.2 MB" */
    public static String size(long b) {
        if (b < 1024) return b + " bytes";
        if (b < 1 << 20) return String.format(Locale.ROOT, "%.1f KB", b / 1024.0);
        if (b < 1L << 30) return String.format(Locale.ROOT, "%.1f MB", b / 1048576.0);
        return String.format(Locale.ROOT, "%.2f GB", b / 1073741824.0);
    }

    /** "2026-11-03 14:05:09" from a backup's name (yyyyMMdd-HHmmss…), else the name */
    public static String when(String name) {
        if (!name.matches("\\d{8}-\\d{6}.*")) return name;
        String d = name.substring(0, 4) + "-" + name.substring(4, 6) + "-" + name.substring(6, 8) + " " + name.substring(9, 11) + ":" + name.substring(11, 13) + ":" + name.substring(13, 15);
        return d + (name.contains(BEFORE_RESTORE) ? " (automatic, before a restore)" : "");
    }
}
