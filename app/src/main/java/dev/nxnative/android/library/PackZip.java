package dev.nxnative.android.library;

import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.formats.Streams;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;

/**
 * A game's Export pack… and Import pack… (its Manage sheet, PackUi). No Android classes: the JVM test (PackZipJvmTest, run by
 * app/tests/test_android_packzip.py) runs it on the Mac.
 * <ul>
 * <li><b>Export</b> writes the pack folder (pack.tsv at the zip's root, the modules, shaders/…) as one zip, STORED (the library and the code do not compress, and a
 *     stored zip reads back fast), named banana-pack-&lt;title ID&gt;-&lt;version&gt;.zip, into &lt;name&gt;.partial first, which is read back (every entry's size and CRC
 *     against the pack's file) and only then gets its name. The pack is only read. Left out ({@link #exported}): the shader layer (shaders/layer: the shaders this phone built
 *     while playing, gigabytes that a build may be writing as the zip is made, and that the game builds again where the pack goes) and files a stopped tool left half
 *     written (*.tmp, *.partial, the layer's .building marker).</li>
 * <li><b>Import</b> takes such a zip (pack.tsv at its root, or in its one top folder) or a pack folder. The title in pack.tsv must be a game of this APK (Profile)
 *     and, from a game's sheet, that game's. The pack is unpacked (or copied) into &lt;packs&gt;/&lt;title ID&gt;.partial; an entry whose name would land outside it
 *     (an absolute path, "..", a backslash: zip slip) refuses the whole zip. The copy is checked: Pack.read (its format, every module's patched.bin), its code
 *     finished and checked against the loader (checkCode). A shader library is not required: a pack of a code-only Prepare (or prepare/pack/pack_android.py --no-shaders) has none, and the game builds its
 *     shaders while it plays (the shader layer) or Prepare shaders makes the set; an older library goes through the usual shader update at Play. Only then
 *     is it swapped in (swapIn): the pack already in &lt;packs&gt;/&lt;title ID&gt; is kept as &lt;title ID&gt;.replaced until the new one has its name, then removed.
 *     A swap that stopped between the two renames is put back by recover.</li>
 * </ul>
 */
public final class PackZip {
    static final int ARM32_TR_VERSION = 2;   // runtime/guest/arm32.h; test_arm32_module.py compares them
    static final String PARTIAL = ".partial", REPLACED = ".replaced";

    private PackZip() {}

    /** banana-pack-&lt;title ID&gt;-&lt;version&gt;.zip */
    static String exportName(Pack p) { return "banana-pack-" + p.titleId + "-" + p.version.replaceAll("[^0-9A-Za-z._-]", "_") + ".zip"; }

    /** Every file under a folder by its relative path ("/" between names), sorted; a link or anything but files and folders is refused */
    static TreeMap<String, File> files(File dir) throws IOException { return files(dir, false); }

    /** exportOnly: only what an export takes ({@link #exported}; the layer's folder is not even walked) */
    static TreeMap<String, File> files(File dir, boolean exportOnly) throws IOException {
        TreeMap<String, File> out = new TreeMap<>();
        files(dir, "", out, exportOnly);
        return out;
    }

    private static void files(File dir, String rel, TreeMap<String, File> out, boolean exportOnly) throws IOException {
        String[] names = dir.list();
        if (names == null) throw new IOException("cannot list " + dir);
        for (String n : names) {
            File f = new File(dir, n);
            String r = rel.isEmpty() ? n : rel + "/" + n;
            if (exportOnly && !exported(r)) continue;
            if (Files.isSymbolicLink(f.toPath())) throw new IOException(r + " is a link: a pack holds files and folders only");
            if (Files.isDirectory(f.toPath(), LinkOption.NOFOLLOW_LINKS)) files(f, r, out, exportOnly);
            else if (Files.isRegularFile(f.toPath(), LinkOption.NOFOLLOW_LINKS)) out.put(r, f);
            else throw new IOException(r + " is neither a file nor a folder");
        }
    }

    private static long crc(File f) throws IOException {
        CRC32 c = new CRC32();
        try (InputStream in = new FileInputStream(f)) {
            byte[] b = new byte[1 << 16];
            int n;
            while ((n = in.read(b)) > 0) c.update(b, 0, n);
        }
        return c.getValue();
    }

    /** A name in dir not taken yet: name, else name-2.zip, name-3.zip… */
    static File freeFile(File dir, String name) {
        File f = new File(dir, name);
        String base = name.endsWith(".zip") ? name.substring(0, name.length() - 4) : name;
        for (int k = 2; f.exists() || new File(f.getPath() + PARTIAL).exists(); k++) f = new File(dir, base + "-" + k + ".zip");
        return f;
    }

    /** Whether a pack file (its path in the pack, "/" between names) goes into an export: not the shader layer's folder (LayerDir), not a half-written file */
    static boolean exported(String rel) {
        if (rel.equals(LAYER) || rel.startsWith(LAYER + "/")) return false;
        String name = rel.substring(rel.lastIndexOf('/') + 1);
        if (rel.startsWith(".rewrite-") || rel.contains("/.rewrite-")) return false;   // a new rewrite not in the pack yet (prepare/pack/pack_android.py staging)
        return !name.endsWith(".tmp") && !name.endsWith(PARTIAL) && !name.equals(BUILDING);
    }

    /** The shader layer's folder in a pack (LayerDir.NAME under shaders/) and its build marker (LayerPending.BUILDING); spelled here so PackZip needs neither class */
    static final String LAYER = "shaders/layer", BUILDING = ".building";

    /** Exports the pack folder as a stored zip into outDir (see the class comment); returns the zip */
    public static File export(File packDir, File outDir) throws IOException {
        Pack p = Pack.read(packDir);
        if (SaveStore.inside(outDir, packDir)) throw new IOException("the zip cannot go inside the pack folder " + packDir);
        if (!outDir.isDirectory() && !outDir.mkdirs()) throw new IOException("cannot create " + outDir);
        TreeMap<String, File> fl = files(packDir, true);
        File zip = freeFile(outDir, exportName(p)), tmp = new File(zip.getPath() + PARTIAL);
        TreeMap<String, long[]> want = new TreeMap<>();
        try {
            try (FileOutputStream fo = new FileOutputStream(tmp); ZipOutputStream z = new ZipOutputStream(fo)) {
                z.setMethod(ZipOutputStream.STORED);
                byte[] b = new byte[1 << 16];
                for (java.util.Map.Entry<String, File> e : fl.entrySet()) {
                    File f = e.getValue();
                    long size = f.length(), c = crc(f);
                    ZipEntry ze = new ZipEntry(e.getKey());
                    ze.setMethod(ZipEntry.STORED);
                    ze.setSize(size);
                    ze.setCompressedSize(size);
                    ze.setCrc(c);
                    ze.setTime(f.lastModified());
                    z.putNextEntry(ze);
                    long n = 0;
                    try (InputStream in = new FileInputStream(f)) {
                        int k;
                        while ((k = in.read(b)) > 0) { z.write(b, 0, k); n += k; }
                    }
                    if (n != size) throw new IOException(e.getKey() + " changed while it was written");   // ZipOutputStream checks the CRC too
                    z.closeEntry();
                    want.put(e.getKey(), new long[] {size, c});
                }
                z.finish();
                fo.getFD().sync();
            }
            // read back: the same entries, sizes and CRCs as the pack's files
            try (ZipFile zf = new ZipFile(tmp)) {
                int count = 0;
                for (Enumeration<? extends ZipEntry> en = zf.entries(); en.hasMoreElements(); ) {
                    ZipEntry ze = en.nextElement();
                    long[] w = want.get(ze.getName());
                    if (w == null || w[0] != ze.getSize() || w[1] != ze.getCrc()) throw new IOException("the zip does not match the pack at " + ze.getName());
                    count++;
                }
                if (count != want.size()) throw new IOException("the zip has " + count + " files, the pack " + want.size());
            }
            if (!tmp.renameTo(zip)) throw new IOException("cannot name the zip " + zip);
        } finally {
            if (tmp.exists()) tmp.delete();
        }
        return zip;
    }

    /** A zip entry's name as a path inside the pack (the top folder stripped when the zip has one); null for the top folder itself. Refuses zip slip */
    static String safeName(String name, String prefix) throws IOException {
        if (name.indexOf('\\') >= 0 || name.startsWith("/") || name.indexOf('\0') >= 0 || name.matches("^[A-Za-z]:.*"))
            throw new IOException("the zip has an entry outside the pack (" + name + "): it is not imported");
        for (String s : name.split("/", -1))
            if (s.equals("..") || s.equals(".")) throw new IOException("the zip has an entry outside the pack (" + name + "): it is not imported");
        if (!prefix.isEmpty()) {
            if (!name.startsWith(prefix)) throw new IOException("the zip has files beside its top folder (" + name + ")");
            name = name.substring(prefix.length());
        }
        while (name.endsWith("/")) name = name.substring(0, name.length() - 1);
        return name.isEmpty() ? null : name;
    }

    /** "" when pack.tsv is at the zip's root, "&lt;folder&gt;/" when it is in its one top folder; IOException when the zip has no pack.tsv there */
    static String prefix(ZipFile zf) throws IOException {
        if (zf.getEntry("pack.tsv") != null) return "";
        String top = null;
        for (Enumeration<? extends ZipEntry> en = zf.entries(); en.hasMoreElements(); ) {
            String n = en.nextElement().getName();
            int s = n.indexOf('/');
            String t = s < 0 ? null : n.substring(0, s + 1);
            if (t == null || top != null && !top.equals(t)) throw new IOException("the zip has no pack.tsv at its root");
            top = t;
        }
        if (top == null || zf.getEntry(top + "pack.tsv") == null) throw new IOException("the zip has no pack.tsv (it is not a pack made by Export pack…)");
        return top;
    }

    private static byte[] manifest(InputStream in, long size) throws IOException {
        final int max = 4 << 20;
        if (size > max) throw new IOException("pack.tsv is larger than 4 MiB");
        byte[] data = Streams.readUpTo(in, max + 1);
        if (data.length != size) throw new IOException("pack.tsv is incomplete or damaged");
        return data;
    }

    /** The title ID pack.tsv names (upper case), of a zip or a pack folder */
    static String titleOf(File source) throws IOException {
        byte[] tsv;
        if (source.isDirectory()) {
            if (Files.isSymbolicLink(source.toPath())) throw new IOException(source + " is a linked folder");
            File f = new File(source, "pack.tsv");
            if (!Files.isRegularFile(f.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException(source + " has no regular pack.tsv");
            try (InputStream in = new FileInputStream(f)) { tsv = manifest(in, f.length()); }
        } else {
            try (ZipFile zf = new ZipFile(source)) {
                ZipEntry e = zf.getEntry(prefix(zf) + "pack.tsv");
                try (InputStream in = zf.getInputStream(e)) { tsv = manifest(in, e.getSize()); }
            } catch (java.util.zip.ZipException e) {
                throw new IOException(source.getName() + " is not a zip file (" + e.getMessage() + ")");
            }
        }
        for (String l : new String(tsv, StandardCharsets.UTF_8).split("\n")) {
            if (l.startsWith("title_id\t")) return l.substring(9).trim().toUpperCase(Locale.ROOT);
        }
        throw new IOException("pack.tsv has no title_id");
    }

    private static long room(long free, long size) throws IOException {
        if (size < 0) throw new IOException("the zip has an entry without a known size");
        if (size > free) throw new IOException("not enough space to import this pack");
        return free - size;
    }

    /** Check every name and the total size before creating the staging folder. */
    private static void extract(File zip, File to, long free) throws IOException {
        try (ZipFile zf = new ZipFile(zip)) {
            String prefix = prefix(zf);
            for (Enumeration<? extends ZipEntry> en = zf.entries(); en.hasMoreElements(); ) {
                ZipEntry e = en.nextElement();
                safeName(e.getName(), prefix);
                if (!e.isDirectory()) free = room(free, e.getSize());
            }
            if (!to.mkdirs()) throw new IOException("cannot create " + to);
            String root = to.getCanonicalPath() + File.separator;
            byte[] b = new byte[1 << 16];
            for (Enumeration<? extends ZipEntry> en = zf.entries(); en.hasMoreElements(); ) {
                ZipEntry e = en.nextElement();
                String n = safeName(e.getName(), prefix);
                if (n == null) continue;
                File f = new File(to, n);
                if (!f.getCanonicalPath().startsWith(root)) throw new IOException("the zip has an entry outside the pack (" + e.getName() + "): it is not imported");
                if (e.isDirectory()) { if (!f.isDirectory() && !f.mkdirs()) throw new IOException("cannot create " + f); continue; }
                File parent = f.getParentFile();
                if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("cannot create " + parent);
                if (f.exists()) throw new IOException("the zip has " + n + " twice");
                try (InputStream in = zf.getInputStream(e); FileOutputStream out = new FileOutputStream(f)) {
                    CRC32 crc = new CRC32();
                    long left = e.getSize();
                    for (int k; (k = in.read(b)) != -1; ) {
                        if (k == 0 || k > left) throw new IOException(n + " is damaged");
                        out.write(b, 0, k);
                        crc.update(b, 0, k);
                        left -= k;
                    }
                    if (left != 0 || crc.getValue() != e.getCrc()) throw new IOException(n + " is incomplete or damaged");
                    out.getFD().sync();
                }
            }
        } catch (java.util.zip.ZipException e) {
            throw new IOException(zip.getName() + " is not a whole zip file (" + e.getMessage() + ")");
        }
    }

    // loader.c read_layout / map_image and arm32_load.c. Read the small tables and just the headers of the large files.
    private static final Pattern FIELD = Pattern.compile("# (\\S{1,47})\\t(-?(?:0[xX])?[0-9a-fA-F]+)");

    private static long field(Map<String, String> fields, String key) {
        String v = fields.get(key);
        if (v == null) throw new NumberFormatException(key);
        return Long.parseLong(v.replace("0x", "").replace("0X", ""), 16);
    }

    private static void module(File dir, String m, String build) throws IOException {
        File layout = new File(dir, m + ".fixups.tsv"), image = new File(dir, m + ".patched.bin");
        long size = image.length(), data, limit;
        if (!Files.isRegularFile(image.toPath(), LinkOption.NOFOLLOW_LINKS) || size == 0) throw new IOException("missing or empty " + image);
        if (!Files.isRegularFile(layout.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("missing " + layout);
        Map<String, String> fields = new HashMap<>();
        try (BufferedReader in = Files.newBufferedReader(layout.toPath())) {
            for (String line; (line = in.readLine()) != null; ) {
                Matcher row = FIELD.matcher(line);
                if (line.length() >= 255 || !row.matches()) throw new NumberFormatException();
                fields.put(row.group(1), row.group(2));
            }
            String id = fields.get("BUILD_ID");
            if (id != null && !id.matches("[0-9a-fA-F]{32}") || build != null && !build.equalsIgnoreCase(id)) throw new NumberFormatException();
            long text = field(fields, "TEXT_END"), ro = field(fields, "RO_OFF");
            data = field(fields, "DATA_OFF");
            if (text <= 0 || text > ro || ro > data || data > size) throw new NumberFormatException();
            if (fields.containsKey("ARCH")) {
                limit = field(fields, "IMAGE_SIZE");
                if (field(fields, "ARCH") != 0x32 || text % 4 != 0 || field(fields, "FILE_IMAGE_LEN") != size || size > limit)
                    throw new NumberFormatException();
                File tr = new File(dir, m + ".tr.bin"), index = new File(dir, m + ".tr.idx");
                long code = tr.length(), rest = index.length() - 16 - text;
                if (!Files.isRegularFile(tr.toPath(), LinkOption.NOFOLLOW_LINKS) || code == 0 || fields.containsKey("TR_CODE_SIZE") && field(fields, "TR_CODE_SIZE") != code)
                    throw new IOException("missing or invalid " + tr);
                if (!Files.isRegularFile(index.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("missing " + index);
                try (RandomAccessFile f = new RandomAccessFile(index, "r")) {
                    if (rest < 0 || rest % 8 != 0 || f.readInt() != 0x41523332 || Integer.reverseBytes(f.readInt()) != ARM32_TR_VERSION
                            || Integer.reverseBytes(f.readInt()) != text || Integer.reverseBytes(f.readInt()) != code)
                        throw new IOException("invalid " + index);
                }
            } else {
                long patch = field(fields, "PATCH_OFF"), page = field(fields, "KEY_PAGE_OFF");
                limit = page;
                if (field(fields, "TARGET_ANDROID") == 0 || patch == 0 || page < data || page % 0x4000 != 0 || field(fields, "KEY_PAGE_SIZE") != 0x4000)
                    throw new NumberFormatException();
                HashSet<Integer> slots = new HashSet<>();
                for (String k : new String[] {"K18", "KTLS", "KTLR", "KGATE"}) {
                    int slot = Integer.parseInt(fields.get("KEY_" + k + "_IDX"));
                    if (slot < 0 || slot >= 0x800 || !slots.add(slot)) throw new NumberFormatException();
                }
                long back = fields.containsKey("BACK_OFF") ? field(fields, "BACK_OFF") : 0, bl = fields.containsKey("BACK_LEN") ? field(fields, "BACK_LEN") : 0;
                if (patch < 0) {
                    long mem = field(fields, "IMAGE_SIZE"), fl = field(fields, "FILE_IMAGE_LEN");
                    if (patch % 0x4000 != 0 || fl < data || fl > page || fl % 0x4000 != 0 || page > mem - 0x4000 || size - fl < bl || size - fl - bl > -patch
                            || (back != 0 || bl != 0) && (back < page + 0x4000 || bl <= 0 || (back | bl) % 0x4000 != 0 || back != mem - bl)) throw new NumberFormatException();
                } else if (page > patch - 0x4000 || patch > size || back != 0 || bl != 0) throw new NumberFormatException();
            }
        } catch (NumberFormatException e) { throw new IOException("invalid module layout " + layout, e); }
        try (RandomAccessFile f = new RandomAccessFile(image, "r")) {
            f.seek(4);
            long mod0 = Integer.toUnsignedLong(Integer.reverseBytes(f.readInt()));
            f.seek(mod0);
            if (f.readInt() != 0x4d4f4430) throw new IOException("no MOD0 in " + image);
            long dyn = mod0 + Integer.reverseBytes(f.readInt());
            if (dyn < 0 || dyn >= size) throw new IOException("invalid MOD0 in " + image);
            if (m.startsWith("nro")) {
                f.seek(0x30);
                if (Integer.toUnsignedLong(Integer.reverseBytes(f.readInt())) != data || Integer.toUnsignedLong(Integer.reverseBytes(f.readInt())) > limit - data)
                    throw new IOException("NRO data layout mismatch in " + image);
            }
        }
    }

    /** A startup module without the layout file no start can do without (loader.c read_layout), or null. A start asks only this: checkCode also judges what a game may never use */
    public static String withoutLayout(Pack p) {
        for (String m : p.modules) if (!new File(p.dir, m + ".fixups.tsv").isFile()) return m;
        return null;
    }

    /** For a pack that is about to replace another: every startup module, every variant the loader can select and every non-refused module of nro.tsv. */
    static void checkCode(Pack p) throws IOException {
        String incomplete = p.unfinishedModule();
        if (incomplete != null) throw new IOException("the pack's code is unfinished (" + incomplete + " was not replaced completely): prepare it again where it was made");
        Map<String, String> builds = BuildCheck.builds(p);
        if (p.modules.length == 0 || p.modules.length > 64) throw new IOException("invalid modules in pack.tsv");
        HashSet<String> names = new HashSet<>();
        for (String m : p.modules) {
            if (!m.matches("[A-Za-z0-9_-]{1,15}") || !names.add(m)) throw new IOException("invalid module in pack.tsv");
            module(p.dir, m, builds.get(m));
        }
        File[] dirs = p.dir.listFiles(f -> !f.getName().contains(".") && f.isDirectory());
        if (dirs == null) throw new IOException("cannot list " + p.dir);
        for (File d : dirs) for (String m : p.modules)
            if (new File(d, m + ".patched.bin").exists()) module(d, m, builds.get(m));
        File nros = new File(p.dir, "nro.tsv");
        if (Files.notExists(nros.toPath())) return;
        if (!Files.isRegularFile(nros.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("invalid " + nros);
        try (BufferedReader in = Files.newBufferedReader(nros.toPath())) {
            for (String line; (line = in.readLine()) != null; ) {
                if (line.isEmpty() || line.startsWith("#")) continue;
                String[] row = line.split("\\s+", 4);
                if (row.length < 3 || !row[0].matches("nro[0-9]{1,12}|refused") || !row[1].matches("[0-9a-fA-F]{64}")
                        || !row[2].matches("[0-9]{1,10}") || Long.parseLong(row[2]) == 0 || Long.parseLong(row[2]) > 0xffffffffL || names.contains(row[0]))
                    throw new IOException("invalid module row in " + nros);
                if (row[0].equals("refused")) continue;
                names.add(row[0]);
                module(p.dir, row[0], null);
            }
        }
    }

    /**
     * Unpacks or copies a pack (a zip or a pack folder) into &lt;packs&gt;/&lt;title ID&gt;.partial and checks it (see the class comment). want: the title it must be,
     * null for any game of this APK. Returns the checked pack (its dir the .partial folder); nothing is left behind when it throws
     */
    public static Pack stage(File source, File packs, String want) throws IOException {
        String id = titleOf(source);
        if (!id.matches("[0-9A-F]{16}")) throw new IOException("pack.tsv names the title " + id + ", not a title ID");
        String why = Profile.missing(id, null);
        if (why != null) throw new IOException(why);
        if (want != null && !want.equals(id)) throw new IOException("that pack is for " + id + ", not " + want);
        File part = new File(packs, id + PARTIAL);
        if (Files.isSymbolicLink(packs.toPath()) || Files.isSymbolicLink(part.toPath())) throw new IOException("the pack destination is a link");
        if (SaveStore.inside(source, packs) || SaveStore.inside(packs, source)) throw new IOException(source + " is the app's own pack folder (or holds it): nothing to import");
        if (part.exists()) SaveStore.deleteTree(part);   // an import that stopped: only this code writes there
        if (part.exists()) throw new IOException("cannot clear " + part);
        if (!packs.isDirectory() && !packs.mkdirs()) throw new IOException("cannot create " + packs);
        long free = packs.getUsableSpace();
        try {
            if (source.isDirectory()) {
                Map<String, File> all = files(source);
                for (File f : all.values()) free = room(free, f.length());
                if (!part.mkdirs()) throw new IOException("cannot create " + part);
                for (Map.Entry<String, File> e : all.entrySet()) {
                    File f = new File(part, e.getKey());
                    if (!f.getParentFile().isDirectory() && !f.getParentFile().mkdirs()) throw new IOException("cannot create " + f.getParentFile());
                    SaveStore.copyTree(e.getValue(), f);
                }
            } else extract(source, part, free);
            Pack p = Pack.read(part);
            if (!p.titleId.equals(id)) throw new IOException("pack.tsv names " + p.titleId);
            if (p.simulated) throw new IOException("that pack is a placeholder of the simulated engine, not a pack to play");
            checkCode(p);
            return p;
        } catch (IOException | RuntimeException e) {
            SaveStore.deleteTree(part);
            throw e instanceof IOException ? (IOException) e : new IOException(e.getMessage(), e);
        }
    }

    /** Puts a checked .partial folder in place of target; the pack that was there is kept until the new one has its name, then removed */
    public static void swapIn(File part, File target) throws IOException {
        checkCode(Pack.read(part));   // a staged file may have gone since the check against the game
        File old = new File(target.getPath() + REPLACED);
        recover(target);
        if (Files.isDirectory(old.toPath(), LinkOption.NOFOLLOW_LINKS) && Files.isDirectory(target.toPath(), LinkOption.NOFOLLOW_LINKS)) {
            checkCode(Pack.read(target));   // Only a finished swap can leave the previous pack for cleanup.
            SaveStore.deleteTree(old);
        }
        if (!Files.notExists(old.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("cannot finish the previous import of " + target);
        if (!Files.notExists(target.toPath(), LinkOption.NOFOLLOW_LINKS)
                && (!Files.isDirectory(target.toPath(), LinkOption.NOFOLLOW_LINKS) || !target.renameTo(old)))
            throw new IOException("cannot move the current pack " + target + " aside");
        if (!part.renameTo(target)) {
            if (old.exists() && !old.renameTo(target)) throw new IOException("cannot name the new pack " + target + ", and the old one stays as " + old);
            throw new IOException("cannot name the new pack " + target + "; the old one is kept");
        }
        SaveStore.deleteTree(old);
    }

    /** A swap that stopped after the current pack went aside and before the new one had its name: the current one comes back */
    static void recover(File target) {
        File old = new File(target.getPath() + REPLACED);
        if (!target.exists() && Files.isDirectory(old.toPath(), LinkOption.NOFOLLOW_LINKS)) old.renameTo(target);
    }
}
