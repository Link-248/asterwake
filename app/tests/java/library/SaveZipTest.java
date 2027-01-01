package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.formats.*;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

/**
 * Saves without All files access (SaveZip) and a game whose file is gone (GameFile), on the JVM: where a backup goes, a backup written as a zip and read back, a
 * changed zip caught, Import's unpacking (zip slip and limits refused) and what it restores from, then a restore from an imported zip through SaveStore. Compiled
 * with SaveZip, SaveStore, PackZip, CopyPlan, GameFile, GameList and their dependencies. Prints "ok &lt;n&gt;".
 */
public final class SaveZipTest {
    private static int n;

    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
        n++;
    }

    static void write(File f, String s) throws IOException {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), s.getBytes(StandardCharsets.UTF_8));
    }

    static String read(File f) throws IOException { return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8); }

    static byte[] zip(String[][] entries) throws IOException {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        try (ZipOutputStream z = new ZipOutputStream(b)) {
            for (String[] e : entries) {
                z.putNextEntry(new ZipEntry(e[0]));
                if (e.length > 1) z.write(e[1].getBytes(StandardCharsets.UTF_8));
                z.closeEntry();
            }
        }
        return b.toByteArray();
    }

    static String refused(byte[] zip, File stage) {
        try {
            SaveZip.unpack(new ByteArrayInputStream(zip), stage);
            return null;
        } catch (IOException e) {
            return e.getMessage();
        }
    }

    public static void main(String[] args) throws Exception {
        BuildConfig.NX_PROFILES = "040074A01BF12000\tDonkey Kong Bananza\t22852\tabcdef012345\t458752 main=aa";
        File t = new File(".").getAbsoluteFile();
        where(t);
        roundTrip(t);
        direct(new File(t, "direct"));
        portable(new File(t, "portable"));
        labelledRefusals(new File(t, "refused"));
        emptyImport(new File(t, "empty-import"));
        unpacking(t);
        transfers(new File(t, "transfers"));
        prefixes(new File(t, "prefix"));
        zip64(new File(t, "zip64"));
        complete(new File(t, "complete"));
        gone();
        System.out.println("ok " + n);
    }

    static final String ID = "040077201BE50000";
    static final String OTHER = "040074A01BF12000";

    static void direct(File t) throws IOException {
        for (String layout : List.of("slot", "slot,system,other", "main", "main,device", "profile,profile_device", OTHER)) {
            File root = new File(t, layout), stage = new File(root, "stage"), live = new File(root, "live");
            String[] dirs = layout.split(",");
            String[][] entries = new String[dirs.length][];
            for (int i = 0; i < dirs.length; i++) entries[i] = new String[] {ID + "/" + dirs[i] + "/file.bin", "\0bytes " + i};
            SaveZip.unpack(new ByteArrayInputStream(zip(entries)), stage);
            SaveStore.Manifest original = SaveStore.scan(new File(stage, ID));
            SaveStore.restore(SaveZip.importRoot(stage, ID), live, new File(root, "backups"), "now");
            check(original.diff(SaveStore.scan(live)) == null && !SaveStore.device(live).exists(), "changed game folders " + layout);
        }
        File stage = new File(t, "picked"), live = new File(t, "first");
        write(new File(stage, ID + "/sub/file.bin"), "account");
        write(new File(stage, ID + "_device/sub/file.bin"), "shared");
        write(new File(live, "slot"), "first player");
        write(new File(SaveStore.device(live), "slot"), "device");
        SaveStore.Restored r = SaveStore.restore(SaveZip.importRoot(stage, ID), live, new File(t, "backups"), "now");
        check(read(new File(live, "sub/file.bin")).equals("account") && read(new File(SaveStore.device(live), "sub/file.bin")).equals("shared"),
                "paired folder replaces both parts for the first player");
        SaveStore.restore(r.before.dir, live, new File(t, "backups"), "undo");
        check(read(new File(live, "slot")).equals("first player") && read(new File(SaveStore.device(live), "slot")).equals("device"), "undo restores both");
        File raw = new File(t, "raw");
        for (String name : List.of("slot", "README.txt", "xattrs.tsv")) write(new File(raw, name), "game data");
        check(SaveStore.source(SaveZip.importRoot(raw, ID)).manifest.files == 3, "ordinary game files keep their names");
    }

    static void portable(File t) throws IOException {
        String user = "_user_0123456789abcdef0123456789abcdef";
        for (String kind : List.of("zip", "wrapped", "folder")) {
            File root = new File(t, kind), stage = new File(root, "stage"), backups = new File(root, "backups");
            File base = new File(root, "live/custom"), main = new File(base + user), device = SaveStore.device(base);
            SaveStore.Target target = new SaveStore.Target(base, main);
            String prefix = kind.equals("zip") ? "" : "20261228-120000/";
            String attrs = "saves/" + ID + "\tsecurity.selinux\t00\n"
                    + "saves/" + ID + "/main/slot.bin\tuser.org.d2rmobile.linked\t0100000000000000\n"
                    + "saves/" + OTHER + "/slot\tuser.some-name\t01\n";
            String[][] entries = {{prefix + "saves/" + ID + "/main/slot.bin", "progress"},
                    {prefix + "saves/" + ID + "_device/shared.bin", "shared"},
                    {prefix + "README.txt", "export"}, {prefix + "xattrs.tsv", kind.equals("zip") ? "" : attrs}};
            if (kind.equals("folder")) {
                // The folder picker copies the selected directory under its display name.
                for (String[] e : entries) write(new File(stage, e[0]), e[1]);
            } else SaveZip.unpack(new ByteArrayInputStream(zip(entries)), stage);
            if (kind.equals("folder")) {
                for (String extra : new String[]{"save", "save_device", "save.work", "save_device.work", "saves/" + ID + ".work", "saves/" + OTHER, "saves/" + OTHER + "_device"})
                    write(new File(stage, prefix + extra + "/slot"), "unrelated");
                write(new File(stage, prefix + "saves/" + ID + ".lock"), "");
            }
            write(new File(base, "slot"), "other player");
            write(new File(main, "slot"), "mine");
            write(new File(device, "shared.bin"), "ours");
            SaveStore.Backup old = SaveStore.backup(target, backups, "old");
            SaveStore.Manifest original = SaveStore.scan(backups);
            SaveStore.Restored r = SaveStore.restore(SaveZip.importRoot(stage, ID), target, backups, "now");
            check(read(new File(main, "main/slot.bin")).equals("progress") && read(new File(device, "shared.bin")).equals("shared")
                    && r.now.files == 2, kind + " only the game files");
            check(read(new File(base, "slot")).equals("other player"), "other account intact");
            check(original.sub("old").diff(SaveStore.source(old.dir).manifest) == null, "earlier backup still verifies");
            check(r.before != null && read(new File(r.before.dir, "main/slot")).equals("mine")
                    && read(new File(r.before.dir, "device/shared.bin")).equals("ours"), "both parts backed up first");
        }
    }

    static void labelledRefusals(File t) throws IOException {
        File live = new File(t, "live"), backups = new File(t, "backups");
        write(new File(live, "slot"), "mine");
        write(new File(SaveStore.device(live), "shared"), "ours");
        String a = ID + "/slot", b = OTHER + "/slot", main = "saves/" + a;
        int n = 0;
        for (String[][] bad : new String[][][] {
                {{b, "wrong"}}, {{"saves/" + b, "wrong"}}, {{"saves/" + ID + "_device/shared", "only device"}},
                {{a, "one"}, {b, "two"}}, {{a, "one"}, {OTHER + "_device/shared", "wrong device"}},
                {{"yesterday/" + main, "one"}, {"today/" + main, "two"}},
                {{"yesterday/" + a, "one"}, {"today/" + a, "two"}},
                {{"saves/" + ID + ".lock", ""}}, {{"saves/" + ID + ".work/slot", "uncommitted"}},
                {{main, "one"}, {"saves/" + ID + "_user_0123456789abcdef0123456789abcdef/slot", "another player"}},
                {{main, "one"}, {"saves/" + ID + ".pend1", "unfinished"}},
                {{"README.txt", "export"}, {"xattrs.tsv", ""}}, {{main, "slot"}, {"xattrs.tsv", "truncated"}},
                {{main, "slot"}, {"xattrs.tsv", "saves/" + ID + "_device\tuser.org.d2rmobile.guest-name\t41\n"}},
                {{main, "slot"}, {"xattrs.tsv", "saves/../elsewhere\tuser.other\t00\n"}},
                {{ID + "/.dm-case-1", "alias"}}, {{main, "slot"}, {main + SaveStore.MANIFEST, SaveStore.HEAD}}
        }) {
            File stage = new File(t, "bad" + n++);
            SaveZip.unpack(new ByteArrayInputStream(zip(bad)), stage);
            try { SaveZip.importRoot(stage, ID); check(false, "accepted ambiguous save " + stage); }
            catch (SaveZip.ImportError e) { check(e.getMessage().contains(ID), "explain which save is needed for " + stage); }
            catch (IOException e) { check(e.getMessage().contains("xattrs") || e.getMessage().contains("manifest") || e.getMessage().contains("outside"), "unexpected refusal " + e); }
        }
        check(refused(new byte[] {1, 2, 3}, new File(t, "raw")) != null, "a loose binary file is not an archive");
        File stage = new File(t, "unpaired");
        write(new File(stage, main), "slot");
        try { SaveStore.restore(SaveZip.importRoot(stage, ID), live, backups, "now"); check(false, "mismatched first player and device"); }
        catch (IOException e) { check(e.getMessage().contains("no device save"), "reason for missing pair"); }
        check(read(new File(live, "slot")).equals("mine") && read(new File(SaveStore.device(live), "shared")).equals("ours")
                && !SaveStore.pending(live) && !backups.exists(), "refusal leaves both saves untouched");
    }

    static void where(File t) {
        File app = new File(t, "Android/data/dev.nxnative.android/files"), shared = new File(t, "Switch2/save-backups/040074A01BF12000");
        check(SaveZip.appBackups(app, "040074A01BF12000").equals(new File(app, "save-backups/040074A01BF12000")), "the app's own backups folder");
        check(!SaveZip.export(shared, app, true), "a writable shared folder: backups go there");
        check(SaveZip.export(shared, app, false), "not writable (no All files access): export a zip");
        check(SaveZip.export(new File(app, "picked/0123456789abcdef/save-backups/040074A01BF12000"), app, true), "a folder inside app storage: export (it goes with the app)");
        new File(t, "Switch2").mkdirs();
        check(SaveZip.writable(shared) && !SaveZip.writable(new File("/nonexistent-root-xyz/a")), "writable: the nearest existing folder decides");
        check(SaveZip.zipName("040074A01BF12000", "20261108-101010").equals("save-040074A01BF12000-20261108-101010.zip"), "zip name");
    }

    static void roundTrip(File t) throws IOException {
        File save = new File(t, "rt/saves/040074A01BF12000"), backups = new File(t, "rt/backups");
        write(new File(save, "user/slot0.bin"), "slot zero");
        write(new File(save, "system.dat"), "system");
        new File(save, "empty").mkdirs();
        write(new File(SaveStore.device(save), "device.bin"), "device");
        SaveStore.Backup b = SaveStore.backup(save, backups, "20261108-101010");
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        SaveZip.write(b.dir, out);
        byte[] zip = out.toByteArray();
        check(SaveZip.check(new ByteArrayInputStream(zip), b.dir) == null, "the zip reads back as the backup: " + SaveZip.check(new ByteArrayInputStream(zip), b.dir));
        // the zip's entries: the manifest and the backup folder
        List<String> names = new ArrayList<>();
        try (ZipInputStream z = new ZipInputStream(new ByteArrayInputStream(zip))) { for (ZipEntry e; (e = z.getNextEntry()) != null; ) names.add(e.getName()); }
        check(names.contains("20261108-101010.manifest.tsv") && names.contains("20261108-101010/main/user/slot0.bin") && names.contains("20261108-101010/device/device.bin")
                && names.contains("20261108-101010/main/empty/"), "zip entries " + names);
        // a changed byte, a missing file
        byte[] bad = zip(new String[][] {{"20261108-101010.manifest.tsv", read(new File(backups, "20261108-101010.manifest.tsv"))}, {"20261108-101010/main/user/slot0.bin", "slot zerO"}});
        String d = SaveZip.check(new ByteArrayInputStream(bad), b.dir);
        check(d != null, "a changed zip is caught: " + d);
        check(SaveZip.check(new ByteArrayInputStream(zip(new String[][] {{"x/y", "z"}})), b.dir).contains("manifest"), "a zip without the manifest is caught");
        // import it into another save: unpacked, its manifest checked by SaveStore.source, restored
        File stage = new File(t, "rt/stage");
        SaveZip.unpack(new ByteArrayInputStream(zip), stage);
        File from = SaveZip.importRoot(stage, ID);
        check(from.equals(new File(stage, "20261108-101010")), "a backup zip: its folder, beside its manifest " + from);
        File other = new File(t, "rt/other/040074A01BF12000");
        write(new File(other, "old.bin"), "old");
        SaveStore.Restored r = SaveStore.restore(from, other, new File(t, "rt/other-backups"), "20261108-111111");
        check(read(new File(other, "user/slot0.bin")).equals("slot zero") && !new File(other, "old.bin").exists() && read(new File(SaveStore.device(other), "device.bin")).equals("device"),
                "restored from the imported zip, with the device save");
        check(r.before != null && new File(r.before.dir, "main/old.bin").isFile(), "the save it replaced was backed up first");
        // a damaged backup zip (the file changed, the manifest not): unpacked, then refused by SaveStore.source
        File stage2 = new File(t, "rt/stage2");
        SaveZip.unpack(new ByteArrayInputStream(bad), stage2);
        try {
            SaveStore.restore(SaveZip.importRoot(stage2, ID), other, new File(t, "rt/other-backups"), "20261108-121212");
            check(false, "a damaged backup is restored");
        } catch (IOException e) {
            check(e.getMessage().contains("does not match its manifest") && read(new File(other, "user/slot0.bin")).equals("slot zero"), "a damaged backup is refused, the save unchanged: " + e.getMessage());
        }
    }

    static void emptyImport(File t) throws IOException {
        File stage = new File(t, "picked"), empty = new File(stage, "save"), live = new File(t, "live"), backups = new File(t, "backups");
        check(new File(empty, "one/two").mkdirs(), "picked folders");
        write(new File(live, "slot"), "mine");
        SaveStore.Manifest before = SaveStore.scan(live);
        List<String> accepted = new ArrayList<>();
        if (refused(zip(new String[][] {{"one/"}, {"one/two/"}}), new File(t, "zip")) == null) accepted.add("folders-only zip");
        try { SaveZip.importRoot(stage, ID); accepted.add("picked folder"); } catch (IOException e) { check(e.getMessage().contains("no save files"), "empty folder explained"); }
        try { SaveStore.restore(empty, live, backups, "now"); accepted.add("restore"); } catch (IOException e) { check(e.getMessage().contains("no save files"), "restore explained"); }
        if (before.diff(SaveStore.scan(live)) != null) accepted.add("live save replaced");
        check(accepted.isEmpty(), "empty input reached " + accepted);
        check(!backups.exists() && !SaveStore.pending(live), "no backup or journal needed");
        File blank = new File(t, "blank");
        check(blank.mkdir(), "empty backup source");
        File b = SaveStore.backup(blank, new File(t, "exports"), "empty").dir;
        try { SaveZip.importRoot(b.getParentFile(), ID); check(false, "the manifest alone is not a save"); } catch (IOException e) { n++; }
        write(new File(SaveStore.device(empty), "flag"), "");
        File from = SaveZip.importRoot(stage, ID);
        check(SaveStore.source(from).manifest.files == 1, "a zero-byte file in the device part counts");
        write(new File(empty, "one/two/flag"), "");
        check(SaveStore.source(SaveZip.importRoot(stage, ID)).manifest.files == 2, "a nested zero-byte file counts");
    }

    // A complete first member alone is a legal stopping point for ZipInputStream.
    static byte[] firstMember(byte[] zip) {
        for (int i = 4; i + 3 < zip.length; i++)
            if (zip[i] == 'P' && zip[i + 1] == 'K' && zip[i + 2] == 3 && zip[i + 3] == 4) return java.util.Arrays.copyOf(zip, i);
        throw new AssertionError("zip needs two members");
    }

    static void transfers(File t) throws IOException {
        File save = new File(t, "original");
        write(new File(save, "slot"), "progress");
        SaveStore.Backup b = SaveStore.backup(save, new File(t, "exports"), "today");
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        SaveZip.write(b.dir, out);
        String mf = read(new File(t, "exports/today.manifest.tsv"));
        byte[] pair = zip(new String[][] {{"main/save", "progress"}, {"device/shared", "device"}});
        int i = 0;
        List<Integer> accepted = new ArrayList<>();
        byte[] shortDirectory = java.util.Arrays.copyOf(pair, pair.length - 23);
        byte[] wrongCount = pair.clone();
        wrongCount[pair.length - 12] = 1;
        byte[] wrongOffset = pair.clone();
        wrongOffset[pair.length - 6]++;
        for (byte[] bad : new byte[][] {firstMember(out.toByteArray()), firstMember(pair), shortDirectory, wrongCount, wrongOffset,
                zip(new String[][] {{"today.manifest.tsv", mf}, {"yesterday/main/slot", "progress"}}),
                zip(new String[][] {{"today.manifest.tsv", "# nxnative sav"}, {"today/main/slot", "progress"}}),
                zip(new String[][] {{"other/today.manifest.tsv", mf}, {"slot", "x"}}),
                zip(new String[][] {{"today.manifest.tsv", mf.replace("files\t1", "files\t2")}, {"today/main/slot", "progress"}}),
                zip(new String[][] {{"today.manifest.tsv", mf.replace("bytes\t8", "bytes\t18")}, {"today/main/slot", "progress"}})}) {
            File root = new File(t, "cut" + i++), stage = new File(root, "stage"), live = new File(root, "live"), backups = new File(root, "backups");
            write(new File(live, "slot"), "mine");
            try {
                SaveZip.unpack(new ByteArrayInputStream(bad), stage);
                SaveStore.restore(SaveZip.importRoot(stage, ID), live, backups, "before");
                accepted.add(i);
            } catch (IOException e) {
                check(read(new File(live, "slot")).equals("mine") && !backups.exists() && !SaveStore.pending(live), "the save stays intact");
            }
        }
        check(accepted.isEmpty(), "accepted incomplete inputs " + accepted);
        File stage = new File(t, "pair");
        SaveZip.unpack(new ByteArrayInputStream(pair), stage);
        File from = SaveZip.importRoot(stage, ID);
        check(from.toPath().startsWith(stage.toPath()) && read(new File(from, "save")).equals("progress")
                && read(new File(SaveStore.device(from), "shared")).equals("device"), "both parts stay inside staging");
        File nested = new File(t, "wrapper");
        SaveZip.unpack(new ByteArrayInputStream(zip(new String[][] {{"dir/today.manifest.tsv", mf}, {"dir/today/main/slot", "progress"}})), nested);
        check(SaveStore.source(SaveZip.importRoot(nested, ID)).manifest.files == 1, "wrapped backup keeps its manifest");
        File title = new File(t, "title");
        write(new File(title, ID + "/today.manifest.tsv"), mf);
        write(new File(title, ID + "/today/main/slot"), "progress");
        check(SaveStore.source(SaveZip.importRoot(title, ID)).manifest.files == 1, "a single backup inside its title folder still verifies");
        try { SaveZip.importRoot(title, OTHER); check(false, "wrong title wrapped around a backup"); }
        catch (SaveZip.ImportError expected) { check(expected.getMessage().contains(OTHER), "expected title in picker message"); }
        File top = new File(t, "stage");
        write(new File(top, "data"), "slot");
        write(new File(SaveStore.device(top), "notes"), "mine");
        try { SaveZip.importRoot(top, ID); check(false, "neighbour would be imported as the device"); }
        catch (IOException expected) { check(read(new File(SaveStore.device(top), "notes")).equals("mine"), "unrelated sibling stays"); }
        File raw = new File(t, "raw");
        SaveZip.unpack(new ByteArrayInputStream(zip(new String[][] {{"p/main/x", "slot"}, {"p_device/d", "paired"}})), raw);
        File chosen = SaveZip.importRoot(raw, ID);
        check(chosen.equals(new File(raw, "p")) && read(new File(SaveStore.device(chosen), "d")).equals("paired"),
                "an explicit pair survives a slot folder named main");
        File shared = new File(t, "case");
        SaveZip.unpack(new ByteArrayInputStream(zip(new String[][] {{"p/x", "slot"}, {"P_DEVICE/d", "paired"}})), shared);
        if (new File(shared, "p_device").isDirectory())
            check(SaveZip.importRoot(shared, ID).equals(new File(shared, "p")), "a case-insensitive device sibling");
        write(new File(nested, "dir/second/slot"), "another save");
        try { SaveZip.importRoot(nested, ID); check(false, "do not silently choose between two saves"); }
        catch (IOException expected) { check(read(new File(nested, "dir/second/slot")).equals("another save"), "the other save stays"); }
        File hand = new File(t, "hand");
        SaveZip.unpack(new ByteArrayInputStream(zip(new String[][] {{"backup/slot", "mine"}, {"backup/notes.manifest.tsv", "notes"}})), hand);
        check(read(new File(SaveZip.importRoot(hand, ID), "notes.manifest.tsv")).equals("notes"), "a hand backup can contain its own manifest");
    }

    // A ZIP64 footer can also describe a small archive. Keep this check small enough for every run.
    static void zip64(File t) throws IOException {
        byte[] zip = zip(new String[][] {{"slot", "one"}});
        int end = zip.length - 22;
        java.nio.ByteBuffer src = java.nio.ByteBuffer.wrap(zip).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        java.nio.ByteBuffer b = java.nio.ByteBuffer.allocate(zip.length + 76).order(src.order());
        b.put(zip, 0, end).putInt(0x06064b50).putLong(44).putShort((short)45).putShort((short)45).putLong(0);
        b.putLong(1).putLong(1).putLong(src.getInt(end + 12)).putLong(src.getInt(end + 16));
        b.putInt(0x07064b50).putInt(0).putLong(end).putInt(1).put(zip, end, 22);
        check(SaveZip.unpack(new ByteArrayInputStream(b.array()), new File(t, "full")) == 1, "complete ZIP64");
        byte[] cut = java.util.Arrays.copyOf(b.array(), b.capacity() - 1);
        System.arraycopy(b.array(), end, cut, end - 1, 76 + 22);
        check(refused(cut, new File(t, "cut")) != null, "missing directory byte in ZIP64");
        for (int i : new int[] {24, 32, 36, 40, 48, 64}) {
            byte[] damaged = b.array().clone();
            damaged[end + i]++;
            check(refused(damaged, new File(t, "bad" + i)) != null, "wrong ZIP64 field at " + i);
        }
    }

    static void prefixes(File t) throws IOException {
        byte[] archive = zip(new String[][] {{"slot", "zero"}, {"sub/slot", "one"}});
        File s = new File(t, "stage");
        for (int i = 0; i < archive.length; i++) {
            try { SaveZip.unpack(new ByteArrayInputStream(archive, 0, i), s); check(false, "accepted zip cut at " + i); }
            catch (IOException expected) { n++; }
            SaveStore.deleteTree(s);
        }
        for (int limit : new int[] {1, archive.length}) {
            ByteArrayInputStream stalled = new ByteArrayInputStream(archive) {
                int zeros;
                @Override public int read(byte[] b, int off, int len) {
                    if (len == 0 || pos < limit) return super.read(b, off, Math.min(len, limit - pos));
                    if (++zeros > 1) throw new AssertionError("kept reading a stalled zip");
                    return 0;
                }
            };
            try { SaveZip.unpack(stalled, new File(t, "stall" + limit)); check(false, "accepted a stalled zip"); }
            catch (IOException expected) { n++; }
        }
        check(SaveZip.unpack(new ByteArrayInputStream(archive) {
            @Override public int read(byte[] b, int off, int len) { return super.read(b, off, Math.min(len, 1)); }
        }, s) == 2, "one byte per read");
        write(new File(s, "manual/notes.manifest.tsv"), "notes");
        write(new File(s, "manual/notes/text"), "keep");
        check(SaveZip.importRoot(s, ID).equals(s), "do not select a nested notes folder instead of the save");
    }

    static void complete(File t) throws IOException {
        // The end record may wrap at the tail of the buffer, followed by a full-length zip comment.
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] content = new byte[192 * 1024];
        new java.util.Random(1234).nextBytes(content);
        try (ZipOutputStream z = new ZipOutputStream(out)) {
            z.setComment("x".repeat(65535));
            z.putNextEntry(new ZipEntry("slot"));
            z.write(content);
        }
        File big = new File(t, "big");
        check(SaveZip.unpack(new ByteArrayInputStream(out.toByteArray()), big) == 1 &&
                java.util.Arrays.equals(Files.readAllBytes(new File(big, "slot").toPath()), content), "complete zip with long comment");
        check(refused(java.util.Arrays.copyOf(out.toByteArray(), out.size() - 1), new File(t, "short")) != null, "missing zip tail");

        // The first backup format predates layout and totals. It stores the files directly in the named folder.
        File first = new File(t, "first"), from = new File(first, "old");
        write(new File(from, "slot"), "early");
        write(new File(first, "old.manifest.tsv"), "# nxnative save backup 1\nf\t" + SaveStore.sha256(new File(from, "slot")) + "\t5\tslot\n");
        File next = new File(t, "live");
        SaveStore.restore(SaveZip.importRoot(first, ID), next, new File(t, "backups"), "now");
        check(read(new File(next, "slot")).equals("early"), "first layout complete without totals");
    }

    static void unpacking(File t) throws IOException {
        int k = 0;
        for (String bad : new String[] {"../evil", "a/../../evil", "/abs", "a\\b", "C:/x", "a//b", "./a"}) {
            File st = new File(t, "slip" + k++);
            String why = refused(zip(new String[][] {{"ok.txt", "1"}, {bad, "x"}}), st);
            check(why != null && why.contains("outside"), "zip slip refused: " + bad + " → " + why);
            check(!new File(t, "evil").exists(), "nothing written outside");
        }
        check(refused(zip(new String[][] {}), new File(t, "empty")) != null, "an empty zip is refused");
        // plain save zips
        File s1 = new File(t, "plain1");
        SaveZip.unpack(new ByteArrayInputStream(zip(new String[][] {{"slot0.bin", "a"}, {"sub/x", "b"}})), s1);
        check(SaveZip.importRoot(s1, ID).equals(s1), "files at the top: the zip is the save");
        File s2 = new File(t, "plain2");
        SaveZip.unpack(new ByteArrayInputStream(zip(new String[][] {{"040074A01BF12000/slot0.bin", "a"}})), s2);
        check(SaveZip.importRoot(s2, "040074A01BF12000").equals(new File(s2, "040074A01BF12000")), "one top folder: that folder");
        File s3 = new File(t, "plain3");
        SaveZip.unpack(new ByteArrayInputStream(zip(new String[][] {{"040074A01BF12000/slot0.bin", "a"}, {"040074A01BF12000_device/d.bin", "d"}})), s3);
        File r3 = SaveZip.importRoot(s3, "040074A01BF12000");
        check(r3.equals(new File(s3, "040074A01BF12000")) && SaveStore.device(r3).isDirectory(), "a save and its device save: the save, the device save beside it");
        File s4 = new File(t, "plain4");
        SaveZip.unpack(new ByteArrayInputStream(zip(new String[][] {{"b/main/slot0.bin", "a"}, {"b/device/d.bin", "d"}, {"b/main/0000000000000001/slot", "slot"}})), s4);
        File r4 = SaveZip.importRoot(s4, ID);
        check(read(new File(r4, "slot0.bin")).equals("a") && read(new File(SaveStore.device(r4), "d.bin")).equals("d"), "a backup folder without its manifest: main/ and device/ laid out as a save " + r4);
        check(read(new File(r4, "0000000000000001/slot")).equals("slot"), "a slot within a backup is not another game");
    }

    static final class G implements GameList.View {
        final String id, dir;
        G(String id, String dir) { this.id = id; this.dir = dir; }
        public String titleId() { return id; }
        public String gameDir() { return dir; }
        public long used() { return 0; }
    }

    static void gone() {
        check(GameFile.goneText("Game.nup").equals("The game file is gone: Game.nup. Pick it again, or remove the game."), "the gone sentence");
        check(GameFile.gone(false, true) && !GameFile.gone(true, true) && !GameFile.gone(false, false), "gone: not there where the app may read; unknown without access");
        check(GameFile.relinkProblem("040074A01BF12000", "DKB", "040074A01BF12000", "New.nup") == null, "the same title: relinked");
        check(GameFile.relinkProblem("040074A01BF12000", "DKB", "040074a01bf12000", "New.nup") == null, "title IDs in either case");
        check(GameFile.relinkProblem("040074A01BF12000", "DKB", "0400C3F00006E000", "Other.nup").contains("another game"), "another title: refused");
        check(GameFile.relinkProblem("040074A01BF12000", "DKB", null, "x").contains("not a game"), "no title: refused");
        List<G> l = List.of(new G("A", "/a/one.nup"), new G("A", "/a/two.nup"));
        check(GameFile.index(l, "/a/two.nup") == 1 && GameFile.index(l, "/a/three.nup") == -1, "the card to relink");
        // a remembered pack folder that is gone: the search's pack, else the app's packs/<id>; never the gone one
        String app = "/data/files/packs/A";
        check(GameFile.packFix("/sd/old-pack", true, null, app) == null, "a pack that is there: unchanged");
        check(GameFile.packStays(true, null, true) && GameFile.packStays(true, "dev.x.one", false) && !GameFile.packStays(true, "dev.x.one", true) && !GameFile.packStays(false, null, false),
                "a pack in another app's storage stays only while this app has none of its own");
        check(GameFile.packFix("/sd/old-pack", false, app, app).equals(app), "gone: the app's pack the search found");
        check(GameFile.packFix("/sd/old-pack", false, "/sd/A-work/android-pack", app).equals("/sd/A-work/android-pack"), "gone: another pack the search found");
        check(GameFile.packFix("/sd/old-pack", false, null, app).equals(app), "gone, none found: the app's packs/<id>, where Prepare puts one");
        check(GameFile.packFix(app, false, null, app) == null && GameFile.packFix("/sd/old-pack", false, "/sd/old-pack", app).equals(app), "never the gone folder itself");
        // a picked save folder that is gone
        check(GameFile.saveGone("/sd/saves/A", false, true), "picked, not there: gone");
        check(!GameFile.saveGone("/sd/saves/A", true, true) && !GameFile.saveGone(null, false, true) && !GameFile.saveGone("/sd/saves/A", false, false),
                "there, not picked, or not to be told without access: not gone");
        check(GameFile.saveGoneText("A").equals("The save folder A is gone. Use the app's save, or pick the folder again."), "the save sentence");
        // a save folder the app cannot use (made or replaced outside it): the start stops instead of playing an empty folder of its own
        check(GameFile.saveLocked(true, false, true) && GameFile.saveLocked(true, true, false) && GameFile.saveLocked(true, false, false), "there, not listable or not writable: locked");
        check(!GameFile.saveLocked(true, true, true) && !GameFile.saveLocked(false, false, false), "usable, or not there (made by the start): not locked");
        check(GameFile.saveLockedText("/sd/saves/A").startsWith("The save folder /sd/saves/A is there, but this app cannot read or write it") && GameFile.saveLockedText("A").contains("Import save"), "the locked sentence");
    }
}
