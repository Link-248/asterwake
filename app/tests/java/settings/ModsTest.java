package dev.nxnative.android.settings;

import dev.nxnative.android.library.Pack;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Set;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/** Mods (the data mods' folders and zip import) on the JVM, driven by app/tests/test_launcher.py. Prints "ok" or the failed checks. */
public final class ModsTest {
    private static int fails;
    private static void check(boolean c, String m) { if (!c) { fails++; System.out.println("FAIL " + m); } }

    private static byte[] zip(String... entries) throws IOException {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        try (ZipOutputStream z = new ZipOutputStream(b)) {
            for (String e : entries) { z.putNextEntry(new ZipEntry(e)); if (!e.endsWith("/")) z.write(e.getBytes(StandardCharsets.UTF_8)); z.closeEntry(); }
        }
        return b.toByteArray();
    }

    /** Each zip entry's name is also its payload. */
    private static boolean hasEntry(File dir, String path, String entry) throws IOException {
        File file = new File(dir, path);
        return file.isFile() && Arrays.equals(Files.readAllBytes(file.toPath()), entry.getBytes(StandardCharsets.UTF_8));
    }

    /** A folder on disk, as the file dialog hands it over */
    private static Mods.Entry entry(File f, String name) {
        return new Mods.Entry() {
            @Override public String name() { return name; }
            @Override public boolean folder() { return f.isDirectory(); }
            @Override public List<Mods.Entry> children() { List<Mods.Entry> out = new ArrayList<>(); for (File k : Mods.children(f)) out.add(entry(k, k.getName())); return out; }
            @Override public java.io.InputStream open() throws IOException { return Files.newInputStream(f.toPath()); }
        };
    }

    /** Folders instead of zips: what is picked can be the mod, or its romfs, exefs or contents folder */
    private static void folders(File tmp) throws IOException {
        File root = new File(tmp, "folders/0400A3A01EE4C000"), from = new File(tmp, "picked");
        for (String n : new String[] {"Mod/romfs/a.bin", "Mod/romfs/b/c.bin", "Mod/readme.txt", "Mod/.DS_Store", "Code/exefs/main", "contents/0400A3A01EE4C000/romfs/d.bin"}) {
            File f = new File(from, n);
            f.getParentFile().mkdirs();
            Files.write(f.toPath(), n.getBytes(StandardCharsets.UTF_8));
        }
        new File(from, "Empty/sub").mkdirs();
        long[] bytes = {0};
        Mods.Imported whole = Mods.importFolder(entry(new File(from, "Mod"), "Mod"), root, n -> bytes[0] = n);
        check(whole.files == 2 && whole.dir.getName().equals("Mod") && hasEntry(whole.dir, "a.bin", "Mod/romfs/a.bin") && hasEntry(whole.dir, "b/c.bin", "Mod/romfs/b/c.bin"), "a folder with romfs");
        check(bytes[0] == "Mod/romfs/a.binMod/romfs/b/c.binMod/readme.txt".length(), "bytes copied: " + bytes[0]);
        Mods.Imported data = Mods.importFolder(entry(new File(from, "Mod/romfs"), "romfs"), root, n -> {});
        check(data.files == 2 && hasEntry(data.dir, "b/c.bin", "Mod/romfs/b/c.bin"), "the romfs folder itself");
        check(Mods.codeMod(Mods.importFolder(entry(new File(from, "Code"), "Code"), root, n -> {}).dir), "a code mod");
        check(Mods.codeMod(Mods.importFolder(entry(new File(from, "Code/exefs"), "exefs"), root, n -> {}).dir), "the exefs folder itself");
        check(hasEntry(Mods.importFolder(entry(new File(from, "contents"), "contents"), root, n -> {}).dir, "d.bin", "contents/0400A3A01EE4C000/romfs/d.bin"), "the contents folder");
        int before = Mods.list(root).size();
        for (Mods.Entry bad : new Mods.Entry[] {entry(new File(from, "Empty"), "Empty"), new Mods.Entry() {
            @Override public String name() { return "Bad"; }
            @Override public boolean folder() { return true; }
            @Override public List<Mods.Entry> children() { return Arrays.asList(entry(new File(from, "Mod/romfs/a.bin"), "../../evil.bin")); }
            @Override public java.io.InputStream open() { return null; }
        }}) {
            boolean refused = false;
            try { Mods.importFolder(bad, root, n -> {}); } catch (IOException e) { refused = true; }
            check(refused && Mods.list(root).size() == before && root.list((d, n) -> n.startsWith(".")).length == 0, "refused, nothing left: " + bad.name());
        }
    }

    public static void main(String[] args) throws Exception {
        File tmp = Files.createTempDirectory("mods").toFile();
        File root = Mods.root(tmp, "0400A3A01EE4C000");
        check(root.getPath().endsWith("mods/0400A3A01EE4C000"), "root path");
        check(Mods.list(root).isEmpty(), "no mods yet");

        check(Mods.safeName("My Mod v1.zip").equals("My Mod v1"), "name keeps spaces, drops .zip");
        check(Mods.safeName("a:b/../c.zip").equals("c"), "name drops the path");
        check(Mods.safeName("x:y.zip").equals("x_y"), "name replaces the list separator");
        check(Mods.safeName("...").equals("mod") && Mods.safeName(null).equals("mod") && Mods.safeName(".hidden.zip").equals("hidden"), "name never empty or hidden");

        // a flat zip is taken as it is; a wrapper folder named like the zip is dropped
        Mods.Imported a = Mods.importZip(new ByteArrayInputStream(zip("motor_asset_re/a.bin", "motor_asset_re/b/c.bin")), root, "Flat.zip");
        check(a.dir.getName().equals("Flat") && a.files == 2 && new File(a.dir, "motor_asset_re/a.bin").isFile(), "flat zip kept whole");
        Mods.Imported w = Mods.importZip(new ByteArrayInputStream(zip("Wrapped/", "Wrapped/x.bin", "Wrapped/y/z.bin")), root, "Wrapped.zip");
        check(new File(w.dir, "x.bin").isFile() && new File(w.dir, "y/z.bin").isFile() && !new File(w.dir, "Wrapped").exists(), "wrapper named like the zip dropped");
        Mods.Imported v = Mods.importZip(new ByteArrayInputStream(zip("2.0.1/romfs/p.bin", "2.0.1/romfs/q.bin")), root, "Vers.zip");
        check(new File(v.dir, "p.bin").isFile() && v.files == 2, "version and romfs wrappers dropped");
        Mods.Imported s = Mods.importZip(new ByteArrayInputStream(zip("data/only.bin")), root, "Single.zip");
        check(new File(s.dir, "data/only.bin").isFile(), "a single folder that is not a wrapper stays (the game's own folder)");
        Mods.Imported mac = Mods.importZip(new ByteArrayInputStream(zip("__MACOSX/._a", "m.bin", "dir/.DS_Store", "dir/n.bin")), root, "Mac.zip");
        check(mac.files == 2 && !new File(mac.dir, "__MACOSX").exists(), "macOS metadata skipped: " + mac.files);

        // the same name again gets a number
        Mods.Imported again = Mods.importZip(new ByteArrayInputStream(zip("k.bin")), root, "Flat.zip");
        check(again.dir.getName().equals("Flat 2"), "name taken: " + again.dir.getName());
        check(Mods.names(root).equals(Arrays.asList("Flat", "Flat 2", "Mac", "Single", "Vers", "Wrapped")), "list by name: " + Mods.names(root));
        check(new File(root.getPath()).list((d, n) -> n.startsWith(".")).length == 0, "no temporary folder left");

        // paths that leave the mod are refused and leave nothing behind
        for (String bad : new String[] {"../evil.bin", "a/../../evil.bin", "/abs.bin", "C:/win.bin", "a\\..\\..\\evil.bin"}) {
            int before = Mods.list(root).size();
            boolean refused = false;
            try { Mods.importZip(new ByteArrayInputStream(zip(bad)), root, "Bad.zip"); } catch (IOException e) { refused = true; }
            check(refused && Mods.list(root).size() == before, "refused: " + bad);
        }
        check(!new File(root, "evil.bin").exists() && !new File(tmp, "evil.bin").exists() && !new File(tmp, "mods/evil.bin").exists(), "nothing written outside");
        boolean empty = false;
        try { Mods.importZip(new ByteArrayInputStream(zip("only/")), root, "Empty.zip"); } catch (IOException e) { empty = true; }
        check(empty, "a zip with no files is refused");

        File full = new File(tmp, "full") { @Override public long getUsableSpace() { return Mods.KEEP_FREE; } };
        boolean noRoom = false;
        try { Mods.importZip(new ByteArrayInputStream(zip("a.bin")), full, "Full.zip"); } catch (IOException e) { noRoom = true; }
        check(noRoom && full.list().length == 0, "no room: refused, nothing left behind");

        // the overlay: the mods that are on, in order, as a ':' list; added after the Resolution choice's
        Set<String> off = new TreeSet<>(Collections.singleton("Flat 2"));
        String ov = Mods.overlay(root, off);
        check(!ov.contains("Flat 2") && ov.startsWith(new File(root, "Flat").getPath() + ":" + new File(root, "Mac").getPath()), "overlay: " + ov);
        check(Mods.on(root, off) == 5 && Mods.on(root, new TreeSet<>()) == 6, "count on");
        List<String> env = new ArrayList<>(Arrays.asList("A=1", "DM_ROMFS_OVERLAY=/pack/scene_res/720p", "B=2"));
        Mods.addTo(env, ov);
        check(env.get(1).equals("DM_ROMFS_OVERLAY=/pack/scene_res/720p:" + ov) && env.size() == 3, "appended to the scene overlay");
        List<String> env2 = new ArrayList<>(Collections.singletonList("A=1"));
        Mods.addTo(env2, ov);
        check(env2.equals(Arrays.asList("A=1", "DM_ROMFS_OVERLAY=" + ov)), "own line");
        List<String> env3 = new ArrayList<>(Collections.singletonList("A=1"));
        Mods.addTo(env3, "");
        check(env3.size() == 1, "nothing to add");

        // off list round trip
        check(Mods.decodeOff(Mods.encodeOff(off)).equals(off) && Mods.decodeOff("").isEmpty() && Mods.decodeOff(null).isEmpty(), "off list");

        check(Mods.countFiles(w.dir) == 2, "countFiles");
        Mods.remove(root, "Wrapped");
        Mods.remove(root, "../Flat");
        Mods.remove(root, ".");
        check(!new File(root, "Wrapped").exists() && new File(root, "Flat").isDirectory(), "remove one mod only");

        folders(tmp);

        File code = new File(tmp, "code/0400A3A01EE4C000");
        Mods.Imported mixed = Mods.importZip(new ByteArrayInputStream(zip("Other/exefs/main", "Other/exefs/main.sha256", "Other/romfs/data/a")), code, "Mixed.zip");
        check(Mods.codeMod(mixed.dir) && new File(mixed.dir, ".installation").isFile(), "code import identity");
        check(Mods.overlay(code, Set.of()).equals(new File(mixed.dir, "romfs").getPath()), "mixed mod overlays only romfs");
        String patch = "set/0011223344556677.ips32";
        Mods.Imported ips = Mods.importZip(new ByteArrayInputStream(zip("bundle/exefs_patches/" + patch)), code, "patch.zip");
        check(new File(ips.dir, "exefs_patches/" + patch).isFile(), "patch-only archive");
        check(Mods.overlay(code, Set.of(mixed.dir.getName())).isEmpty(), "pure code never becomes a data overlay");
        Mods.Imported combined = Mods.importZip(new ByteArrayInputStream(zip("bundle/contents/0400a3a01ee4c000/exefs/sdk",
                "bundle/exefs_patches/" + patch)), code, "combined.zip");
        check(new File(combined.dir, "exefs/sdk").isFile() && new File(combined.dir, "exefs_patches/" + patch).isFile(),
                "title-scoped modules and global patch sets stay together");
        check(!Mods.codeMod(a.dir) && !new File(a.dir, ".installation").exists(), "data-only import has no code metadata");
        File data = Mods.root(new File(tmp, "data"), "0400A3A01EE4C000");
        String path = "atmosphere/contents/0400a3a01ee4c000/romfs/Pack/a.bin";
        String foreign = "atmosphere/contents/0400A3A01EE4D000/romfs/Pack/other.bin";
        Mods.Imported scoped = Mods.importZip(new ByteArrayInputStream(zip(path, foreign)), data, "scoped.zip");
        File mount = new File(Mods.overlay(data, Set.of()));
        check(new File(mount, "Pack/a.bin").isFile() && !new File(mount, "Pack/other.bin").exists(), "overlay only the selected title's RomFS");
        check(!Mods.codeMod(scoped.dir) && !new File(scoped.dir, ".installation").exists(), "scoped data stays data only");
        try {
            Mods.importZip(new ByteArrayInputStream(zip(foreign)), data, "other.zip");
            check(false, "foreign title should not be imported");
        } catch (IOException expected) {
            check(Mods.list(data).size() == 1, "foreign title leaves no mod");
        }
        File overlays = Mods.root(new File(tmp, "overlays"), root.getName());
        Mods.importZip(new ByteArrayInputStream(zip("romfs/Tex/texture.bin")), overlays, "Tex.zip");
        File tex = new File(Mods.overlay(overlays, Set.of()));
        check(new File(tex, "Tex/texture.bin").isFile(), "folders inside romfs survive a matching zip name");
        String texture = "Tex/grass.bin", table = "System/Resource/ResourceSizeTable.Product.100";
        String prefix = "Graphics/romfs/";
        Mods.Imported pair = Mods.importZip(new ByteArrayInputStream(zip("Graphics/README.md", prefix + texture, prefix + table)), overlays, "Graphics.zip");
        File enabled = new File(Mods.overlay(overlays, Set.of(tex.getName())));
        check(enabled.equals(pair.dir) && hasEntry(enabled, texture, prefix + texture) && hasEntry(enabled, table, prefix + table),
                "a readme beside romfs leaves the texture and size table at their game paths");
        check(pair.files == 2 && Mods.countFiles(pair.dir) == pair.files, "the imported file count excludes the readme outside romfs");
        try {
            Mods.importZip(new ByteArrayInputStream(zip("README.txt", "romfs/")), overlays, "Empty.zip");
            check(false, "a readme alone is no payload");
        } catch (IOException expected) {
            check(Mods.list(overlays).size() == 2, "an empty romfs leaves no mod");
        }
        Mods.Imported small = Mods.importZip(new ByteArrayInputStream(zip(texture, table)), overlays, "Flat pair.zip");
        check(hasEntry(small.dir, texture, texture) && hasEntry(small.dir, table, table)
                && new File(small.dir, texture).length() < new File(enabled, texture).length(), "same paths in a flat zip keep smaller payloads");
        Mods.Imported flat = Mods.importZip(new ByteArrayInputStream(zip("README.txt", "romfs/a", "extra/b")), overlays, "Both.zip");
        check(hasEntry(flat.dir, "romfs/a", "romfs/a") && hasEntry(flat.dir, "extra/b", "extra/b") && flat.files == 3,
                "a second data folder keeps the entire zip");
        Mods.Imported inside = Mods.importZip(new ByteArrayInputStream(zip("RomFS/README", "RomFS/100/a")), overlays, "Numbers.zip");
        check(hasEntry(inside.dir, "README", "RomFS/README") && hasEntry(inside.dir, "100/a", "RomFS/100/a"),
                "a readme inside romfs is game data");
        Mods.deleteTree(tmp);
        System.out.println(fails == 0 ? "ok" : fails + " failures");
        System.exit(fails == 0 ? 0 : 1);
    }
}
