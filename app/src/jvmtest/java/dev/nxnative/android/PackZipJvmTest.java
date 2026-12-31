package dev.nxnative.android;

import dev.nxnative.android.library.Pack;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;

/**
 * PackZip (Export pack… / Import pack…) on the JVM: run by app/tests/test_android_packzip.py, which compiles this with PackZip, Pack, Nup, Profile, ShaderLibs,
 * SaveStore and a stub BuildConfig (chain "c0ffee", profile 040074A01BF12000). {@code <scratch folder>}: every case; prints "ok <n>" and exits 0, or the first
 * failure and exits 1.
 */
public final class PackZipJvmTest {
    private static int n;
    static final String ID = "040074A01BF12000";

    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
        n++;
    }

    static void write(File f, String s) throws IOException {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), s.getBytes(StandardCharsets.UTF_8));
    }

    static String read(File f) throws IOException { return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8); }

    static final String FIXUPS = "# PATCH_OFF\t0x8000\n# KEY_PAGE_OFF\t0x4000\n# KEY_PAGE_SIZE\t0x4000\n# TEXT_END\t0x100\n# RO_OFF\t0x100\n# DATA_OFF\t0x200\n"
            + "# KEY_K18_IDX\t0\n# KEY_KTLS_IDX\t1\n# KEY_KTLR_IDX\t2\n# KEY_KGATE_IDX\t3\n# TARGET_ANDROID\t1\n# BUILD_ID\t" + "ab".repeat(16) + "\n";

    static String image(String tag) {
        return ("\0\0\0\0\010\0\0\0MOD0\010\0\0\0" + "\0".repeat(0x8000 - 16) + tag + "    ").substring(0, 0x8004);
    }

    /** A pack folder like pack_android.py's: pack.tsv, a finished module, a library of this APK's version (or of lib) */
    static File pack(File dir, String id, String lib, String tag) throws IOException {
        write(new File(dir, "pack.tsv"), "format\t1\ntarget\tandroid\ntitle_id\t" + id + "\nname\tDonkey Kong Bananza\nversion\t458752\nromfs\tupdates/458752/romfs\n"
                + "modules\tmain\nshaders\tshaders\n");
        write(new File(dir, "main.patched.bin"), image(tag));
        write(new File(dir, "main.fixups.tsv"), FIXUPS);
        write(new File(dir, "main.android.key"), "key");
        write(new File(dir, "shaders/v-" + lib + "/dmsh_vk.lib"), "library " + tag);
        write(new File(dir, "shaders/v-" + lib + "/inputs.tsv"), "inputs\tabcdef012345\n");
        return dir;
    }

    interface Io { void run() throws IOException; }

    static String error(Io r) {
        try { r.run(); return null; } catch (IOException e) { return e.getMessage(); }
    }

    static void zip(File f, Map<String, String> entries) throws IOException {
        try (ZipOutputStream z = new ZipOutputStream(new FileOutputStream(f))) {
            for (Map.Entry<String, String> e : entries.entrySet()) {
                z.putNextEntry(new ZipEntry(e.getKey()));
                z.write(e.getValue().getBytes(StandardCharsets.UTF_8));
                z.closeEntry();
            }
        }
    }

    public static void main(String[] args) throws Exception {
        File t = new File(args[0]);
        roundTrip(new File(t, "round"));
        slip(new File(t, "slip"));
        wrongTitle(new File(t, "title"));
        damaged(new File(t, "damaged"));
        interrupted(new File(t, "interrupted"));
        linked(new File(t, "linked"));
        full(new File(t, "full"));
        loaderFiles(new File(t, "loader"));
        swap(new File(t, "swap"));
        layerLeftOut(new File(t, "layer"));
        System.out.println("ok " + n);
    }

    static void roundTrip(File t) throws Exception {
        File src = pack(new File(t, "src/android-pack"), ID, "c0ffee", "a"), out = new File(t, "out"), packs = new File(t, "app/packs");
        File z = PackZip.export(src, out);
        check(z.getName().equals("banana-pack-" + ID + "-458752.zip"), "the zip's name: " + z.getName());
        check(!new File(z.getPath() + ".partial").exists(), "no .partial left");
        try (ZipFile zf = new ZipFile(z)) {
            check(zf.getEntry("pack.tsv") != null && zf.getEntry("shaders/v-c0ffee/dmsh_vk.lib") != null, "pack.tsv at the root, the library under shaders/");
            for (java.util.Enumeration<? extends ZipEntry> e = zf.entries(); e.hasMoreElements(); ) check(e.nextElement().getMethod() == ZipEntry.STORED, "every entry stored");
        }
        File z2 = PackZip.export(src, out);
        check(z2.getName().equals("banana-pack-" + ID + "-458752-2.zip") && z.isFile(), "a second export gets a new name, the first stays");
        Pack p = PackZip.stage(z, packs, ID);
        check(p.dir.equals(new File(packs, ID + ".partial")) && p.titleId.equals(ID), "staged into <id>.partial");
        File target = new File(packs, ID);
        PackZip.swapIn(p.dir, target);
        check(SaveStore.scan(target).diff(SaveStore.scan(src)) == null, "the imported pack is the exported one, file by file");
        check(!new File(packs, ID + ".partial").exists() && !new File(packs, ID + ".replaced").exists(), "nothing left beside it");
        check(Pack.read(target).library() != null, "its library is this APK's");
        // a folder import replaces it; the old one stays until the new one checks out
        File src2 = pack(new File(t, "src2"), ID, "c0ffee", "b");
        String e = error(() -> PackZip.stage(new File(t, "src2-missing"), packs, ID));
        check(e != null && read(new File(target, "main.patched.bin")).equals(image("a")), "a missing source changes nothing");
        Pack p2 = PackZip.stage(src2, packs, null);
        check(read(new File(target, "main.patched.bin")).equals(image("a")), "staging keeps the current pack");
        PackZip.swapIn(p2.dir, target);
        check(read(new File(target, "main.patched.bin")).equals(image("b")), "the folder's pack is in");
        check(read(new File(src2, "main.patched.bin")).equals(image("b")), "the source folder is only read");
        // an older library is taken (the restamp / shader update at Play makes this APK's)
        File old = pack(new File(t, "older"), ID, "0123456789ab", "c");
        Pack p3 = PackZip.stage(old, packs, ID);
        check(Pack.libraryOf(p3.dir) == null && Pack.libraryVersions(p3.dir).contains("0123456789ab"), "a pack with an older library stages");
        SaveStore.deleteTree(p3.dir);
        check(error(() -> PackZip.stage(target, packs, ID)) != null, "the app's own pack is not imported onto itself");
    }

    /** An export leaves out the shader layer (shaders/layer, built while playing) and half-written files; the pack's own files all go */
    static void layerLeftOut(File t) throws Exception {
        File src = pack(new File(t, "src"), ID, "c0ffee", "a"), out = new File(t, "out");
        write(new File(src, "shaders/layer/req/0000000000000001.ctl"), "req");
        write(new File(src, "shaders/layer/lib/v-c0ffee/dmsh_vk.lib"), "layer library");
        write(new File(src, "shaders/layer/lib/v-c0ffee/dmsh_vk.lib.tmp"), "half");
        write(new File(src, "shaders/layer/.building"), "");
        write(new File(src, "shaders/v-c0ffee/dmsh_vk.lib.tmp"), "half");
        write(new File(src, "shaders/layered.txt"), "not the layer");
        File z = PackZip.export(src, out);
        try (ZipFile zf = new ZipFile(z)) {
            java.util.Set<String> names = new java.util.TreeSet<>();
            for (java.util.Enumeration<? extends ZipEntry> e = zf.entries(); e.hasMoreElements(); ) names.add(e.nextElement().getName());
            check(names.equals(new java.util.TreeSet<>(java.util.List.of("pack.tsv", "main.patched.bin", "main.fixups.tsv", "main.android.key", "shaders/v-c0ffee/dmsh_vk.lib", "shaders/v-c0ffee/inputs.tsv",
                    "shaders/layered.txt"))), "the export holds the pack without its shader layer and half-written files: " + names);
        }
        check(PackZip.exported("shaders/v-x/dmsh_vk.lib") && !PackZip.exported("shaders/layer") && !PackZip.exported("shaders/layer/built.tsv") && !PackZip.exported("a.partial") && !PackZip.exported(".rewrite-main/main.patched.bin"), "exported()");
    }

    static void slip(File t) throws Exception {
        File packs = new File(t, "app/packs");
        String tsv = read(new File(pack(new File(t, "tpl"), ID, "c0ffee", "a"), "pack.tsv"));
        for (String bad : new String[] {"../evil.bin", "shaders/../../evil.bin", "/abs/evil.bin", "a\\..\\evil.bin", "C:/evil.bin"}) {
            File z = new File(t, "slip.zip");
            Map<String, String> m = new java.util.LinkedHashMap<>();
            m.put("pack.tsv", tsv);
            m.put("main.patched.bin", "code");
            m.put("main.android.key", "k");
            m.put("shaders/v-c0ffee/dmsh_vk.lib", "lib");
            m.put(bad, "evil");
            zip(z, m);
            String e = error(() -> PackZip.stage(z, packs, ID));
            check(e != null && e.contains("outside the pack"), bad + " refused: " + e);
            check(!new File(t, "evil.bin").exists() && !new File(t, "app/evil.bin").exists() && !new File("/abs/evil.bin").exists(), bad + ": nothing written outside");
            check(!new File(packs, ID + ".partial").exists() && !new File(packs, ID).exists(), bad + ": nothing staged");
        }
        // a zip with one top folder is taken
        File z = new File(t, "top.zip");
        Map<String, String> m = new java.util.LinkedHashMap<>();
        m.put("android-pack/pack.tsv", tsv);
        m.put("android-pack/main.patched.bin", image("code"));
        m.put("android-pack/main.fixups.tsv", FIXUPS);
        m.put("android-pack/main.android.key", "k");
        m.put("android-pack/shaders/v-c0ffee/dmsh_vk.lib", "lib");
        zip(z, m);
        Pack p = PackZip.stage(z, packs, ID);
        check(new File(p.dir, "shaders/v-c0ffee/dmsh_vk.lib").isFile(), "a zip with one top folder stages without it");
        SaveStore.deleteTree(p.dir);
    }

    static void wrongTitle(File t) throws Exception {
        File packs = new File(t, "app/packs");
        File other = pack(new File(t, "other"), "0100000000010000", "c0ffee", "a");
        String e = error(() -> PackZip.stage(other, packs, null));
        check(e != null && e.contains("This app version does not include"), "a title without a profile of this APK is refused: " + e);
        File z = PackZip.export(other, new File(t, "out"));
        e = error(() -> PackZip.stage(z, packs, null));
        check(e != null && e.contains("This app version does not include"), "the same as a zip: " + e);
        File dkb = pack(new File(t, "dkb"), ID, "c0ffee", "a");
        e = error(() -> PackZip.stage(dkb, packs, "0400C3F00006E000"));
        check(e != null && e.contains("not 0400C3F00006E000"), "a pack of another game than the sheet's is refused: " + e);
        check(packs.list() == null || packs.list().length == 0, "nothing staged");
    }

    static void damaged(File t) throws Exception {
        File packs = new File(t, "app/packs");
        File src = pack(new File(t, "src"), ID, "c0ffee", "a");
        new File(src, "main.android.key").delete();
        String e = error(() -> PackZip.stage(src, packs, ID));
        check(e != null && e.contains("unfinished"), "unfinished code refused: " + e);
        new File(src, "main.android.key").createNewFile();
        SaveStore.deleteTree(new File(src, "shaders"));
        // a pack without a shader library is valid (a code-only Prepare, pack_android.py --no-shaders): the game builds its shaders while it plays
        Pack nl = PackZip.stage(src, packs, ID);
        check(Pack.libraryOf(nl.dir) == null && Pack.libraryVersions(nl.dir).isEmpty(), "a pack with no library stages");
        SaveStore.deleteTree(nl.dir);
        File junk = new File(t, "junk.zip");
        write(junk, "not a zip");
        e = error(() -> PackZip.stage(junk, packs, ID));
        check(e != null && e.contains("not a zip"), "not a zip refused: " + e);
        check(!new File(packs, ID + ".partial").exists(), "nothing staged");
    }

    static void interrupted(File t) throws Exception {
        File src = pack(new File(t, "src"), ID, "c0ffee", "a"), packs = new File(t, "app/packs");
        File target = pack(new File(packs, ID), ID, "c0ffee", "b");
        String text = "ordinary copy test payload";
        write(new File(src, "note.txt"), text);
        File zipped = PackZip.export(src, new File(t, "out"));
        byte[] bytes = Files.readAllBytes(zipped.toPath());
        int note = new String(bytes, StandardCharsets.ISO_8859_1).indexOf(text);
        check(note >= 0, "stored text in the export");
        File cut = new File(t, "cut.zip");
        Files.write(cut.toPath(), java.util.Arrays.copyOf(bytes, bytes.length - 10));
        check(error(() -> PackZip.stage(cut, packs, ID)) != null, "a cut-off zip is refused");
        bytes[note] ^= 1;
        Files.write(zipped.toPath(), bytes);
        String e = error(() -> PackZip.stage(zipped, packs, ID));
        check(e != null && e.contains("note.txt"), "damaged entry named: " + e);
        check(!new File(packs, ID + ".partial").exists(), "the failed copy was removed");
        check(read(new File(target, "main.patched.bin")).equals(image("b")), "the installed pack was kept");
        bytes[note] ^= 1;
        Files.write(zipped.toPath(), bytes);
        PackZip.swapIn(PackZip.stage(zipped, packs, ID).dir, target);
        check(read(new File(target, "note.txt")).equals(text), "retry with a complete copy");
    }

    static void linked(File t) throws Exception {
        File src = pack(new File(t, "src"), ID, "c0ffee", "a"), other = new File(t, "other");
        File packs = new File(t, "packs");
        check(other.mkdirs(), "other folder created");
        try { Files.createSymbolicLink(packs.toPath(), other.getAbsoluteFile().toPath()); }
        catch (UnsupportedOperationException | IOException e) { return; }
        check(error(() -> PackZip.stage(src, packs, ID)) != null, "linked output refused");
        check(other.list().length == 0, "nothing written through the link");
        File linked = new File(t, "linked-source");
        Files.createSymbolicLink(linked.toPath(), src.getAbsoluteFile().toPath());
        check(error(() -> PackZip.stage(linked, other, ID)) != null, "linked source refused");
        check(other.list().length == 0, "nothing staged from a link");
        File app = new File(t, "app");
        check(app.mkdir(), "app folder created");
        File part = new File(app, ID + ".partial");
        Files.createSymbolicLink(part.toPath(), other.getAbsoluteFile().toPath());
        check(error(() -> PackZip.stage(src, app, ID)) != null, "linked staging folder refused");
        check(Files.isSymbolicLink(part.toPath()) && other.list().length == 0, "the linked folder was left alone");
    }

    static void full(File t) throws Exception {
        File src = pack(new File(t, "src"), ID, "c0ffee", "a");
        File packs = new File(t, "packs") {
            private static final long serialVersionUID = 1L;
            @Override public long getUsableSpace() { return 1; }
        };
        check(packs.mkdirs(), "packs created");
        for (File source : new File[] {src, PackZip.export(src, new File(t, "out"))}) {
            String e = error(() -> PackZip.stage(source, packs, ID));
            check(e != null && e.contains("space"), "space checked for " + source + ": " + e);
            check(packs.list().length == 0, "no partial copy");
        }
    }

    static void loaderFiles(File t) throws Exception {
        File packs = new File(t, "packs"), target = pack(new File(packs, ID), ID, "c0ffee", "old");
        File src = pack(new File(t, "src"), ID, "c0ffee", "new"), layout = new File(src, "main.fixups.tsv");
        SaveStore.Manifest before = SaveStore.scan(target);
        for (String bad : new String[] {null, "", "half", FIXUPS.replace("TARGET_ANDROID", "OTHER"), FIXUPS.replace("KGATE_IDX\t3", "KGATE_IDX\t1"),
                FIXUPS.replace("0x8000", "0xc000"), FIXUPS + "old row\n"}) {
            if (bad == null) Files.delete(layout.toPath()); else write(layout, bad);
            for (File source : new File[] {src, PackZip.export(src, new File(t, "out"))}) {
                String e = error(() -> PackZip.stage(source, packs, ID));
                check(e != null && e.contains("main.fixups.tsv"), "bad layout refused before import: " + e);
                check(before.diff(SaveStore.scan(target)) == null && !new File(packs, ID + ".partial").exists(), "working pack untouched");
            }
        }
        write(layout, FIXUPS);
        File binary = new File(src, "main.patched.bin");
        for (String bad : new String[] {"", "truncated", image("x").replace("MOD0", "lost")}) {
            write(binary, bad);
            check(error(() -> PackZip.stage(src, packs, ID)) != null, "bad module image refused");
        }
        write(binary, image("new"));
        File manifest = new File(src, "nro.tsv");
        write(manifest, "refused\t" + "ab".repeat(32) + "\t10\n");
        Pack staged = PackZip.stage(src, packs, ID);
        Files.delete(new File(staged.dir, "main.fixups.tsv").toPath());
        check(error(() -> PackZip.swapIn(staged.dir, target)) != null && before.diff(SaveStore.scan(target)) == null, "a file lost after staging keeps the old pack");
        write(manifest, "nro0\t" + "ab".repeat(32) + "\t256\n");
        check(error(() -> PackZip.stage(src, packs, ID)) != null, "a listed module needs its own code and layout");
        write(new File(src, "nro0.fixups.tsv"), FIXUPS);
        File nro = new File(src, "nro0.patched.bin");
        write(nro, image("nro"));
        check(error(() -> PackZip.stage(src, packs, ID)) != null, "the NRO data must match the layout");
        StringBuilder bytes = new StringBuilder(image("nro"));
        bytes.setCharAt(0x31, (char)2);   // data at 0x200
        write(nro, bytes.toString());
        check(PackZip.stage(src, packs, ID).dir.isDirectory(), "a complete NRO stages");
        bytes.setCharAt(0x35, (char)0x40);
        write(nro, bytes.toString());
        check(error(() -> PackZip.stage(src, packs, ID)) != null, "initialized NRO data cannot reach the key page");
        write(manifest, "nro0\tbroken\n");
        check(error(() -> PackZip.stage(src, packs, ID)) != null, "bad NRO manifest refused");
        Files.delete(manifest.toPath());
        write(layout, FIXUPS.replace("0x8000", "-0x8000") + "# IMAGE_SIZE\t8000\n# FILE_IMAGE_LEN\t4000\n");
        check(PackZip.stage(src, packs, ID).dir.isDirectory(), "a patch before the base stages");
        write(new File(src, "wide/main.patched.bin"), image("wide"));
        check(error(() -> PackZip.stage(src, packs, ID)) != null, "a variant cannot borrow the base layout");
        write(new File(src, "wide/main.fixups.tsv"), FIXUPS);
        write(layout, "# ARCH\t32\n# TEXT_END\t100\n# RO_OFF\t100\n# DATA_OFF\t200\n# IMAGE_SIZE\tc000\n# FILE_IMAGE_LEN\t8004\n# TR_CODE_SIZE\t4\n");
        check(error(() -> PackZip.stage(src, packs, ID)) != null, "32-bit code needs the translation");
        write(new File(src, "main.tr.bin"), "code");
        File idx = new File(src, "main.tr.idx");
        write(idx, "bad");
        check(error(() -> PackZip.stage(src, packs, ID)) != null, "short translation index refused");
        write(idx, "AR32" + (char) PackZip.ARM32_TR_VERSION + "\0\0\0\0\1\0\0\4\0\0\0" + "\0".repeat(0x100));
        check(PackZip.stage(src, packs, ID).dir.isDirectory(), "a complete 32-bit pack stages");
    }

    static void swap(File t) throws Exception {
        File packs = new File(t, "packs"), target = new File(packs, ID);
        pack(target, ID, "c0ffee", "old");
        // a swap stopped after the old pack went aside: recover puts it back
        check(target.renameTo(new File(packs, ID + ".replaced")), "set up");
        PackZip.recover(target);
        check(read(new File(target, "main.patched.bin")).equals(image("old")), "the old pack came back");
        // a stale .partial from a stopped import is cleared by the next one
        write(new File(packs, ID + ".partial/stale.bin"), "stale");
        Pack p = PackZip.stage(pack(new File(t, "new"), ID, "c0ffee", "new"), packs, ID);
        check(!new File(p.dir, "stale.bin").exists(), "the stale .partial was cleared");
        File old = new File(packs, ID + ".replaced");
        check(target.renameTo(old), "stopped after putting the pack aside");
        // A dangling link looks absent to File.exists, but refuses a directory rename.
        Files.createSymbolicLink(target.toPath(), new File(t, "missing").toPath());
        check(error(() -> PackZip.swapIn(p.dir, target)) != null, "cannot restore the old name");
        check(new File(old, "main.patched.bin").isFile() && read(new File(old, "main.patched.bin")).equals(image("old")),
                "failed recovery deleted the only old pack");
        check(Files.isSymbolicLink(target.toPath()) && target.delete(), "the link stayed in place");
        write(target, "unrelated");
        check(error(() -> PackZip.swapIn(p.dir, target)) != null && read(target).equals("unrelated") && old.isDirectory(), "occupied name kept");
        Files.delete(target.toPath());
        check(target.mkdir() && error(() -> PackZip.swapIn(p.dir, target)) != null && old.isDirectory(), "an empty folder is no replacement");
        Files.delete(target.toPath());
        PackZip.recover(target);
        check(read(new File(target, "main.patched.bin")).equals(image("old")), "retry restored the old pack");
        write(new File(old, "stale"), "stopped during cleanup");
        PackZip.swapIn(p.dir, target);
        check(read(new File(target, "main.patched.bin")).equals(image("new")) && !new File(packs, ID + ".replaced").exists(), "swapped in");
    }
}
