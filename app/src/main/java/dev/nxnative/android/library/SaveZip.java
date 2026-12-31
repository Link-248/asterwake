package dev.nxnative.android.library;

import dev.nxnative.android.base.Words;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.formats.Streams;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

/**
 * Save backups without All files access (SaveUi): where a backup goes, a backup as one .zip written through the system picker, and a picked .zip or folder
 * unpacked for Import save…. No Android classes: SaveZipJvmTest checks it.
 * <ul>
 * <li><b>Where</b> ({@link #export}): backups go to &lt;Switch2 root&gt;/save-backups/&lt;id&gt; on shared storage (they outlive an uninstall) when the app may
 *     write there (All files access); otherwise, or when that folder is inside app storage (a game copied into the app or a .nup used where it is), Back up saves
 *     makes the verified backup in the app's own save-backups/&lt;id&gt; and exports it as a .zip to a place the user picks.</li>
 * <li><b>The zip</b>: {@code <name>.manifest.tsv} and {@code <name>/main/…}, {@code <name>/device/…}, as the backup folder and its manifest lie side by side.
 *     It is read back after it is written and every file checked against the manifest (SHA-256, size).</li>
 * <li><b>Import</b> unpacks a zip (or a folder copied from the provider) into a staging folder in app storage: an entry whose name would land outside it (an
 *     absolute path, "..", a backslash, a drive letter: zip slip) refuses the whole zip, as do more than {@link #MAX_FILES} files or {@link #MAX_BYTES} bytes.
 *     {@link #importRoot} then names what to restore from: the backup folder beside its manifest (checked against it by SaveStore.source), else the save folder
 *     (its top folder when the zip has only that one, and &lt;folder&gt;_device beside it), and a backup folder copied without its manifest (main/, device/) is laid
 *     out as a save and its device save. The restore itself is SaveStore.restore: the lock, the current save backed up first, the swap.</li>
 * </ul>
 */
public final class SaveZip {
    private SaveZip() {}

    public static final int MAX_FILES = 100_000;
    public static final long MAX_BYTES = 4L << 30;

    // ---- Where backups go ----

    /** The app's own backups folder of a game (app storage: removed with the app) */
    public static File appBackups(File appRoot, String titleId) { return new File(appRoot, "save-backups/" + titleId); }

    /** Whether Back up saves exports a zip through the picker instead of writing to the shared backups folder (see the class comment) */
    static boolean export(File shared, File appRoot, boolean writable) { return !writable || CopyPlan.inApp(appRoot, shared.getPath()); }

    /** Whether the app may write dir (or make it): dir, else its nearest existing folder above, is writable */
    public static boolean writable(File dir) {
        for (File f = dir.getAbsoluteFile(); f != null; f = f.getParentFile()) if (f.exists()) return f.isDirectory() && f.canWrite();
        return false;
    }

    /** The zip's file name: save-&lt;title ID&gt;-&lt;backup name&gt;.zip */
    public static String zipName(String titleId, String backupName) { return "save-" + titleId + "-" + backupName.replaceAll("[^0-9A-Za-z._-]", "_") + ".zip"; }

    // ---- Out ----

    /** The backup folder dir (with its manifest beside it, dir.getName() + MANIFEST) as one zip into out; out is not closed */
    public static void write(File dir, OutputStream out) throws IOException {
        File mf = new File(dir.getParentFile(), dir.getName() + SaveStore.MANIFEST);
        if (!mf.isFile()) throw new IOException("the backup " + dir + " has no manifest");
        ZipOutputStream z = new ZipOutputStream(out);
        byte[] buf = new byte[1 << 16];
        put(z, mf.getName(), mf, buf);
        z.putNextEntry(new ZipEntry(dir.getName() + "/"));
        z.closeEntry();
        for (Map.Entry<String, File> e : PackZip.files(dir).entrySet()) put(z, dir.getName() + "/" + e.getKey(), e.getValue(), buf);
        // the folders too, so an empty folder of the save comes back
        List<String> dirs = new ArrayList<>();
        dirs(dir, "", dirs);
        for (String d : dirs) { z.putNextEntry(new ZipEntry(dir.getName() + "/" + d + "/")); z.closeEntry(); }
        z.finish();
        z.flush();
    }

    private static void dirs(File d, String rel, List<String> out) {
        File[] l = d.listFiles(File::isDirectory);
        if (l == null) return;
        for (File f : l) { String r = rel.isEmpty() ? f.getName() : rel + "/" + f.getName(); out.add(r); dirs(f, r, out); }
    }

    private static void put(ZipOutputStream z, String name, File f, byte[] buf) throws IOException {
        z.putNextEntry(new ZipEntry(name));
        try (InputStream in = new FileInputStream(f)) {
            for (int n; (n = in.read(buf)) > 0; ) z.write(buf, 0, n);
        }
        z.closeEntry();
    }

    /** A written zip read back: null when it holds the backup dir's manifest and every file it lists (SHA-256, size), else the first difference */
    public static String check(InputStream zip, File dir) throws IOException {
        SaveStore.Manifest want = SaveStore.readManifest(new File(dir.getParentFile(), dir.getName() + SaveStore.MANIFEST));
        TreeMap<String, String> got = new TreeMap<>();
        String prefix = dir.getName() + "/";
        boolean manifest = false;
        ZipInputStream z = new ZipInputStream(zip);
        byte[] buf = new byte[1 << 16];
        for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
            String n = e.getName();
            if (n.equals(dir.getName() + SaveStore.MANIFEST)) { manifest = true; continue; }
            if (!n.startsWith(prefix) || n.length() == prefix.length()) continue;
            String rel = n.substring(prefix.length());
            if (e.isDirectory()) { got.put(rel.substring(0, rel.length() - 1), "d"); continue; }
            MessageDigest h = Nup.sha256();
            long size = 0;
            for (int k; (k = z.read(buf)) > 0; ) { h.update(buf, 0, k); size += k; }
            got.put(rel, "f " + hex(h.digest()) + " " + size);
        }
        if (!manifest) return "the manifest is missing";
        for (Map.Entry<String, String> e : want.entries.entrySet()) {
            String v = got.get(e.getKey());
            if (v == null) return e.getKey() + " is missing";
            if (!v.equals(e.getValue())) return e.getKey() + " differs";
        }
        for (String k : got.keySet()) if (!want.entries.containsKey(k)) return k + " is extra";
        return null;
    }

    static String hex(byte[] b) {
        StringBuilder s = new StringBuilder();
        for (byte x : b) s.append(String.format(Locale.ROOT, "%02x", x & 0xff));
        return s.toString();
    }

    // ---- In ----

    /** A zip entry's name as a relative path inside the staging folder (no trailing '/'); IOException for one that would land outside it (zip slip) */
    static String safeName(String name) throws IOException {
        String bad = "the zip has an entry outside its folder (" + name + "), so nothing of it is imported";
        if (name.isEmpty() || name.indexOf('\\') >= 0 || name.startsWith("/") || name.indexOf('\0') >= 0 || name.matches("^[A-Za-z]:.*")) throw new IOException(bad);
        String n = name.endsWith("/") ? name.substring(0, name.length() - 1) : name;
        for (String s : n.split("/", -1)) if (s.isEmpty() || s.equals("..") || s.equals(".")) throw new IOException(bad);
        return n;
    }

    // ZipInputStream accepts a cut between entries. Keep the end record and comment while reading.
    private static final class End extends FilterInputStream {
        private final byte[] tail = new byte[22 + 65535 + 76];   // include a ZIP64 end and locator
        private long size;

        End(InputStream in) { super(in); }
        @Override public int read() throws IOException {
            int c = in.read();
            if (c >= 0) tail[(int)(size++ % tail.length)] = (byte)c;
            return c;
        }
        @Override public int read(byte[] b, int off, int len) throws IOException {
            int pos = (int)(size % tail.length);
            int n = in.read(b, off, Math.min(len, tail.length - pos));
            if (n == 0 && len > 0) throw new IOException("the zip is incomplete");
            if (n > 0) { System.arraycopy(b, off, tail, pos, n); size += n; }
            return n;
        }

        private int word(long p) { return (tail[(int)(p % tail.length)] & 255) | (tail[(int)((p + 1) % tail.length)] & 255) << 8; }
        private long value(long p) { return word(p) | (long)word(p + 2) << 16; }
        private long wide(long p) { return value(p) | value(p + 4) << 32; }

        void check(int entries, byte[] buf) throws IOException {
            while (read(buf, 0, buf.length) > 0) { /* the directory and comment */ }
            for (long p = size - 22; p >= Math.max(0, size - 65557); p--) {
                if (value(p) != 0x06054b50 || word(p + 20) != size - p - 22 || value(p + 4) != 0
                        || word(p + 8) != word(p + 10) || word(p + 10) != entries && word(p + 10) != 65535) continue;
                if (word(p + 10) == entries && value(p + 12) >= entries * 46L && value(p + 16) + value(p + 12) == p) return;
                long end = p - 76;
                if (end >= 0 && value(p - 20) == 0x07064b50 && wide(p - 12) == end && value(end) == 0x06064b50
                        && wide(end + 24) == entries && wide(end + 32) == entries && wide(end + 40) >= entries * 46L
                        && wide(end + 40) <= end && wide(end + 48) == end - wide(end + 40)) return;
            }
            throw new IOException("the zip is incomplete");
        }
    }

    /** Unpacks a zip into stage (made, empty); refuses zip slip and more than MAX_FILES files or MAX_BYTES bytes. Returns the number of files */
    public static int unpack(InputStream zip, File stage) throws IOException {
        if (!stage.isDirectory() && !stage.mkdirs()) throw new IOException("cannot make " + stage);
        String root = stage.getCanonicalPath() + File.separator;
        End end = new End(zip);
        ZipInputStream z = new ZipInputStream(end);
        byte[] buf = new byte[1 << 16];
        int entries = 0, files = 0;
        long bytes = 0;
        for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
            entries++;
            String rel = safeName(e.getName());
            File f = new File(stage, rel);
            if (!f.getCanonicalPath().startsWith(root)) throw new IOException("the zip has an entry outside its folder (" + e.getName() + "), so nothing of it is imported");
            if (e.isDirectory()) {
                if (!f.isDirectory() && !f.mkdirs()) throw new IOException("cannot make " + f);
                continue;
            }
            if (++files > MAX_FILES) throw new IOException("the zip has more than " + MAX_FILES + " files: it is not a save");
            File p = f.getParentFile();
            if (!p.isDirectory() && !p.mkdirs()) throw new IOException("cannot make " + p);
            if (f.exists()) throw new IOException("the zip has " + rel + " twice");
            try (OutputStream o = new FileOutputStream(f)) {
                for (int n; (n = z.read(buf)) > 0; ) {
                    bytes += n;
                    if (bytes > MAX_BYTES) throw new IOException("the zip unpacks to more than " + (MAX_BYTES >> 30) + " GiB: it is not a save");
                    o.write(buf, 0, n);
                }
            }
        }
        if (files == 0) throw new SaveStore.EmptySave();
        end.check(entries, buf);
        return files;
    }

    private static List<File> list(File d) throws IOException {
        List<File> out = new ArrayList<>();
        File[] l = d.listFiles();
        if (l == null) throw new IOException("cannot list " + d);
        for (File f : l) if (!f.getName().equals("__MACOSX") && !f.getName().equals(".DS_Store")) out.add(f);   // a Mac's zip adds them
        out.sort((a, b) -> a.getName().compareToIgnoreCase(b.getName()));
        return out;
    }

    /**
     * Only strip an unlabelled wrapper. A backup has its manifest beside it. A title folder must match the game's save owner,
     * and everything inside is game data, even main/ or device/. Otherwise keep the ordinary save and loose backup layouts.
     */
    public static File importRoot(File stage, String owner) throws IOException {
        List<File> top = list(stage);
        File from = top.size() == 1 && top.get(0).isDirectory() ? top.get(0) : stage;
        boolean title = from != stage && part(from);
        if (title && !from.getName().equalsIgnoreCase(owner)) throw wrongSave(owner);
        if (from != stage) top = list(from);
        // Only an exact pair, possibly inside one wrapper, can select a backup.
        if (top.size() == 2 && top.get(0).isDirectory()) {
            File d = top.get(0);
            if (new File(d + SaveStore.MANIFEST).isFile()) {
                if (part(d) && !d.getName().equalsIgnoreCase(owner)) throw wrongSave(owner);
                if (!SaveStore.hasFiles(d)) throw new SaveStore.EmptySave();
                return d;
            }
        }
        File selected = title ? from : labelled(from, top, owner);
        if (selected != null) {
            checkContents(stage, selected, owner);
            if (!SaveStore.hasFiles(selected)) throw new SaveStore.EmptySave();
            return selected;
        }
        if (top.size() == 2 && top.get(0).isDirectory() && SaveStore.device(top.get(0)).isDirectory()) from = top.get(0);
        if (from.equals(stage) && (SaveStore.device(stage).exists() || new File(stage + SaveStore.MANIFEST).exists()))
            throw new IOException("unexpected file beside " + stage);
        boolean paired = SaveStore.device(from).isDirectory(), backup = !paired && looseBackup(top);
        checkContents(stage, paired || backup ? from : null, owner);
        if (!SaveStore.hasFiles(from) && !SaveStore.hasFiles(SaveStore.device(from))) throw new SaveStore.EmptySave();
        return backup ? backupLayout(from, stage) : from;
    }

    private static final Pattern PART = Pattern.compile("(?i)[0-9a-f]{16}(_device|_user_[0-9a-f]{32})?");
    private static final Pattern SCRATCH = Pattern.compile("(?i)[0-9a-f]{16}(_device)?\\.(lock|work)");
    private static boolean part(File f) { return PART.matcher(f.getName()).matches() && f.isDirectory(); }

    public static final class ImportError extends IOException {
        private static final long serialVersionUID = 1L;
        ImportError(String message) { super(message); }
    }

    private static ImportError wrongSave(String owner) {
        return new ImportError(Words.s("game_pick_save_for_owner", "Choose one complete save for %1$s. Include its _device folder if present.", owner));
    }

    private static ImportError unsupportedNames(String owner) {
        return new ImportError(Words.s("game_save_needs_attributes", "The save for %1$s needs file attributes that Import cannot preserve.", owner));
    }

    // A damaged backup or several nested exports must never fall through as one loose save.
    private static void checkContents(File stage, File selected, String owner) throws IOException {
        try (java.util.stream.Stream<Path> files = Files.walk(stage.toPath())) {
            for (java.util.Iterator<Path> i = files.iterator(); i.hasNext(); ) {
                Path p = i.next();
                String name = p.getFileName().toString();
                if (selected == null && part(p.toFile())) throw wrongSave(owner);
                if (name.startsWith(".dm-case-") && (selected == null || p.startsWith(selected.toPath()) || p.startsWith(SaveStore.device(selected).toPath())))
                    throw unsupportedNames(owner);
                if (!name.toLowerCase(Locale.ROOT).endsWith(SaveStore.MANIFEST) || !Files.isRegularFile(p)) continue;
                try (InputStream in = Files.newInputStream(p)) {
                    byte[] head = Streams.readUpTo(in, SaveStore.HEAD.length());
                    if (head.length > 0 && SaveStore.HEAD.startsWith(new String(head, java.nio.charset.StandardCharsets.UTF_8))) throw new IOException("unmatched backup manifest in " + stage);
                }
            }
        }
    }

    /** A single title and optional sibling, or one game's pair in a saves/ collection. Never choose by folder order. */
    private static File labelled(File root, List<File> top, String owner) throws IOException {
        File saves = new File(root, "saves"), attrs = new File(root, "xattrs.tsv");
        boolean nested = saves.isDirectory(), collection = nested || root.getName().equals("saves");
        List<File> parts = nested ? list(saves) : top;
        if (parts.stream().noneMatch(SaveZip::part)) {
            if (!top.isEmpty() && top.stream().allMatch(SaveZip::sidecar)) throw wrongSave(owner);
            if (collection && (attrs.exists() || parts.stream().anyMatch(f -> SCRATCH.matcher(f.getName()).matches()))) throw wrongSave(owner);
            return null;
        }
        if (nested) for (File f : top)
            if (!f.equals(saves) && !sidecar(f) && !f.getName().matches("save(_device)?(\\.work)?")) throw wrongSave(owner);
        File main = null, device = null;
        for (File f : parts) {
            String name = f.getName();
            if (!nested && sidecar(f)) continue;
            if (collection && SCRATCH.matcher(name).matches()) continue;
            if (!part(f)) throw wrongSave(owner);
            if (name.equalsIgnoreCase(owner) && main == null) main = f;
            else if (name.equalsIgnoreCase(owner + SaveStore.DEVICE_SUFFIX) && device == null) device = f;
            else if (!collection || name.regionMatches(true, 0, owner, 0, owner.length())) throw wrongSave(owner);
        }
        if (main == null || device != null && (!SaveStore.device(main).isDirectory() || !SaveStore.hasFiles(device)))
            throw wrongSave(owner);
        if (attrs.exists()) checkAttributes(attrs, owner);
        return main;
    }

    private static boolean sidecar(File f) {
        return f.isFile() && (f.getName().equals("xattrs.tsv") || f.getName().equals("README.txt"));
    }

    // The host can list a save without its optional entry order. A case alias without its guest name would lose a file.
    private static void checkAttributes(File attrs, String owner) throws IOException {
        if (attrs.length() > (16L << 20)) throw new IOException("xattrs.tsv is too large to check");
        try (java.io.BufferedReader in = Files.newBufferedReader(attrs.toPath())) {
            for (String line; (line = in.readLine()) != null; ) {
                if (line.isEmpty()) continue;
                String[] row = line.split("\\t", 4);
                if (row.length != 3 || row[1].isEmpty()) throw new IOException("incomplete xattrs.tsv");
                if (!row[1].startsWith("user.") || row[1].equals("user.org.d2rmobile.linked")) continue;
                String[] path = safeName(row[0]).split("/", 3);
                if (path.length < 2 || !path[0].equals("saves") || !PART.matcher(path[1]).matches()
                        || path[1].equalsIgnoreCase(owner) || path[1].equalsIgnoreCase(owner + SaveStore.DEVICE_SUFFIX)) throw unsupportedNames(owner);
            }
        }
    }

    private static boolean looseBackup(List<File> top) {
        boolean main = false;
        for (File f : top) {
            if (!f.isDirectory()) return false;
            if (f.getName().equals(SaveStore.MAIN)) main = true;
            else if (!f.getName().equals(SaveStore.DEVICE)) return false;
        }
        return main;
    }

    /** Move main/ and optional device/ beside one another inside staging. */
    private static File backupLayout(File from, File stage) throws IOException {
        File save = new File(stage, from.getName() + ".save"), dev = SaveStore.device(save);
        if (save.exists() || dev.exists()) throw new IOException("cannot lay out " + from);
        if (!new File(from, SaveStore.MAIN).renameTo(save)) throw new IOException("cannot move " + new File(from, SaveStore.MAIN));
        File d = new File(from, SaveStore.DEVICE);
        if (d.isDirectory() && !d.renameTo(dev)) throw new IOException("cannot move " + d);
        return save;
    }
}
