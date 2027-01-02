package dev.nxnative.android.settings;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Data mods, for every game: folders of replacement files laid over the game's RomFS by the host (DM_ROMFS_OVERLAY, a colon list:
 * the first folder that has a file wins, then the dump). Each mod is a folder of the player's own, &lt;files&gt;/mods/&lt;title ID&gt;/&lt;name&gt;/, made from a .zip
 * ({@link #importZip}) or a folder ({@link #importFolder}); the dump and the save are never touched. No Android classes: ModsTest runs it on the JVM.
 * <ul>
 * <li>A data zip is laid out as the game's RomFS. The zip's own name or a version such as 2.0.1 can wrap it.
 *     A romfs folder on its own or beside a readme marks the root. Keep every path inside it.</li>
 * <li>Entries are written only inside the mod's folder (a path with "..", an absolute path or a drive is refused), at most {@link #MAX_FILES} files, for as long as {@link #KEEP_FREE} bytes stay free.</li>
 * <li>A mod the player turned off stays on disk and out of the overlay; the order is by name.</li>
 * </ul>
 */
public final class Mods {
    private Mods() {}

    static final int MAX_FILES = 200_000;
    /** Left for the saves and the system. A mod can be as large as the storage takes: the host reads its files where they are */
    static final long KEEP_FREE = 512L << 20;
    private static final long SPACE_STEP = 16L << 20;   // the free space is asked again after so many bytes

    /** The game's mods folder in the app's own storage */
    public static File root(File filesDir, String titleId) { return new File(new File(filesDir, "mods"), titleId); }

    /** A mod's folder name from a file name: no extension, no path or list separators (the overlay is a ':' list), never empty, never hidden */
    static String safeName(String fileName) {
        String n = fileName == null ? "" : fileName;
        n = n.substring(n.lastIndexOf('/') + 1);
        if (n.toLowerCase(Locale.ROOT).endsWith(".zip")) n = n.substring(0, n.length() - 4);
        n = n.replaceAll("[^A-Za-z0-9 ._()+\\-]", "_").trim();
        while (n.startsWith(".")) n = n.substring(1);
        if (n.length() > 60) n = n.substring(0, 60).trim();
        return n.isEmpty() ? "mod" : n;
    }

    /** The mods on disk, by name (a hidden or temporary folder is not one) */
    public static List<File> list(File root) {
        File[] fs = root.listFiles(f -> f.isDirectory() && !f.getName().startsWith("."));
        if (fs == null) return Collections.emptyList();
        Arrays.sort(fs, (a, b) -> a.getName().compareToIgnoreCase(b.getName()));
        return Arrays.asList(fs);
    }

    public static boolean moduleName(String name) { return name.matches("main|sdk|rtld|subsdk[0-9]"); }

    public static boolean patchFile(File f) {
        String name = f.getName().toLowerCase(Locale.ROOT);
        return f.isFile() && (name.endsWith(".ips") || name.endsWith(".ips32"));
    }

    public static List<File> children(File dir) {
        File[] files = dir.listFiles();
        if (files == null) return Collections.emptyList();
        Arrays.sort(files);
        return Arrays.asList(files);
    }

    public static boolean codeMod(File dir) {
        for (File f : children(new File(dir, "exefs_patches"))) {
            if (patchFile(f)) return true;
            if (f.isDirectory()) for (File patch : children(f)) if (patchFile(patch)) return true;
        }
        for (File file : children(new File(dir, "exefs")))
            if ((file.isFile() && moduleName(file.getName())) || patchFile(file)) return true;
        return false;
    }

    /** Select the matching contents/<title ID> tree, including archives with only RomFS data. */
    private static File importRoot(File top, String titleId) throws IOException {
        for (int depth = 0; depth <= 4; depth++) {
            boolean patches = codeMod(top);
            File contents = new File(top, "contents");
            File selected = null;
            boolean titleContent = false;
            for (File title : children(contents)) {
                if (title.getName().equalsIgnoreCase(titleId)) selected = title;
                if (codeMod(title) || (title.getName().matches("[0-9a-fA-F]{16}") && new File(title, "romfs").isDirectory()))
                    titleContent = true;
            }
            if ((patches || titleContent) && contents.isDirectory()) {
                if (selected == null) throw new IOException("contents/" + titleId);
                File sets = new File(top, "exefs_patches");
                if (sets.isDirectory()) Files.move(sets.toPath(), new File(selected, "exefs_patches").toPath());
                if (codeMod(selected)) return selected;
                File data = new File(selected, "romfs");
                if (!data.isDirectory()) throw new IOException("contents/" + titleId + "/romfs");
                return data;
            }
            if (patches) return top;
            File[] kids = top.listFiles(f -> !f.getName().equals("__MACOSX") && !f.getName().equals(".DS_Store"));
            if (kids == null || kids.length != 1 || !kids[0].isDirectory() || kids[0].getName().equalsIgnoreCase("romfs")) break;
            top = kids[0];
        }
        return null;
    }

    /** The overlay's folders: the mods that are not turned off, in order; "" when none */
    public static String overlay(File root, Set<String> off) {
        StringBuilder out = new StringBuilder();
        for (File f : list(root)) {
            if (off.contains(f.getName())) continue;
            if (codeMod(f)) {
                f = new File(f, "romfs");
                if (!f.isDirectory()) continue;
            }
            if (out.length() > 0) out.append(':');
            out.append(f.getPath());
        }
        return out.toString();
    }

    /** A DM_ROMFS_OVERLAY line with the mods' folders after those already in the env (the Resolution choice's), or a line of their own; env is changed */
    public static void addTo(List<String> env, String mods) {
        if (mods.isEmpty()) return;
        String key = "DM_ROMFS_OVERLAY=";
        for (int i = env.size() - 1; i >= 0; i--)
            if (env.get(i).startsWith(key)) { env.set(i, env.get(i) + ":" + mods); return; }
        env.add(key + mods);
    }

    /** How many mods are on */
    public static int on(File root, Set<String> off) {
        int n = 0;
        for (File f : list(root)) if (!off.contains(f.getName())) n++;
        return n;
    }

    /** The result of an import */
    public static final class Imported {
        public final File dir;
        public final int files;
        Imported(File dir, int files) { this.dir = dir; this.files = files; }
    }

    /** Only a version or the archive name can wrap the data root. */
    private static boolean wrapper(String dir, String zipBase) {
        return dir.matches("[0-9][0-9.]*") || dir.equalsIgnoreCase(zipBase);
    }

    /** Stop at romfs. Any folder inside it is game data even if it also looks like a wrapper. */
    private static Imported dataRoot(File top, String zipBase, int files) {
        for (int depth = 0; depth < 4; depth++) {
            File[] kids = top.listFiles(f -> !f.getName().equals("__MACOSX") && !f.getName().equals(".DS_Store"));
            if (kids == null) break;
            File folder = null;
            for (File kid : kids) {
                if (kid.isFile() && kid.getName().matches("(?i)readme(\\.(md|txt))?")) continue;
                if (folder != null || !kid.isDirectory()) return new Imported(top, files);
                folder = kid;
            }
            if (folder == null) break;
            String name = folder.getName();
            if (name.equalsIgnoreCase("romfs")) return new Imported(folder, files - (kids.length - 1));
            if (kids.length != 1 || !wrapper(name, zipBase)) break;
            top = folder;
        }
        return new Imported(top, files);
    }

    /** A file or folder of a mod that is not a zip: Android's file dialog names them without paths (ModsUi) */
    public interface Entry {
        String name();
        boolean folder();
        List<? extends Entry> children() throws IOException;
        InputStream open() throws IOException;
    }

    /** Puts a mod's files into an empty folder and gives their number */
    private interface Source { int into(File dir) throws IOException; }

    /** Copy a picked folder into root/<name>, as a zip that holds this one folder: whatever the player picked (the mod, its romfs, exefs or contents) is found the same way */
    public static Imported importFolder(Entry folder, File root, java.util.function.LongConsumer copied) throws IOException {
        String base = safeName(folder.name());
        return place(root, base, dir -> {
            Writer w = new Writer(dir, root, copied);
            copy(folder, base, w);
            return w.files;
        });
    }

    private static void copy(Entry folder, String path, Writer w) throws IOException {
        for (Entry e : folder.children()) {
            String name = e.name();
            if (name == null || name.isEmpty() || name.equals(".") || name.equals("..") || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0) throw new IOException("a path outside the mod: " + name);
            if (name.equals("__MACOSX") || name.equals(".DS_Store")) continue;
            if (e.folder()) copy(e, path + "/" + name, w);
            else try (InputStream in = e.open()) {
                if (in == null) throw new IOException("the file cannot be opened: " + name);
                w.write(path + "/" + name, in);
            }
        }
    }

    /** Extract a zip into root/<name> (a name already taken gets " 2", " 3" …); nothing stays behind when it fails */
    public static Imported importZip(InputStream in, File root, String fileName) throws IOException {
        return importZip(in, root, fileName, bytes -> {});
    }

    public static Imported importZip(InputStream in, File root, String fileName, java.util.function.LongConsumer unpacked) throws IOException {
        return place(root, safeName(fileName), dir -> extract(in, new Writer(dir, root, unpacked)));
    }

    private static Imported place(File root, String base, Source source) throws IOException {
        if (!root.isDirectory() && !root.mkdirs()) throw new IOException("the mods folder cannot be made");
        File tmp = new File(root, ".import-" + System.nanoTime());
        if (!tmp.mkdir()) throw new IOException("the mods folder cannot be written");
        try {
            int files = source.into(tmp);
            File top = importRoot(tmp, root.getName());
            if (top != null && codeMod(top)) {
                Files.write(new File(top, ".installation").toPath(), java.util.UUID.randomUUID().toString().getBytes(java.nio.charset.StandardCharsets.US_ASCII));
            } else if (top == null) {
                Imported data = dataRoot(tmp, base, files);
                top = data.dir;
                files = data.files;
            }
            if (files == 0) throw new IOException("the mod has no files");
            String name = base;
            for (int n = 2; new File(root, name).exists(); n++) name = base + " " + n;
            File dest = new File(root, name);
            if (!top.renameTo(dest)) throw new IOException("the mod cannot be placed");
            return new Imported(dest, files);
        } finally {
            deleteTree(tmp);
        }
    }

    /** Writes a mod's files below one folder, and only there, within the limits above */
    private static final class Writer {
        final File dir, storage;
        final String canon;
        final java.util.function.LongConsumer written;
        final byte[] buf = new byte[1 << 16];
        long bytes, checked = -SPACE_STEP;
        int files;

        Writer(File dir, File storage, java.util.function.LongConsumer written) throws IOException {
            this.dir = dir; this.storage = storage; this.written = written;
            canon = dir.getCanonicalPath() + File.separator;
        }

        File inside(String path) throws IOException {
            File out = new File(dir, path);
            if (!out.getCanonicalPath().startsWith(canon)) throw new IOException("a path outside the mod: " + path);
            return out;
        }

        void write(String path, InputStream in) throws IOException {
            File out = inside(path), parent = out.getParentFile();
            if (++files > MAX_FILES) throw new IOException("more than " + MAX_FILES + " files");
            if (parent != null && !parent.isDirectory() && !parent.mkdirs()) throw new IOException("a folder cannot be made");
            try (OutputStream o = Files.newOutputStream(out.toPath())) {
                for (int k; (k = in.read(buf)) > 0; ) {
                    if (bytes - checked >= SPACE_STEP) {
                        if (storage.getUsableSpace() < KEEP_FREE + SPACE_STEP) throw new IOException("not enough free storage");
                        checked = bytes;
                    }
                    bytes += k;
                    o.write(buf, 0, k);
                    written.accept(bytes);
                }
            }
        }
    }

    private static int extract(InputStream in, Writer w) throws IOException {
        try (ZipInputStream z = new ZipInputStream(in)) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                String n = e.getName().replace('\\', '/');
                if (n.startsWith("__MACOSX/") || n.endsWith(".DS_Store")) continue;
                if (n.startsWith("/") || n.matches("^[A-Za-z]:.*")) throw new IOException("a path outside the mod: " + e.getName());
                if (e.isDirectory()) w.inside(n).mkdirs();
                else w.write(n, z);
            }
        }
        return w.files;
    }

    /** Remove a mod's folder */
    public static void remove(File root, String name) {
        if (name == null || name.isEmpty() || name.contains("/") || name.startsWith(".")) return;
        deleteTree(new File(root, name));
    }

    public static void deleteTree(File f) {
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) deleteTree(k);
        f.delete();
    }

    /** The names turned off, kept as one string in the settings: names never hold '\n' */
    static String encodeOff(Set<String> off) { return String.join("\n", new java.util.TreeSet<>(off)); }

    static Set<String> decodeOff(String s) {
        Set<String> out = new java.util.TreeSet<>();
        if (s != null) for (String p : s.split("\n")) if (!p.isEmpty()) out.add(p);
        return out;
    }

    /** The file count of a mod, for its row */
    public static int countFiles(File dir) {
        int n = 0;
        File[] kids = dir.listFiles();
        if (kids != null) for (File k : kids) n += k.isDirectory() ? countFiles(k) : 1;
        return n;
    }

    static List<String> names(File root) {
        List<String> out = new ArrayList<>();
        for (File f : list(root)) out.add(f.getName());
        return out;
    }
}
