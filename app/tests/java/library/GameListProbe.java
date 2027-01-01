package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.formats.*;
import dev.nxnative.android.home.PartText;
import dev.nxnative.android.settings.Profile;
import static dev.nxnative.android.settings.ProfileTest.GENERAL;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Home's list on the JVM (no Android): one card per game (GameList: the same file by any spelling or link, the same title and build, collapsing an older list's
 * duplicates) and the build check of a pack against a dump (BuildCheck: a folder and the .nup made from it, the build IDs that differ, a missing update, a build
 * the app does not support). Run by app/tests/test_android_gamelist.py.
 * <ul>
 * <li>{@code <repo> <scratch folder> <python>}: makes two dump folders and .nup files of them (nup_pack.py --raw), then every case; prints "ok &lt;n&gt;" and exits 0,
 *     or the first failure and exits 1</li>
 * <li>{@code real <file.nup> <scratch folder> <title ID> <version> <module=build ID>...}: BuildCheck.build of a pack with those build rows against a real .nup
 *     (read only); prints "real ok" when the check passes, else its detail and exits 1</li>
 * </ul>
 */
public final class GameListProbe {
    private static int n;

    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
        n++;
    }

    public static final String FIX_TID = "0100000000AB0000";

    public static void write(File f, byte[] b) throws IOException {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), b);
    }

    public static void write(File f, String s) throws IOException { write(f, s.getBytes(StandardCharsets.UTF_8)); }

    /** An NSO-like file: NSO0 and a build ID at 0x40 (byte i = seed * 31 + i), then a body */
    static byte[] nso(int seed, int size) {
        byte[] b = new byte[size];
        b[0] = 'N'; b[1] = 'S'; b[2] = 'O'; b[3] = '0';
        for (int i = 0; i < 32; i++) b[0x40 + i] = (byte) (seed * 31 + i);
        for (int i = 0x100; i < size; i++) b[i] = (byte) (i * 7 + seed);
        return b;
    }

    public static String id(int seed) {
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < 16; i++) s.append(String.format("%02x", (seed * 31 + i) & 0xff));
        return s.toString();
    }

    static byte[] npdm(String tid) {
        long id = Long.parseUnsignedLong(tid, 16);
        byte[] b = new byte[0x100];
        b[0] = 'M'; b[1] = 'E'; b[2] = 'T'; b[3] = 'A';
        b[0x70] = (byte) 0x80;
        b[0x74] = 0x20;
        b[0x80] = 'A'; b[0x81] = 'C'; b[0x82] = 'I'; b[0x83] = '0';
        for (int i = 0; i < 8; i++) b[0x90 + i] = (byte) (id >>> (8 * i));
        return b;
    }

    /** A dump folder: base (main seed 1, sdk seed 3) and update 65536 (main updMain, sdk seed 3), each with a RomFS file */
    public static File dump(File d, int updMain) throws IOException {
        write(new File(d, "base/exefs/main"), nso(1, 4096));
        write(new File(d, "base/exefs/sdk"), nso(3, 4096));
        write(new File(d, "base/exefs/main.npdm"), npdm(FIX_TID));
        write(new File(d, "base/romfs/a.txt"), "base\n");
        write(new File(d, "updates/65536/exefs/main"), nso(updMain, 5000));
        write(new File(d, "updates/65536/exefs/sdk"), nso(3, 4096));
        write(new File(d, "updates/65536/exefs/main.npdm"), npdm(FIX_TID));
        write(new File(d, "updates/65536/romfs/b.txt"), "update\n");
        return d;
    }

    static final String FIX2 = "0100000000AC0000";   // a game whose one supported build is its base, "1.8.0" (main seed 11), as Mario Kart World

    /** One version's files of a dump: exefs (main of this seed, sdk seed 3, main.npdm of tid) when main >= 0, a RomFS file when romfs */
    public static void version(File dir, String tid, int main, boolean romfs) throws IOException {
        if (main >= 0) {
            write(new File(dir, "exefs/main"), nso(main, 4096 + main));
            write(new File(dir, "exefs/sdk"), nso(3, 4096));
            write(new File(dir, "exefs/main.npdm"), npdm(tid));
        }
        if (romfs) write(new File(dir, "romfs/Shader/x.txt"), "romfs of " + dir.getName() + "\n");
    }

    /**
     * The three layouts (DumpLayout), each as a folder and as a .nup of it: the base alone, an update alone that carries the whole game, both; an update with its
     * own code and the base's RomFS; the build Prepare starts from found by its build IDs wherever it is; another version refused with what it holds and the
     * supported build's display version
     */
    static void layouts(File repo, File run, String python) throws Exception {
        File root = new File(run, "layouts");
        File stage = new File(root, "stage");
        write(new File(stage, "exefs/main"), nso(2, 4096));
        write(new File(stage, "exefs/sdk"), nso(3, 4096));
        write(new File(stage, "stage.json"), ("{\"title\":\"" + FIX_TID + "\",\"profile\":\"v65536\",\"volumes\":[10,20]}").getBytes());
        File first = new File(root, "game.ZIP.001");
        write(first, new byte[10]);
        check(!Pack.isDump(stage), "missing second volume");
        write(new File(root, "game.ZIP.002"), new byte[20]);
        check(Pack.isDump(stage) && FIX_TID.equals(Pack.titleIdOf(stage)), "registered split pair");
        check(DumpLayout.path(stage, 65536, "romfs").equals(first.getAbsolutePath() + "/romfs"), "split virtual root");
        write(new File(stage, "exefs/sdk"), nso(9, 4096));
        check(DumpLayout.find(stage, true).error != null, "no split build override");
        write(new File(stage, "exefs/sdk"), nso(3, 4096));
        write(new File(root, "other.zip.001"), new byte[10]);
        write(new File(root, "other.zip.002"), new byte[20]);
        check(!Pack.isDump(stage), "ambiguous pair");
        // FIX2 1.8.0 as the base alone (the supported build is version 0)
        File baseOnly = new File(root, "base-only");
        version(new File(baseOnly, "base"), FIX2, 11, true);
        // FIX2 1.8.1 as an update alone that carries the whole game (no base), and as base + update
        File updOnly = new File(root, "update-only");
        version(new File(updOnly, "updates/65537"), FIX2, 12, true);
        File both = new File(root, "both");
        version(new File(both, "base"), FIX2, 10, true);
        version(new File(both, "updates/65537"), FIX2, 12, true);
        // FIX2 1.8.0's code in an update package with the base's RomFS: found by its build, not by its version number
        File codeInUpd = new File(root, "code-in-update");
        version(new File(codeInUpd, "base"), FIX2, 10, true);
        version(new File(codeInUpd, "updates/65537"), FIX2, 11, false);
        // FIX_TID's supported update 65536 alone
        File fixUpd = new File(root, "fix-update-only");
        write(new File(fixUpd, "updates/65536/exefs/main"), nso(2, 5000));
        write(new File(fixUpd, "updates/65536/exefs/sdk"), nso(3, 4096));
        write(new File(fixUpd, "updates/65536/exefs/main.npdm"), npdm(FIX_TID));
        write(new File(fixUpd, "updates/65536/romfs/b.txt"), "update\n");

        for (File folder : new File[] {baseOnly, updOnly, both, codeInUpd, fixUpd}) {
            File nupFile = nup(repo, folder, alone(root, folder), python);
            for (File d : new File[] {folder, nupFile}) {
                String tag = d.getName();
                check(Pack.titleIdOf(d).equals(folder == fixUpd ? FIX_TID : FIX2), tag + ": title ID " + Pack.titleIdOf(d));
                DumpLayout.Found f = DumpLayout.find(d);
                List<Long> vs = DumpLayout.versions(d);
                if (folder == baseOnly) {
                    check(vs.equals(List.of(0L)) && f.error == null && f.version == 0 && f.buildIds.get("main").startsWith(id(11)), tag + ": base only " + vs + " " + f.error);
                    check(DumpLayout.path(d, 0, "romfs").endsWith(Nup.isNup(d) ? ".nup:base/romfs" : "base/romfs"), tag + ": base romfs " + DumpLayout.path(d, 0, "romfs"));
                    check(Pack.isDump(d), tag + ": base only is a dump");
                } else if (folder == updOnly) {
                    check(vs.equals(List.of(65537L)) && Pack.isDump(d), tag + ": update only " + vs);
                    // said plainly (no build IDs in the main text: they are in detail, for Details), and Try anyway can take it
                    check(f.error != null && f.version < 0 && f.otherBuild && f.error.contains("prepared on this device is 1.8.0") && f.error.contains("update 65537")
                            && !f.error.contains(id(12).substring(0, 16)) && f.detail.contains("update 65537 (main " + id(12).substring(0, 16))
                            && f.detail.contains("1.8.0 (the base game, version 0, main " + id(11).substring(0, 16)), tag + ": another version, said plainly: " + f.error + " | " + f.detail);
                    DumpLayout.Found any = DumpLayout.find(d, true);
                    check(any.error == null && any.untested && any.version == 65537 && any.build < 0 && any.buildIds.get("main").startsWith(id(12)),
                            tag + ": Try anyway takes the newest version, untested: " + any.error);
                    check(DumpLayout.path(d, 65537, "romfs").endsWith(Nup.isNup(d) ? ".nup:update/65537/romfs" : "updates/65537/romfs"), tag + ": its own romfs");
                } else if (folder == both) {
                    check(vs.equals(List.of(0L, 65537L)) && f.error != null && f.detail.contains("the base (main " + id(10).substring(0, 16)) && f.error.contains("update 65537"), tag + ": " + f.error);
                } else if (folder == codeInUpd) {
                    check(f.error == null && f.version == 65537 && f.buildIds.get("main").startsWith(id(11)), tag + ": the build in an update package: " + f.error);
                    check(DumpLayout.path(d, 65537, "romfs").endsWith(Nup.isNup(d) ? ".nup:base/romfs" : "base/romfs") && DumpLayout.hasRomfs(d, 65537),
                            tag + ": no RomFS of its own: the base's " + DumpLayout.path(d, 65537, "romfs"));
                    check(DumpLayout.path(d, 65537, "exefs/main").endsWith(Nup.isNup(d) ? ".nup:update/65537/exefs/main" : "updates/65537/exefs/main"), tag + ": its own code");
                    // a pack of that build, version 65537, fits it and is supported (the profile's row is version 0: same build IDs)
                    Pack p = pack(new File(run, "pack-" + tag), FIX2, "65537", "main=" + id(11), "sdk=" + id(3));
                    BuildCheck.Result r = BuildCheck.build(p, d);
                    check(r.ok(), tag + ": pack of the build in an update: " + r.kind + " " + r.detail);
                } else {
                    check(vs.equals(List.of(65536L)) && f.error == null && f.version == 65536, tag + ": supported update alone: " + f.error);
                    Pack p = pack(new File(run, "pack-" + tag), FIX_TID, "65536", "main=" + id(2), "sdk=" + id(3));
                    check(BuildCheck.build(p, d).ok(), tag + ": its pack fits");
                    check((FIX_TID + ":65536:" + id(2)).equals(BuildCheck.gameKey(d, FIX_TID)), tag + ": key " + BuildCheck.gameKey(d, FIX_TID));
                }
            }
        }
        sameBuildOtherVersion(repo, run, python, root, updOnly, both);
        // not a dump: an empty folder, a one-version folder
        File empty = new File(root, "empty");
        empty.mkdirs();
        check(DumpLayout.find(empty).error.contains("not a dump folder") && !Pack.isDump(empty), "empty folder");
        File one = new File(root, "one-version");
        version(one, FIX2, 11, true);
        check(DumpLayout.find(one).error.contains("one version's folder") && !Pack.isDump(one), "one-version folder: " + DumpLayout.find(one).error);
        // OunceCake's unflattened layout: each version's package at program/0/ (code-in-update's case); a Switch 2 Edition's program/1 is not read
        File ounce = new File(root, "ouncecake");
        version(new File(ounce, "base/program/0"), FIX2, 10, true);
        version(new File(ounce, "updates/65537/program/0"), FIX2, 11, false);
        version(new File(ounce, "updates/65537/program/1"), "0400000000AC0001", 13, true);
        DumpLayout.Found of = DumpLayout.find(ounce);
        check(Pack.isDump(ounce) && Pack.titleIdOf(ounce).equals(FIX2) && DumpLayout.versions(ounce).equals(List.of(0L, 65537L)), "ouncecake: a dump " + DumpLayout.versions(ounce));
        check(of.error == null && of.version == 65537 && of.buildIds.get("main").startsWith(id(11)), "ouncecake: the build in program/0: " + of.error);
        check(DumpLayout.path(ounce, 65537, "exefs/main").endsWith("updates/65537/program/0/exefs/main".replace('/', File.separatorChar)), "ouncecake: its code " + DumpLayout.path(ounce, 65537, "exefs/main"));
        check(DumpLayout.path(ounce, 65537, "romfs").endsWith("base/program/0/romfs".replace('/', File.separatorChar)), "ouncecake: the base's RomFS " + DumpLayout.path(ounce, 65537, "romfs"));
        Pack op = pack(new File(run, "pack-ouncecake"), FIX2, "65537", "main=" + id(11), "sdk=" + id(3));
        check(BuildCheck.build(op, ounce).ok(), "ouncecake: its pack fits");
        check(op.romfs(ounce) != null && op.romfs(ounce).getPath().endsWith("base/program/0/romfs".replace('/', File.separatorChar)), "ouncecake: the RomFS without pack.tsv's " + op.romfs(ounce));
    }

    /**
     * A build is its code, not its version number (Mario Kart World "1.8.1" that is 1.8.0's code): a dump whose modules have the supported build's IDs under
     * another version number is that build. Prepare starts from it (DumpLayout.find, with the profile build it is), and the 1.8.0 pack (version 0) plays it as it
     * is: the card's build check passes and the RomFS is that version's (its own, else the base's). Another build ID under any number is still refused
     */
    /** A folder dump's .nup, in a folder of its own: .nup files of one game beside each other find each other (an update .nup, a DLC), and these fixtures are not parts of one game */
    static File alone(File root, File folder) {
        File d = new File(root, "nup-" + folder.getName());
        d.mkdirs();
        return new File(d, folder.getName() + ".nup");
    }

    static void sameBuildOtherVersion(File repo, File run, String python, File root, File otherCode, File otherBoth) throws Exception {
        Pack v0 = pack(new File(run, "pack-v0"), FIX2, "0", "main=" + id(11), "sdk=" + id(3));
        // "1.8.1" alone: an update package with 1.8.0's modules and its own RomFS
        File alone = new File(root, "same-code-update");
        version(new File(alone, "updates/65538"), FIX2, 11, true);
        // "1.8.1" over a base: 1.8.0's base and an update with the same modules and its own RomFS
        File over = new File(root, "same-code-over-base");
        version(new File(over, "base"), FIX2, 11, true);
        version(new File(over, "updates/65538"), FIX2, 11, true);
        // the same, with no RomFS of its own: the base's
        File noRomfs = new File(root, "same-code-no-romfs");
        version(new File(noRomfs, "base"), FIX2, 11, true);
        version(new File(noRomfs, "updates/65538"), FIX2, 11, false);
        for (File folder : new File[] {alone, over, noRomfs}) {
            File nupFile = nup(repo, folder, alone(root, folder), python);
            for (File d : new File[] {folder, nupFile}) {
                String tag = d.getName();
                DumpLayout.Found f = DumpLayout.find(d);
                check(f.error == null && f.version == 65538 && f.build == 0 && f.buildIds.get("main").startsWith(id(11)), tag + ": Prepare takes it as 1.8.0: " + f.error + " v" + f.version + " b" + f.build);
                check(DumpLayout.versionWith(d, BuildCheck.builds(v0)) == 65538 && v0.gameVersion(d).equals("65538"), tag + ": the pack's build is version " + v0.gameVersion(d));
                BuildCheck.Result r = BuildCheck.build(v0, d);
                check(r.ok(), tag + ": the 1.8.0 pack plays it, no rebuild: " + r.kind + " " + r.detail);
                String romfs = v0.romfsPath(d), want = folder == noRomfs ? (Nup.isNup(d) ? ".nup:base/romfs" : "base/romfs") : (Nup.isNup(d) ? ".nup:update/65538/romfs" : "updates/65538/romfs");
                check(romfs != null && romfs.endsWith(want), tag + ": its RomFS " + romfs + ", want …" + want);
                check(BuildCheck.mod(d, v0.gameVersion(d), "main").label.contains("65538"), tag + ": the code read is the update's");
            }
        }
        // another build ID: refused under any version number (fixed-address cuts never run on another build)
        for (File folder : new File[] {otherCode, otherBoth}) {
            for (File d : new File[] {folder, alone(root, folder)}) {
                String tag = d.getName();
                check(DumpLayout.versionWith(d, BuildCheck.builds(v0)) < 0 && v0.gameVersion(d).equals("0"), tag + ": another build is not the pack's");
                BuildCheck.Result r = BuildCheck.build(v0, d);
                check(!r.ok() && (r.kind == BuildCheck.Kind.OTHER_BUILD || r.kind == BuildCheck.Kind.MISSING), tag + ": refused: " + r.kind + " " + r.detail);
                DumpLayout.Found f = DumpLayout.find(d);
                check(f.error != null && f.error.contains("prepared on this device is") && f.version < 0, tag + ": Prepare refuses: " + f.error);
            }
        }
        // the same main under another number but another sdk: another build, refused
        File mixed = new File(root, "same-main-other-sdk");
        version(new File(mixed, "updates/65538"), FIX2, 11, true);
        write(new File(mixed, "updates/65538/exefs/sdk"), nso(5, 4096));
        File mixedNup = nup(repo, mixed, new File(root, "same-main-other-sdk.nup"), python);
        for (File d : new File[] {mixed, mixedNup}) {
            check(DumpLayout.find(d).error != null && !BuildCheck.build(v0, d).ok() && v0.gameVersion(d).equals("0"), d.getName() + ": one module differs: refused");
        }
    }

    static final String FIX3 = "0100000000AD0000";   // a game with a romfs_check row (System/RegionLangMask.txt 4 main), update 65536 (main seed 2) supported
    static final String FIX4 = "0100000000AE0000";   // a game with a key:<name> romfs_check row (Fs.bin.zst key:ReleaseName 002), build 131072 (main seed 2) supported

    /** RegionLangMask.txt as Donkey Kong Bananza has it: line 4 is the first 20 bytes of its main's build ID */
    static String mask(int seed, String level) {
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < 20; i++) s.append(String.format("%02x", (seed * 31 + i) & 0xff));
        return "JPja USen\nNormal\n" + level + "\n" + s;
    }

    /** A FIX3 dump: base (main seed 1, its mask) and update 65536 (main seed 2) whose RomFS mask is updMask (null: no such file; "" : no RomFS of its own) */
    static File fix3(File d, String updMask) throws IOException {
        write(new File(d, "base/exefs/main"), nso(1, 4096));
        write(new File(d, "base/exefs/sdk"), nso(3, 4096));
        write(new File(d, "base/exefs/main.npdm"), npdm(FIX3));
        write(new File(d, "base/romfs/System/RegionLangMask.txt"), mask(1, "100"));
        write(new File(d, "updates/65536/exefs/main"), nso(2, 5000));
        write(new File(d, "updates/65536/exefs/sdk"), nso(3, 4096));
        write(new File(d, "updates/65536/exefs/main.npdm"), npdm(FIX3));
        if (updMask == null) write(new File(d, "updates/65536/romfs/other.txt"), "x");
        else if (!updMask.isEmpty()) write(new File(d, "updates/65536/romfs/System/RegionLangMask.txt"), updMask);
        return d;
    }

    /** The RomFS check (game.tsv romfs_check, RomfsCheck): the patched update's data passes; the base's copy, a missing file, or the base's RomFS under an update's code are refused by Prepare (find) and the card (build), in folders and .nup files */
    static void romfsChecks(File repo, File run, String python) throws Exception {
        File root = new File(run, "romfs");
        Pack p = null;
        String[][] cases = {{"good", mask(2, "320")}, {"base-copy", mask(1, "100")}, {"missing", null}, {"no-own-romfs", ""}};
        for (String[] c : cases) {
            File folder = fix3(new File(root, c[0]), c[1]);
            File nupFile = nup(repo, folder, new File(root, c[0] + ".nup"), python);
            if (p == null) p = pack(new File(run, "pack-fix3"), FIX3, "65536", "main=" + id(2), "sdk=" + id(3));
            for (File d : new File[] {folder, nupFile}) {
                String tag = d.getName();
                DumpLayout.Found f = DumpLayout.find(d);
                BuildCheck.Result r = BuildCheck.build(p, d);
                if (c[0].equals("good")) {
                    check(f.error == null && f.version == 65536, tag + ": patched data passes: " + f.error);
                    check(r.ok(), tag + ": card: " + r.kind + " " + r.detail);
                } else {
                    String want = (Nup.isNup(d) ? "This game .nup's update data" : "This game folder's update data") + " is not version 65536's full update RomFS (System/RegionLangMask.txt: ";
                    check(f.error != null && f.error.startsWith(want) && f.error.contains("expected main's build ID " + id(2).substring(0, 16)), tag + ": Prepare: " + f.error);
                    check(c[0].equals("missing") ? f.error.contains(": missing,") : f.error.contains("line 4 is \"" + mask(1, "").substring(mask(1, "").lastIndexOf('\n') + 1) + "\""),
                            tag + ": says what it found: " + f.error);
                    check(f.error.endsWith(Nup.isNup(d) ? "again as the patched RomFS." : "again as the patched RomFS, or use the .nup."), tag + ": what to do: " + f.error);
                    check(r.kind == BuildCheck.Kind.ROMFS && "Game data of another version".equals(r.label()) && r.detail.startsWith("System/RegionLangMask.txt"), tag + ": card: " + r.kind + " " + r.detail);
                }
            }
        }
        check(RomfsCheck.sameBuild("E25C90C1C136638885659FD55BF8A03B3403489D", "e25c90c1c136638885659fd55bf8a03b") && !RomfsCheck.sameBuild("e25c90c1", "e25c90c1c1366388")
                && !RomfsCheck.sameBuild("100", "e25c90c1c1366388"), "sameBuild");
    }

    /** A MessagePack map as Fire Emblem Fortune's Weave's Fs.bin begins: a nested map, an array, a string; then ReleaseName, then an array of two numbers */
    static byte[] fsBin(String release) {
        java.io.ByteArrayOutputStream o = new java.io.ByteArrayOutputStream();
        int[] head = {0x84, 0xa6, 'C', 'o', 'n', 'f', 'i', 'g', 0x81, 0xa1, 'a', 0xdc, 0x00, 0x02, 0xcd, 0x01, 0x00, 0xc2,
                0xac, 'C', 'o', 'n', 't', 'e', 'n', 't', 's', 'N', 'a', 'm', 'e', 0xd9, 0x03, 'a', 'p', 'p'};
        for (int x : head) o.write(x);
        o.write(0xab); o.writeBytes("ReleaseName".getBytes(StandardCharsets.UTF_8));
        o.write(0xa0 | release.length()); o.writeBytes(release.getBytes(StandardCharsets.UTF_8));
        o.write(0xaf); o.writeBytes("ReleaseVersions".getBytes(StandardCharsets.UTF_8));
        o.write(0x92); o.write(0x02); o.write(0x00);
        return o.toByteArray();
    }

    /** One zstd frame of one raw block holding b (as a .zst whose content did not compress): magic, a single-segment header with a 1-byte content size, the block */
    static byte[] zstdRaw(byte[] b) {
        byte[] f = new byte[4 + 2 + 3 + b.length];
        f[0] = 0x28; f[1] = (byte) 0xb5; f[2] = 0x2f; f[3] = (byte) 0xfd; f[4] = 0x20; f[5] = (byte) b.length;
        int h = b.length << 3 | 1;   // last block, raw
        f[6] = (byte) h; f[7] = (byte) (h >> 8); f[8] = (byte) (h >> 16);
        System.arraycopy(b, 0, f, 9, b.length);
        return f;
    }

    /** The key:<name> form of a romfs_check row (Fire Emblem Fortune's Weave's Fs.bin.zst key:ReleaseName 002): read from a MessagePack map, plain or in a zstd frame */
    static void romfsKeyChecks(File run) throws Exception {
        File root = new File(run, "romfs-key");
        write(new File(root, "good/Fs.bin.zst"), zstdRaw(fsBin("002")));
        write(new File(root, "plain/Fs.bin"), fsBin("002"));
        write(new File(root, "base/Fs.bin.zst"), zstdRaw(fsBin("000")));
        write(new File(root, "notmap/Fs.bin.zst"), zstdRaw(new byte[] {(byte) 0x92, 1, 2}));
        check("002".equals(RomfsCheck.key(new File(root, "good").getPath(), "Fs.bin.zst", "ReleaseName")), "key: read through the zstd frame, past a nested map, an array and a str8");
        check("002".equals(RomfsCheck.key(new File(root, "plain").getPath(), "Fs.bin", "ReleaseName")), "key: a plain MessagePack file");
        check("app".equals(RomfsCheck.key(new File(root, "good").getPath(), "Fs.bin.zst", "ContentsName")), "key: a str8 value");
        check(RomfsCheck.key(new File(root, "good").getPath(), "Fs.bin.zst", "Config") == null && RomfsCheck.key(new File(root, "good").getPath(), "Fs.bin.zst", "Nope") == null,
                "key: a value that is no string, and a key the map lacks, are null");
        boolean threw = false;
        try { RomfsCheck.key(new File(root, "notmap").getPath(), "Fs.bin.zst", "ReleaseName"); } catch (IOException e) { threw = true; }
        check(threw, "key: a file that is not a map is an error");
        Profile prof = Profile.of(FIX4);
        check(prof != null && prof.romfsChecks.equals("Fs.bin.zst|key:ReleaseName|002"), "FIX4's profile has the key row");
        check(RomfsCheck.check(prof, new File(root, "good").getPath(), null, 131072) == null, "check: release 002 passes");
        String bad = RomfsCheck.check(prof, new File(root, "base").getPath(), null, 131072);
        check(bad != null && bad.startsWith("This game folder's update data is not version 131072's full update RomFS (Fs.bin.zst: ReleaseName is \"000\", expected \"002\")"), "check: release 000 is refused: " + bad);
        bad = RomfsCheck.check(prof, new File(root, "plain").getPath(), null, 131072);
        check(bad != null && bad.contains("(Fs.bin.zst: missing, expected \"002\" under ReleaseName)"), "check: a RomFS without the file is refused: " + bad);
        // Forgejo #417's shape: base/ holds update 131072's code (FIX4's only build) beside a RomFS of release 000; Prepare and the card name 131072, the build's own version
        for (String rel : new String[] {"000", "002"}) {
            File d = new File(root, "code-in-base-" + rel);
            write(new File(d, "base/exefs/main"), nso(2, 5000));
            write(new File(d, "base/exefs/sdk"), nso(3, 4096));
            write(new File(d, "base/exefs/main.npdm"), npdm(FIX4));
            write(new File(d, "base/romfs/Fs.bin.zst"), zstdRaw(fsBin(rel)));
            DumpLayout.Found f = DumpLayout.find(d);
            Pack p = pack(new File(root, "pack-" + rel), FIX4, "0", "main=" + id(2), "sdk=" + id(3));
            write(new File(new File(root, "pack-" + rel), "pack.tsv"), new String(Files.readAllBytes(new File(new File(root, "pack-" + rel), "pack.tsv").toPath()), StandardCharsets.UTF_8).replace("updates/0/romfs", "base/romfs"));
            p = Pack.read(new File(root, "pack-" + rel));
            BuildCheck.Result r = BuildCheck.build(p, d);
            if (rel.equals("002")) {
                check(f.error == null && f.version == 0 && f.build == 131072, "code in base/ with release 002's RomFS passes Prepare: " + f.error);
                check(r.ok(), "and the card: " + r.kind + " " + r.detail);
            } else {
                String want = "This game folder's update data is not version 131072's full update RomFS (Fs.bin.zst: ReleaseName is \"000\", expected \"002\")";
                check(f.error != null && f.error.startsWith(want), "code in base/ with release 000's RomFS: Prepare names 131072: " + f.error);
                check(r.kind == BuildCheck.Kind.ROMFS && r.detail.startsWith("Fs.bin.zst: ReleaseName is \"000\""), "and the card refuses it: " + r.kind + " " + r.detail);
            }
        }
    }

    static File nup(File repo, File dump, File out, String python) throws IOException, InterruptedException {
        Process p = new ProcessBuilder(python, "-I", new File(repo, "prepare/formats/nup_pack.py").getPath(), dump.getPath(), out.getPath(), "--raw").redirectErrorStream(true).start();
        String o = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        if (p.waitFor() != 0 || !out.isFile()) throw new AssertionError("nup_pack.py failed: " + o);
        return out;
    }

    /** A pack folder (pack.tsv with these build rows, empty patched.bin files) */
    public static Pack pack(File dir, String tid, String version, String... builds) throws IOException {
        StringBuilder t = new StringBuilder("format\t1\ntitle_id\t" + tid + "\nname\tFixture\nversion\t" + version + "\ntarget\tandroid\n");
        List<String> mods = new ArrayList<>();
        for (String b : builds) { t.append("build\t").append(b).append('\n'); mods.add(b.substring(0, b.indexOf('='))); }
        t.append("modules\t").append(String.join(" ", mods)).append("\nromfs\tupdates/").append(version).append("/romfs\n");
        write(new File(dir, "pack.tsv"), t.toString());
        for (String m : mods) write(new File(dir, m + ".patched.bin"), new byte[0]);
        return Pack.read(dir);
    }

    /** A list entry */
    static final class E implements GameList.View {
        final String tid, dir;
        final long used;
        final boolean ready;

        E(String tid, String dir, long used, boolean ready) { this.tid = tid; this.dir = dir; this.used = used; this.ready = ready; }

        @Override public String titleId() { return tid; }
        @Override public String gameDir() { return dir; }
        @Override public long used() { return used; }
        @Override public String toString() { return dir; }
    }

    /** A supported update changes only sdk. Both versions can play, but only one can finish preparation. */
    static void selectedUpdate(File root) throws Exception {
        String tid = Profile.all().stream().filter(p -> p.name.equals("Two builds")).findFirst().orElseThrow().titleId;
        File dump = new File(root, "dump");
        version(new File(dump, "base"), tid, 2, true);
        version(new File(dump, "updates/65536"), tid, 2, true);
        write(new File(dump, "updates/65536/exefs/sdk"), nso(4, 4096));
        DumpCheck.Result r = DumpCheck.check(dump, true);
        check(r.ok() && r.buildKey == null && r.version == 65536, "selected supported update " + r.error);
        for (String number : List.of("0", "65536")) for (int sdk : new int[]{3, 4}) {
            Pack p = pack(new File(root, number + "-" + sdk), tid, number, "main=" + id(2), "sdk=" + id(sdk));
            for (String m : p.modules) write(new File(p.dir, m + ".android.key"), "key");
            write(new File(p.dir, "shaders/v-c0ffee000001/dmsh_vk.lib"), library(tid, 3));
            check(Pack.libraryProblem(p.dir, tid) == null && p.unfinishedModule() == null, "pack complete");
            check(BuildCheck.build(p, dump).ok(), "both versions play");
            check(BuildCheck.played(p, dump) == (sdk == 3 ? 0 : 65536), "selected by code");
            boolean stale = BuildCheck.target(p, dump, tid, r.version) != null;
            check(stale == (sdk == 3), "pack target " + number + " sdk " + sdk);
            check(ShaderState.need(false, false, stale, false) ==
                    (sdk == 3 ? ShaderState.Need.CODE_ONLY : ShaderState.Need.NOTHING), "rebuild only stale code");
        }
    }

    public static void profiles() {
        BuildConfig.NX_PROFILES = FIX_TID + "\tFixture\t0\tunknown\t65536 main=" + id(2) + " sdk=" + id(3)
                + "\n040074A01BF12000\tDonkey Kong Bananza\t0\tunknown\t458752 main=e25c90c1c136638885659fd55bf8a03b sdk=18265daea2105b31f25346adfbbd09b5\t\t\t\t\t\tSystem/RegionLangMask.txt|4|main"
                + "\n" + FIX2 + "\tFixture Two\t0\tunknown\t0 @1.8.0 main=" + id(11) + " sdk=" + id(3)
                + "\n" + FIX3 + "\tFixture Three\t0\tunknown\t65536 main=" + id(2) + " sdk=" + id(3) + "\t\t\t\t\t\tSystem/RegionLangMask.txt|4|main"
                + "\n0400000000CA0001\tFixture Edition\t0\tunknown\t0"
                + "\n0100000000AF0000\tTwo builds\t0\tunknown\t0 main=" + id(2) + " sdk=" + id(3) + ";65536 main=" + id(2) + " sdk=" + id(4)
                + "\n" + FIX4 + "\tFixture Four\t0\tunknown\t131072 main=" + id(2) + " sdk=" + id(3) + "\t\t\t\t\t\tFs.bin.zst|key:ReleaseName|002";
        for (String id : GENERAL) BuildConfig.NX_PROFILES += "\n" + id + "\tGeneral\t0\tunknown\t0";
    }

    public static void main(String[] a) throws Exception {
        profiles();
        if (a[0].equals("general")) {
            check(!GENERAL.isEmpty() && List.of(a).containsAll(GENERAL), "missing general game");
            return;
        }
        if (a.length > 0 && a[0].equals("registered")) {
            Profile.registry = new File(a[1]);
            String key = Profile.dumpKey(new File(a[2]), a[3]);
            check(Profile.of(a[3]).generated && Profile.forBuild(a[3], key).shaderTotal == 3, "new process reads registered title and build stamp");
            return;
        }
        if (a.length > 0 && a[0].equals("real")) { real(a); return; }
        File repo = new File(a[0]), run = new File(a[1]);
        String python = a[2];
        partText();
        selectedUpdate(new File(run, "target"));
        buildCheck(repo, run, python);
        layouts(repo, run, python);
        romfsChecks(repo, run, python);
        romfsKeyChecks(run);
        gameList(run);
        generated(repo, new File(run, "switch"), python, "0100000000CA0000");
        generated(repo, new File(run, "switch2"), python, "0400000000CA0000");
        program1(new File(run, "program1"));
        hosts(new File(run, "hosts"));
        System.out.println("ok " + n);
    }

    /**
     * A Switch 2 Edition's program 1 without a profile of its own (Edition, Ondevice.prepareProgram): DumpLayout.find with program 1 takes its title ID, its
     * version (the update folder that holds it, as pack_android.py --program packs it) and its own modules, and registers that build for the generic host; the
     * pack --program 1 makes (pack.tsv's version that version, its program and application rows) is of that build key, and BuildCheck checks it against
     * program 1's folder, not program 0's newest version. Program 0 is found as before; a dump without program 1 is refused
     */
    static void program1(File run) throws Exception {
        Profile.registry = new File(run, "registry");
        String app = "0100000000CB0000", p1 = "0400000000CB0001";
        File dump = new File(run, "edition"), prog = new File(dump, "updates/65536/program/1");
        version(new File(dump, "base/program/0"), app, 16, true);
        version(prog, p1, 17, true);
        byte[] meta = npdm(p1);
        meta[0xc] = 1;   // AArch64
        write(new File(prog, "exefs/main.npdm"), meta);
        DumpLayout.Found f = DumpLayout.find(dump, false, 1);
        check(f.error == null && f.titleId.equals(p1) && f.version == 65536 && f.buildIds.keySet().equals(new java.util.HashSet<>(List.of("main", "sdk")))
                && f.buildIds.get("main").startsWith(id(17)) && f.profile.generated && f.profile.buildKey.equals(Profile.dumpKey(dump, p1)), "program 1 on the generic host: " + f.error);
        check(Profile.dumpKey(dump, app) == null && DumpLayout.find(dump).titleId.equals(app), "program 0 found as before, not registered by program 1");
        Pack pack = pack(new File(run, "edition-pack"), p1, "65536", "main=" + id(17), "sdk=" + id(3));
        Files.write(new File(pack.dir, "pack.tsv").toPath(), ("source_build\tmain=" + id(17) + "\nsource_build\tsdk=" + id(3) + "\nprogram\t1\napplication\t" + app + "\n")
                .getBytes(StandardCharsets.US_ASCII), java.nio.file.StandardOpenOption.APPEND);
        pack = Pack.read(pack.dir);
        check(pack.program == 1 && f.profile.buildKey.equals(pack.generatedKey()) && Pack.profileFor(pack.dir, p1) != null, "the --program 1 pack is of the registered build");
        BuildCheck.Result b = BuildCheck.build(pack, dump);
        check(b.ok(), "program 1's pack fits program 1's folder: " + b.kind + " " + b.detail);
        check(new File(prog, "romfs").equals(pack.romfs(dump)), "a moved program 1 still mounts its own data: " + pack.romfs(dump));
        version(new File(dump, "updates/65536/program2"), "0100000000CB0002", 18, true);   // a flattened folder, as gamedump.py takes it
        check(DumpLayout.programs(dump).equals(List.of(1, 2)), "the programs of a folder: " + DumpLayout.programs(dump));
        Map<Integer, String> mounts = pack(new File(run, "game-pack"), app, "0", "main=" + id(16), "sdk=" + id(3)).romfsProgramPaths(dump);
        check(mounts.equals(Map.of(1, prog + "/romfs", 2, dump + "/updates/65536/program2/romfs")), "the game's pack mounts every program's RomFS by index: " + mounts);
        File plain = new File(run, "no-edition");
        version(new File(plain, "base"), app, 16, true);
        String none = DumpLayout.find(plain, false, 1).error;
        check(none != null && none.contains("no program 1"), "a dump without program 1: " + none);
        check(DumpLayout.programs(plain).isEmpty(), "a game of one program");
        Profile.registry = null;
    }

    /** Which host a game with a profile gets: its own for the versions the profile lists, the generic one for any other, unless a pack of its own host is on the device */
    static void hosts(File run) throws Exception {
        Profile.registry = new File(run, "registry");
        byte[] meta = npdm(FIX2);
        meta[0xc] = 1;   // AArch64
        File listed = new File(run, "listed"), newer = new File(run, "newer");
        version(new File(listed, "base"), FIX2, 11, true); write(new File(listed, "base/exefs/main.npdm"), meta);
        version(new File(newer, "updates/917504"), FIX2, 12, true); write(new File(newer, "updates/917504/exefs/main.npdm"), meta);
        DumpLayout.Found f = DumpLayout.find(listed);
        check(f.error == null && Profile.curated(FIX2) != null, "a listed version keeps its profile: " + f.error);
        Profile.owned = id -> id.equals(FIX2);
        f = DumpLayout.find(newer);
        check(f.otherBuild && Profile.curated(FIX2) != null, "a pack of the game's own host stays playable: another version is still asked about");
        File mixed = new File(run, "mixed");   // the listed version and a newer one in one file
        version(new File(mixed, "base"), FIX2, 11, true); write(new File(mixed, "base/exefs/main.npdm"), meta);
        version(new File(mixed, "updates/917504"), FIX2, 12, true); write(new File(mixed, "updates/917504/exefs/main.npdm"), meta);
        check(DumpLayout.find(mixed).version == 0 && Profile.curated(FIX2) != null, "a prepared game goes on with its version when the file gets a newer one");
        File marker = new File(Profile.registry, FIX2 + ".no-profile"), broken = new File(run, "broken");
        version(new File(broken, "updates/917504"), FIX2, 12, true);
        write(new File(broken, "updates/917504/exefs/main.npdm"), meta); write(new File(broken, "updates/917504/exefs/rtld"), new byte[4]);   // a module cut short
        check(DumpLayout.find(broken, true).error != null && !marker.exists() && Profile.curated(FIX2) != null, "a version that can't be prepared leaves the prepared one its host");
        check(!Profile.anywayHolds(FIX2), "an older job's Try anyway is no answer to the question about the prepared one");
        f = DumpLayout.find(newer, true);
        check(f.error == null && !f.untested && f.version == 917504 && f.profile.generated && f.turn, "Prepare after the question takes the newer version without the profile: " + f.error);
        check(!marker.exists() && Profile.curated(FIX2) != null, "and the prepared one keeps its host until the new one can be prepared (DumpCheck: room, a folder to write to)");
        // the same through the whole check: a folder that can't be made or too little room leaves the prepared one its host; a job that can't be written gives it back
        File keyed0 = new File(DumpCheck.workOf(newer, FIX2), f.profile.buildKey);
        write(keyed0, "in the way");
        DumpCheck.Result c = DumpCheck.check(newer, false, true);
        check(!c.ok() && !c.turned && Profile.curated(FIX2) != null, "its work folder can't be made: " + c.error);
        check(keyed0.delete(), "out of the way");
        android.os.StatFs.free = 1;
        check(!DumpCheck.check(newer, false, true).ok() && Profile.curated(FIX2) != null, "no room, also with an older job's folder there");
        android.os.StatFs.free = 1L << 40;
        c = DumpCheck.check(newer, false, true);
        check(c.ok() && c.turned && c.work.equals(keyed0) && c.work.equals(DumpCheck.workOf(newer, FIX2)) && Profile.curated(FIX2) == null, "with room it is taken: " + c.error);
        Profile.back(FIX2);
        check(Profile.curated(FIX2) != null, "and given back when the job can't be written");
        String job = "/x/" + FIX2 + "-work/ondevice/job.json", keyed = "/x/" + FIX2 + "-work/917504-" + "ab".repeat(32) + "/ondevice/job.json";
        List<String> line = java.util.Arrays.asList(null, "/x/0100000000000000-work/ondevice/job.json", keyed, job);
        check(PrepareQueue.ownJob(FIX2, line, x -> x.getPath().equals(job)) && !PrepareQueue.ownJob(FIX2, line, x -> x.getPath().equals(keyed)) && !PrepareQueue.ownJob(FIX2, line, x -> false),
                "a preparation with the game's own profile that isn't finished keeps the host, one without a profile or a finished one doesn't");
        Profile.owned = id -> false;
        check(Profile.anywayHolds(FIX2), "Try anyway holds where no such pack is");
        f = DumpLayout.find(newer);
        check(f.error == null && !f.otherBuild && f.version == 917504 && f.profile.generated && !f.turn && Profile.of(FIX2).generated, "a version the profile doesn't list is prepared without it: " + f.error);
        check(DumpLayout.find(listed).profile.generated, "and the game stays there");
        check(marker.delete(), "the choice is in its file");
        f = DumpLayout.find(mixed);
        check(f.error == null && f.version == 917504 && f.build == 917504 && f.profile.generated && f.buildIds.get("main").startsWith(id(12)), "a new game's newest version is taken, not the older one the profile lists: " + f.error);
        check(GENERAL.stream().allMatch(Profile::canGenerate), "every game of the list is a title the generic host takes: " + GENERAL);
        // the choice at the start of a process: a Switch 2 Edition's program always, a game registered without a profile before the app had one, no other
        String p1 = "0400000000CA0001";
        String oot = GENERAL.get(0);
        Profile.owned = id -> id.equals(p1) || id.equals(oot);
        Profile.chooseHosts();
        check(Profile.curated(p1) != null, "an Edition's pack made on a computer keeps its host");
        check(Profile.curated(oot) != null, "a game of GENERAL prepared with its own host keeps it after an app update");
        Profile.owned = id -> false;
        write(new File(Profile.registry, FIX3 + "/title"), "Fixture Three");
        Profile.chooseHosts();
        for (String g : GENERAL) check(Profile.curated(g) == null, g + " starts without its profile");
        // on Home with nothing registered: the pack its own host made was removed, or the list came from another phone
        for (String g : List.of(oot, "0100000000990000")) check(Profile.missing(g, null) == null && Profile.of(g).generated && Profile.shownName(g, "Its name").equals("Its name"), g + " can be prepared again");
        Profile.owned = id -> id.equals(oot);
        Profile.chooseHosts();
        check(Profile.curated(oot) != null, "its own host's pack was only out of sight at that start: the game has its host again");
        Profile.owned = id -> false;
        Profile.chooseHosts();
        write(new File(Profile.registry, oot + "/title"), "Its name");
        Profile.owned = id -> id.equals(oot);
        Profile.chooseHosts();
        check(Profile.curated(oot) == null, "once prepared for the generic host it stays there");
        Profile.owned = id -> false;
        check(Profile.curated(p1) == null && Profile.otherPrograms("0100000000CA0000").isEmpty(), "an Edition's program runs without its profile");
        check(Profile.curated(FIX3) == null && Profile.of(FIX3).generated, "a game prepared without a profile stays so when an app brings one");
        check(Profile.curated(FIX_TID) != null && Profile.curated("040074A01BF12000") != null, "every other game keeps its profile");
        Profile.registry = null;
    }

    /** A later update can keep every ExeFS build ID and replace a module loaded from RomFS. */
    static void pendingUpdate(File repo, File run, String python, String tid) throws Exception {
        File game = new File(run, "pending"), old = new File(game, "updates/65536"), next = new File(game, "updates/131072");
        version(old, tid, 16, true);
        version(next, tid, 16, true);
        write(new File(old, "romfs/level.nro"), "prepared");
        write(new File(next, "romfs/level.nro"), "pending");
        Pack p = pack(new File(run, "pending-pack"), tid, "65536", "main=" + id(16), "sdk=" + id(3));
        Files.writeString(new File(p.dir, "pack.tsv").toPath(), "source_build\tmain=" + id(16) + "\nsource_build\tsdk=" + id(3) + "\n",
                java.nio.file.StandardOpenOption.APPEND);
        p = Pack.read(p.dir);
        List<String> seen = new ArrayList<>();
        for (File d : new File[] {game, nup(repo, game, alone(run, game), python)}) {
            check(BuildCheck.build(p, d).ok() && BuildCheck.played(p, d) == 65536 && BuildCheck.update(p, d) == 131072, "older pack still plays");
            seen.add(RomfsCheck.line(p.romfsPath(d), "level.nro", 1));
        }
        // The same pack in a different folder layout, with different code in the newer update.
        File nested = new File(run, "nested");
        version(new File(nested, "updates/65536/program/0"), tid, 16, true);
        write(new File(nested, "updates/65536/program/0/romfs/level.nro"), "prepared");
        version(new File(nested, "updates/131072"), tid, 17, true);
        write(new File(nested, "updates/131072/romfs/level.nro"), "pending");
        check(BuildCheck.build(p, nested).ok(), "prepared code found under program/0");
        seen.add(RomfsCheck.line(p.romfsPath(nested), "level.nro", 1));
        Files.move(new File(nested, "updates/65536/program/0/romfs").toPath(), new File(nested, "gone").toPath());
        String missing = p.romfsPath(nested);
        check(seen.equals(List.of("prepared", "prepared", "prepared")) && missing != null,
                "modules from folder, NUP and nested folder: " + seen + ", and without its own data it still finds some: " + missing);
    }

    static void generated(File repo, File run, String python, String tid) throws Exception {
        Profile.registry = new File(run, "registry");
        check(!Profile.canGenerate("0200000000CA0000") && !Profile.canGenerate("0100000000CA000G"), "invalid program IDs");
        File dump = new File(run, "unlisted"), base = new File(dump, "base"), upd = new File(dump, "updates/65536");
        version(base, tid, 16, true);
        byte[] meta = npdm(tid);
        meta[0xc] = 0;   // a 32-bit program registers like any other
        System.arraycopy("Fixture".getBytes(StandardCharsets.US_ASCII), 0, meta, 0x20, 7);
        write(new File(base, "exefs/main.npdm"), meta);
        write(new File(base, "exefs/rtld"), nso(19, 512));
        DumpLayout.Found initial = DumpLayout.find(dump);
        check(initial.error == null && initial.profile.generated && initial.profile.status.equals("bring-up"), "new title is provisional: " + initial.error);
        check(initial.profile.prepareOnImport(0) && initial.profile.shaderInputs.isEmpty(), "full Prepare before shader discovery");
        File canonical = new File("/storage/emulated/0/demo/file.nup"), alias = new File("/sdcard/demo/file.nup");
        Map<String, String> aliasBuild = new HashMap<>();
        aliasBuild.put("main", id(20));
        String original = Profile.register(canonical, tid, "Fixture", 0, aliasBuild).buildKey;
        check(original.equals(Profile.dumpKey(alias, tid)), "shared storage alias resolves the prepared build");
        String updated = Profile.register(alias, tid, "Fixture", 65536, aliasBuild).buildKey;
        check(!updated.equals(original) && updated.equals(Profile.dumpKey(canonical, tid)), "alias update replaces canonical build");
        check(updated.equals(Profile.dumpKey(new File("/mnt/sdcard/demo/file.nup"), tid)), "third spelling after update");
        check(Profile.dumpKey(new File("/storage/emulated/1/demo/file.nup"), tid) == null, "other user stays distinct");
        check(Profile.dumpKey(new File("/sdcard2/demo/file.nup"), tid) == null, "other volume stays distinct");
        File nup = nup(repo, dump, new File(run, "unlisted.nup"), python);
        DumpLayout.Found fromNup = DumpLayout.find(nup);
        check(fromNup.error == null && fromNup.profile.buildKey.equals(initial.profile.buildKey), "NUP and folder agree: " + fromNup.error);
        File picked = new File(run, "app-storage/picked.nup");
        Nup.opener = new Nup.Opener() {
            public boolean owns(File file) { return file.equals(picked); }
            public Nup.Source open(File file) throws IOException {
                java.io.RandomAccessFile input = new java.io.RandomAccessFile(nup, "r");
                return new Nup.Source(input.getChannel(), input.length(), "picked-test.nup", input);
            }
        };
        try {
            DumpLayout.Found fromPicker = DumpLayout.find(picked);
            check(!picked.exists() && fromPicker.error == null && fromPicker.profile.buildKey.equals(initial.profile.buildKey), "document picker uses descriptor-only path: " + fromPicker.error);
        } finally { Nup.opener = null; }
        check(Profile.of(tid).name.equals("Fixture") && Profile.of(tid).generated, "registry lookup without dump discovery");
        Pack pack = pack(new File(run, "generated-pack"), tid, "0", "main=" + id(16), "sdk=" + id(3));
        check(Pack.profileFor(pack.dir, tid) == null, "no source manifest cannot resolve a generated pack");
        Files.write(new File(pack.dir, "pack.tsv").toPath(), ("source_build\tmain=" + id(16) + "\nsource_build\tsdk=" + id(3)
                + "\nsource_build\trtld=" + id(19) + "\n").getBytes(StandardCharsets.US_ASCII), java.nio.file.StandardOpenOption.APPEND);
        pack = Pack.read(pack.dir);
        check(initial.profile.buildKey.equals(pack.generatedKey()) && BuildCheck.build(pack, dump).ok(), "all source modules identify the pack, including the unloaded rtld");
        File stamp = new File(new File(initial.profile.gamesDir, tid), "split.tsv");
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t3\n");
        check(Pack.profileFor(pack.dir, tid).shaderTotal == 3 && Profile.of(tid).shaderInputs.isEmpty(), "shader metadata belongs only to its build");
        check(Pack.profileFor(pack.dir, tid).searchOld("202612310001") && !Profile.of(tid).searchOld("202612310001"), "a search without a version is searched again, a game not searched yet is not");
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t3\nsearch\t202612310001\n");
        check(!Pack.profileFor(pack.dir, tid).searchOld("202612310001") && Pack.profileFor(pack.dir, tid).searchOld("202701010001"), "searched once for each search version");
        File lib = new File(pack.dir, "shaders/v-c0ffee000001/dmsh_vk.lib"), lost = new File(lib.getParentFile(), "failed.tsv");
        write(lib, library(tid, 2));
        check(Pack.libraryProblem(pack.dir, tid) != null && Pack.incomplete(pack.dir, tid) == null, "a library that lacks a shader of the scan with no word about it is refused");
        File hashes = new File(run, "shader-index-" + tid), made = new File(lib.getParentFile(), "inputs.tsv");
        write(made, "# 1 (prepare/shaders/dmsh_chain.py inputs)\n");
        check(!LayerGuard.keepsGood(lib, Pack.read(pack.dir).madeBy, hashes), "no update converts every shader again: without the hashes of the finished ones it leaves them alone");
        write(new File(hashes, "a.tsv"), "x\n");
        check(LayerGuard.keepsGood(lib, Pack.read(pack.dir).madeBy, hashes), "finished shaders with their hashes are kept");
        write(made, "# 1 (dm/gfx/tools/dmsh_chain.py inputs)\n");
        check(!LayerGuard.keepsGood(lib, Pack.read(pack.dir).madeBy, hashes), "the hashes of a build that is none of the releases match nothing");
        made.delete();
        File tables = new File(pack.dir, "main.fixups.tsv"); byte[] had = tables.isFile() ? Files.readAllBytes(tables.toPath()) : null;
        write(tables, "# ARCH\t32\n# BUILD_ID\tab\n");
        check(Pack.incomplete(pack.dir, tid).startsWith("This is a 32-bit game.") && !Pack.incomplete(pack.dir, tid).contains("Files setup couldn't read"), "a 32-bit game says that it may not work");
        if (had == null) tables.delete(); else Files.write(tables.toPath(), had);
        write(lost, "00000000000000bb\tps\ttranslation failed\tbad code\n");
        check(Pack.libraryProblem(pack.dir, tid) == null && !Pack.incomplete(pack.dir, tid).contains("Files setup couldn't read") && Pack.incomplete(pack.dir, tid).contains("Shaders that couldn't be converted: 1"),
                "one that says which shader did not build plays, and the player is told: " + Pack.libraryProblem(pack.dir, tid));
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t3\nunreadable\t2\n");
        check(Pack.incomplete(pack.dir, tid).contains("Files setup couldn't read: 2") && Pack.incomplete(pack.dir, tid).contains("Shaders that couldn't be converted: 1"), "what the scan could not read is counted: " + Pack.incomplete(pack.dir, tid));
        check(Pack.filesMissing(pack.dir, tid) && Pack.profileFor(pack.dir, tid).reader.isEmpty(), "such a game is not called ready, also from before the app version was noted");
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t3\nunreadable\t2\nreader\tc0ffee\n");
        check(Pack.profileFor(pack.dir, tid).reader.equals("c0ffee"), "which app version left them out");
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t4\n");
        check(Pack.playableLibrary(pack.dir, tid) == null, "a library that lacks shaders of its own scan does not play");
        Files.delete(stamp.toPath());
        check(Pack.libraryProblem(pack.dir, tid) != null && lib.equals(Pack.playableLibrary(pack.dir, tid)), "the game plays on while its scan is made again, and when that failed");
        write(stamp, "game\t" + tid + "\ninputs\tfedcba654321\ncount\t4\n");
        check(Pack.libraryProblem(pack.dir, tid) != null && lib.equals(Pack.playableLibrary(pack.dir, tid)), "and while the shaders of the new scan are translated");
        // After an app update: the pack's only library is of another version, with this ABI or one the host cannot play
        Files.delete(lib.toPath());
        File before = new File(pack.dir, "shaders/v-c0ffee000002/dmsh_vk.lib");
        for (String abi : new String[] {"abc123abc123", "0dd1230dd123", "bad123bad123"}) {
            boolean plays = abi.equals(BuildConfig.NX_DMSH_VK_ABI);
            write(before, library(tid, 3, "c0ffee000002", abi));
            write(stamp, "game\t" + tid + "\ninputs\tfedcba654321\ncount\t4\n");
            check(before.equals(Pack.playableLibrary(pack.dir, tid)) == plays, "an earlier version's library plays while the new scan is translated, by its ABI: " + abi);
            write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t3\n");
            check(before.equals(Pack.playableLibrary(pack.dir, tid)) == plays, "and one of the same scan: " + abi);
            check((Pack.finishProblem(pack.dir, tid, true, "DM_VK_LAYER=0") == null) == plays, "a code update by itself is done as long as the game plays on the older library: " + abi);
            check(Pack.finishProblem(pack.dir, tid, false, "DM_VK_LAYER=0") != null, "a preparation with shaders is not: " + abi);
            write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t4\n");
            check(Pack.playableLibrary(pack.dir, tid) == null, "but not one that lacks shaders of its own scan: " + abi);
        }
        // While the driver's shaders of the finished new library are built, the older one still plays; an older one the host cannot read never does
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t3\n");
        write(lib, library(tid, 3));
        check(Pack.libraryProblem(pack.dir, tid) == null && Pack.olderLibrary(pack.dir, tid) == null, "an older library of an ABI the host does not play is not offered: " + Pack.olderLibrary(pack.dir, tid));
        // The library a new Prepare of this pack keeps: by its own header, whether or not the pack's lists can be read
        String inputs = "123456abcdef", chain = "c0ffee000001", abi = "abc123abc123";
        File untranslated = new File(lib.getParentFile(), "failed.tsv");
        byte[] listed = untranslated.isFile() ? Files.readAllBytes(untranslated.toPath()) : null;
        Files.deleteIfExists(untranslated.toPath());
        check(ShaderLibs.current(pack.dir, tid, chain, abi, inputs, 3), "this version's whole library of the same tables is kept");
        check(!ShaderLibs.current(pack.dir, tid, chain, abi, "fedcba654321", 3) && !ShaderLibs.current(pack.dir, tid, chain, abi, "", 3), "not one of other shader tables, or of unknown ones");
        check(!ShaderLibs.current(pack.dir, tid, chain, abi, inputs, 4), "nor one that lacks shaders");
        check(!ShaderLibs.current(pack.dir, tid, "c0ffee000002", abi, inputs, 3) && !ShaderLibs.current(pack.dir, tid, chain, "0dd1230dd123", inputs, 3), "nor one of another version");
        write(untranslated, "k\twhy\n");
        check(!ShaderLibs.current(pack.dir, tid, chain, abi, inputs, 3), "nor one with shaders that failed: Retry translates them");
        Files.delete(untranslated.toPath());
        byte[] whole = Files.readAllBytes(lib.toPath());
        for (int n : new int[] {0, 64, whole.length - 1}) { write(lib, java.util.Arrays.copyOf(whole, n)); check(!ShaderLibs.current(pack.dir, tid, chain, abi, inputs, 3), "nor one cut to " + n); }
        write(lib, new byte[whole.length]);
        check(!ShaderLibs.current(pack.dir, tid, chain, abi, inputs, 3), "nor one of zeros");
        write(lib, whole);
        if (listed != null) Files.write(untranslated.toPath(), listed);
        write(before, library(tid, 3, "c0ffee000002", "abc123abc123"));
        check(Pack.libraryProblem(pack.dir, tid) == null && before.equals(Pack.olderLibrary(pack.dir, tid)), "the new library is this version's own, the older one is still there to play");
        Files.delete(before.toPath());
        // The code: whole while a new rewrite is made beside it, not while the new files go in
        for (String m : pack.modules) write(new File(pack.dir, m + ".android.key"), "k");
        write(new File(pack.dir, ".rewrite-" + pack.modules[0] + "/" + pack.modules[0] + ".patched.bin"), "new");
        check(pack.modules.length > 0 && pack.unfinishedModule() == null, "a rewrite beside the old code leaves it playable");
        File swapping = new File(pack.dir, Pack.SWAPPING);
        write(swapping, "");
        check(pack.modules[0].equals(pack.unfinishedModule()), "code that is being replaced is not whole");
        Files.delete(swapping.toPath());
        check(pack.unfinishedModule() == null, "and is again once it is all there");
        write(lib, library(tid, 2));
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t3\nunreadable\t2\n");
        Files.delete(lost.toPath()); Files.delete(lib.toPath());
        check(Pack.incomplete(pack.dir, tid).contains("Files setup couldn't read: 2") && !Pack.incomplete(pack.dir, tid).contains("Shaders that couldn't be converted"), "a game that starts with no library still says what its scan could not read");
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t3\n");
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t0\n");
        check(Pack.libraryProblem(pack.dir, tid) != null && !Pack.profileFor(pack.dir, tid).noShaders, "a scan that found nothing is not complete");
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t0\nunreadable\t1\nreader\tabc\n");
        Profile asks = Pack.profileFor(pack.dir, tid);
        check(asks.asksAll && !asks.noShaders && "123456abcdef".equals(asks.shaderInputs) && Pack.filesMissing(pack.dir, tid) && Pack.libraryProblem(pack.dir, tid) != null,
                "a finished scan that found no shader: the layer has its inputs, and the game is not called ready");
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t0\nnone\t1\n");
        check(Pack.libraryProblem(pack.dir, tid) == null && Pack.profileFor(pack.dir, tid).noShaders, "a game that brings its own shaders plays with no library: " + Pack.libraryProblem(pack.dir, tid));
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t0\nnone\t1\napi\tgl\n");
        check(Pack.libraryProblem(pack.dir, tid) == null && Pack.profileFor(pack.dir, tid).noShaders, "so does one that draws with OpenGL");
        write(stamp, "game\t" + tid + "\ninputs\t123456abcdef\ncount\t3\n");
        Process fresh = new ProcessBuilder(new File(System.getProperty("java.home"), "bin/java").getPath(), "-cp", System.getProperty("java.class.path"),
                GameListProbe.class.getName(), "registered", Profile.registry.getPath(), nup.getPath(), tid).inheritIO().start();
        check(fresh.waitFor() == 0, "fresh process lookup");
        damaged(pack.dir, nup, tid, initial.profile.buildKey, stamp);
        pendingUpdate(repo, run, python, tid);
        if (!Profile.switch2(tid)) {
            File dual = new File(run, "edition");
            String edition = "0400000000CA0001";
            version(new File(dual, "base/program/0"), tid, 16, true);
            write(new File(dual, "base/program/0/exefs/main.npdm"), meta);
            version(new File(dual, "base/program/1"), edition, 17, true);
            check(Pack.playableIdOf(dual).equals(edition), "a registered generic base does not displace an Edition card");
            check(Profile.notIncluded(tid, null).equals(DumpLayout.find(dual).error) && Profile.dumpKey(dual, tid) == null,
                    "a program 1 card cannot prepare a program 0 pack");
        }
        version(upd, tid, 18, false);
        write(new File(upd, "exefs/main.npdm"), meta);
        DumpLayout.Found update = DumpLayout.find(dump);
        check(update.error == null && update.version == 65536 && !update.profile.buildKey.equals(initial.profile.buildKey), "update uses its own profile");
        // An update beside or in the game's file: the version the pack was made from plays on, and the update is offered until its own pack is the one played
        check(BuildCheck.build(pack, dump).ok() && BuildCheck.build(pack, nup).ok(), "an added update does not stop the prepared version: " + BuildCheck.build(pack, dump).message);
        check(BuildCheck.update(pack, dump) == 65536 && BuildCheck.update(pack, nup) == -1 && BuildCheck.played(pack, dump) == 0, "the update waits: " + BuildCheck.update(pack, dump));
        check(BuildCheck.target(pack, dump, tid, 0) == null && BuildCheck.target(pack, dump, tid, 65536) != null, "it still plays its own version, and is not taken for the update");
        check(BuildCheck.versionText(dump, Profile.of(tid), 0).equals("the base game"), "the base game in words");
        write(new File(base, "exefs/main"), nso(77, 512));
        check(BuildCheck.build(pack, dump).kind == BuildCheck.Kind.OTHER_BUILD, "other code in the version it plays is refused");
        write(new File(base, "exefs/main"), nso(16, 512));
        Files.move(new File(base, "exefs").toPath(), new File(base, "gone").toPath());
        BuildCheck.Result gone = BuildCheck.build(pack, dump);
        check(!gone.ok(), "a file without the version it plays is refused");
        Files.move(new File(base, "gone").toPath(), new File(base, "exefs").toPath());
        check(BuildCheck.build(pack, dump).ok(), "and plays again when it is back");
        check(update.profile.shaderInputs.isEmpty() && Profile.forBuild(tid, initial.profile.buildKey).shaderTotal == 3, "different versions cannot borrow inputs");
        write(new File(upd, "exefs/sdk"), nso(21, 512));
        DumpLayout.Found changed = DumpLayout.find(dump);
        check(!changed.profile.buildKey.equals(update.profile.buildKey), "same main and version with a different SDK identifies a different build");
        write(new File(upd, "exefs/sdk"), new byte[0]);
        check(DumpLayout.find(dump).error.contains("Truncated"), "a malformed module fails import");
        write(new File(upd, "exefs/main.npdm"), npdm(FIX_TID));
        check(DumpLayout.find(dump).error.contains("another title"), "version title mismatch refused");
        check(!Profile.of("040074A01BF12000").generated, "curated profile wins");
        File without = new File(Profile.registry, "040074A01BF12000.no-profile");
        Files.createDirectories(without.getParentFile().toPath()); Files.createFile(without.toPath());
        check(Profile.curated("040074A01BF12000") == null, "a game marked no-profile is prepared as a new one"); Files.delete(without.toPath());
        Profile.registry = null;
    }

    /** What a sudden restart can leave of a small file (nothing, zeros at its length, a part of it): no reader throws what its callers do not take, and the next look at the dump puts the registration right */
    private static void damaged(File pack, File dump, String tid, String key, File stamp) throws Exception {
        write(new File(pack, "shaders/v-c0ffee000001/dmsh_vk.lib"), library(tid, 3));
        File title = new File(Profile.registry, tid);
        List<File> files = new ArrayList<>(List.of(new File(pack, "pack.tsv"), stamp, new File(title, "title"), new File(title, key + "/import.tsv")));
        for (File f : title.listFiles()) if (f.getName().startsWith("dump-")) files.add(f);
        check(files.size() > 4, "the dump is registered");
        for (File f : files) {
            byte[] good = Files.readAllBytes(f.toPath());
            for (int n = -1; n < good.length; n++) {   // -1: zeros at full length, else the first n bytes
                Files.write(f.toPath(), n < 0 ? new byte[good.length] : java.util.Arrays.copyOf(good, n));
                String what = f.getName() + (n < 0 ? " of zeros" : " cut to " + n + " bytes");
                try {
                    try { Pack.read(pack).unfinishedModule(); } catch (IOException e) { /* the card says it needs preparing */ }
                    Pack.libraryProblem(pack, tid); Pack.playableLibrary(pack, tid); Pack.olderLibrary(pack, tid);
                    Profile.of(tid); Profile.forBuild(tid, key); Profile.dumpKey(dump, tid);
                    check(Profile.shownName(tid, "x").indexOf('\0') < 0, what + ": the card's name");
                    check(!f.getName().equals("pack.tsv") || n > 0 || Pack.libraryProblem(pack, tid) != null, what + ": not ready");
                    if (f.getPath().startsWith(title.getPath()) && !f.equals(stamp)) {
                        check(DumpLayout.find(dump).error == null && key.equals(Profile.dumpKey(dump, tid)) && (f.getName().startsWith("dump-") || java.util.Arrays.equals(Files.readAllBytes(f.toPath()), good)), what + ": registered again");
                    }
                } catch (RuntimeException e) { throw new AssertionError(what, e); }
            }
            Files.write(f.toPath(), good);
        }
        check(Pack.libraryProblem(pack, tid) == null, "whole again: " + Pack.libraryProblem(pack, tid));
        Files.delete(new File(pack, "shaders/v-c0ffee000001/dmsh_vk.lib").toPath());
    }

    /** A shader library of this version, scan 123456abcdef, with n empty entries (dmsh_vk_header) */
    public static byte[] library(String tid, int n) { return library(tid, n, "c0ffee000001", "abc123abc123"); }

    public static byte[] library(String tid, int n, String chain, String abi) {
        int end = 128 + 64 * n;
        java.nio.ByteBuffer b = java.nio.ByteBuffer.allocate(end + 16 + 24).order(java.nio.ByteOrder.LITTLE_ENDIAN);   // n entries of one module, which is 20 bytes of the blob
        b.putInt(0, ShaderLibs.MAGIC).putInt(4, ShaderLibs.VERSION).putInt(72, n).putInt(76, 128).putInt(84, end).putInt(88, 1).putInt(92, end).putLong(96, end + 16).putLong(104, 24);
        for (int i = 0; i < n; i++) b.putLong(128 + 64 * i, i + 1).put(128 + 64 * i + 17, (byte) 1);
        b.putInt(end + 4, 20).putInt(end + 8, 20);
        String[] text = {chain, tid, "123456abcdef", abi};
        int[] at = {24, 40, 56, 116};
        for (int i = 0; i < at.length; i++) { b.position(at[i]); b.put(text[i].getBytes(StandardCharsets.US_ASCII)); }
        return b.array();
    }

    /** What an added update or DLC says, case by case (PartText) */
    static void partText() {
        String[] said = {
            PartText.added("Game", "Update 1.2", 131072, 0, 0, 131072), PartText.added("Game", "Update 1.2", 131072, 0, -1, 131072),
            PartText.added("Game", "Update 1.1", 65536, 0, 131072, 131072), PartText.added("Game", null, -1, 131072, 0, 0),
            PartText.added("Game", null, -1, 131072, 0, 131072), PartText.added("Game", null, -1, 65536, 65536, 131072), PartText.added("Game", null, -1, 131072, -1, 131072)};
        String[] want = {"prepared in the background", "prepared together", "nothing changes", "needs a newer update", "not prepared yet", "now has this DLC", "now has this DLC"};
        boolean[] offer = {true, true, false, false, true, false, false};
        long[][] a = {{131072, 0, 0, 131072}, {131072, 0, -1, 131072}, {65536, 0, 131072, 131072}, {-1, 131072, 0, 0}, {-1, 131072, 0, 131072}, {-1, 65536, 65536, 131072}, {-1, 131072, -1, 131072}};
        for (int i = 0; i < want.length; i++) {
            check(said[i].contains(want[i]) && said[i].contains("Game"), i + ": " + said[i]);
            check(PartText.offers(a[i][0], a[i][1], a[i][2], a[i][3]) == offer[i], i + ": offers");
        }
        check(said[0].startsWith("Update 1.2 was added to Game and"), said[0]);
    }

    static void buildCheck(File repo, File run, String python) throws Exception {
        File d1 = dump(new File(run, "Game"), 2), d2 = dump(new File(run, "GameOther"), 9);
        File n1 = nup(repo, d1, new File(run, "Game.nup"), python), n2 = nup(repo, d2, new File(run, "GameOther.nup"), python);
        Pack p = pack(new File(run, "pack"), FIX_TID, "65536", "main=" + id(2), "sdk=" + id(3));

        // The pack fits the folder and the .nup made from it (the card's "Prepare again for this version" for a .nup game)
        check(BuildCheck.build(p, d1).ok(), "folder: " + BuildCheck.build(p, d1).detail);
        BuildCheck.Result r = BuildCheck.build(p, n1);
        check(r.ok(), ".nup: " + r.kind + " " + r.detail);
        check(PackCheck_buildEquivalent(p, n1) == null, "PackCheck.build's message for a fitting .nup is null");

        // Another build: the kind, the label, and every module that differs with both IDs in the detail
        r = BuildCheck.build(p, n2);
        check(r.kind == BuildCheck.Kind.OTHER_BUILD, "other build: " + r.kind);
        check("Prepare again for this version".equals(r.label()), r.label());
        check(r.detail.contains("main: pack " + id(2).substring(0, 16)) && r.detail.contains("game " + id(9).substring(0, 16)) && !r.detail.contains("sdk"), r.detail);
        check(r.message.split("\n\n")[0].endsWith("saves stay.") && r.message.contains("main: pack "), r.message);
        Pack both = pack(new File(run, "pack2"), FIX_TID, "65536", "main=" + id(4), "sdk=" + id(5));
        r = BuildCheck.build(both, d1);
        check(r.kind == BuildCheck.Kind.OTHER_BUILD && r.detail.contains("main: pack " + id(4).substring(0, 16)) && r.detail.contains("sdk: pack " + id(5).substring(0, 16)) && r.detail.contains("updates/65536/exefs/sdk"), r.detail);

        // A version the dump does not have: another kind and label, not "another build"
        Pack later = pack(new File(run, "pack3"), FIX_TID, "131072", "main=" + id(7));   // (a build the dump has under another number would be found there: sameBuildOtherVersion)
        r = BuildCheck.build(later, n1);
        check(r.kind == BuildCheck.Kind.MISSING && r.detail.contains("update/131072/exefs/main") && !r.label().contains("another build"), r.kind + " " + r.detail);
        r = BuildCheck.build(later, d1);
        check(r.kind == BuildCheck.Kind.MISSING, "folder missing: " + r.kind);

        // The base game's build (version 0: base/exefs, a .nup's base package), which the profile does not support: unsupported, said with the versions
        Pack base = pack(new File(run, "pack4"), FIX_TID, "0", "main=" + id(1));
        r = BuildCheck.build(base, n1);
        check(r.kind == BuildCheck.Kind.UNSUPPORTED && r.detail.contains("app supports 65536"), r.kind + " " + r.detail);

        // A damaged .nup: unreadable, not "another build"
        File bad = new File(run, "Bad.nup");
        byte[] b = Files.readAllBytes(n1.toPath());
        b[0x20] ^= 1;   // the TOC's SHA-256
        Files.write(bad.toPath(), b);
        r = BuildCheck.build(p, bad);
        check(r.kind == BuildCheck.Kind.UNREADABLE && r.detail.contains("SHA-256"), r.kind + " " + r.detail);

        // The game key: a folder and its .nup are one game; another update build is another
        String k1 = BuildCheck.gameKey(d1, FIX_TID), kn = BuildCheck.gameKey(n1, FIX_TID), k2 = BuildCheck.gameKey(d2, FIX_TID);
        check(k1 != null && k1.equals(FIX_TID + ":65536:" + id(2)), "folder key " + k1);
        check(k1.equals(kn), "nup key " + kn + " vs " + k1);
        check(!k1.equals(k2) && k2.equals(BuildCheck.gameKey(n2, FIX_TID)), "other key " + k2);
        check(BuildCheck.gameKey(new File(run, "none"), FIX_TID) == null, "no dump: no key");
        File baseOnly = new File(run, "BaseOnly");
        write(new File(baseOnly, "base/exefs/main"), nso(1, 4096));
        check((FIX_TID + ":0:" + id(1)).equals(BuildCheck.gameKey(baseOnly, FIX_TID)), "base-only key " + BuildCheck.gameKey(baseOnly, FIX_TID));
    }

    /** PackCheck.build is BuildCheck.build's message (PackCheck itself needs Android: its one line is repeated here) */
    static String PackCheck_buildEquivalent(Pack p, File game) { return BuildCheck.build(p, game).message; }

    static void gameList(File run) throws Exception {
        // One name per file: the shared storage's aliases, "//", a trailing '/', a symbolic link
        check(GameList.samePath("/sdcard/Switch2/nup-test/DKB.nup", "/storage/emulated/0/Switch2/nup-test/DKB.nup"), "alias");
        check(GameList.samePath("/storage/emulated/0/Switch2//DonkeyKongBananza/", "/storage/self/primary/Switch2/DonkeyKongBananza"), "slashes");
        check(!GameList.samePath("/storage/emulated/0/Switch2/A", "/storage/emulated/0/Switch2/B"), "two files");
        File real = new File(run, "linked/real"), link = new File(run, "link");
        real.mkdirs();
        Files.createSymbolicLink(link.toPath(), real.toPath());
        check(GameList.samePath(link.getPath(), real.getPath() + "/"), "link");

        // matches: the same file, or the same title and build; another title with the same key, or an unknown key, is not
        Map<String, String> keys = new HashMap<>();
        keys.put("/storage/emulated/0/Switch2/DonkeyKongBananza", "DKB:458752:e25c");
        keys.put("/storage/emulated/0/Switch2/nup-test/DKB.nup", "DKB:458752:e25c");
        keys.put("/storage/emulated/0/Switch2/old/DKB", "DKB:0:a1dd");
        keys.put("/storage/emulated/0/Switch2/MKW.nup", "MKW:0:d00e");
        List<E> list = new ArrayList<>(List.of(
                new E("040074A01BF12000", "/storage/emulated/0/Switch2/DonkeyKongBananza", 0, false),
                new E("0400C3F00006E000", "/sdcard/Switch2/MKW.nup", 0, false)));
        java.util.function.Function<E, String> keyOf = e -> keys.get(Frontend.normal(e.dir));
        check(GameList.matches(list, "040074A01BF12000", "/sdcard/Switch2/nup-test/DKB.nup", "DKB:458752:e25c", keyOf).equals(List.of(0)), "same build");
        check(GameList.matches(list, "0400C3F00006E000", "/storage/emulated/0/Switch2/MKW.nup/", null, keyOf).equals(List.of(1)), "same file, key unknown");
        check(GameList.matches(list, "040074A01BF12000", "/storage/emulated/0/Switch2/old/DKB", "DKB:0:a1dd", keyOf).isEmpty(), "another build is not matched");
        check(GameList.matches(list, "0400C3F00006E000", "/x", "DKB:458752:e25c", keyOf).isEmpty(), "another title with the same key");
        check(GameList.others(list, "040074A01BF12000", "/storage/emulated/0/Switch2/old/DKB", "DKB:0:a1dd", keyOf).equals(List.of(0)), "another dump: asked");
        check(GameList.others(list, "040074A01BF12000", "/sdcard/Switch2/nup-test/DKB.nup", "DKB:458752:e25c", keyOf).isEmpty(), "the same build: not asked");

        // collapse: the four cards of DKB, MKW, DKB, MKW (a folder and its .nup, two spellings of one .nup) become two; the ready one is kept
        List<E> four = List.of(
                new E("040074A01BF12000", "/storage/emulated/0/Switch2/DonkeyKongBananza", 5, false),
                new E("0400C3F00006E000", "/storage/emulated/0/Switch2/MKW.nup", 0, false),
                new E("040074A01BF12000", "/storage/emulated/0/Switch2/nup-test/DKB.nup", 1, true),
                new E("0400C3F00006E000", "/sdcard/Switch2/MKW.nup", 0, true));
        List<E> two = GameList.collapse(four, keyOf, e -> e.ready);
        check(two.size() == 2 && two.get(0) == four.get(2) && two.get(1) == four.get(3), "ready kept: " + two);
        // none ready: the one played last; same time: the one added last
        List<E> none = List.of(four.get(0), new E("040074A01BF12000", "/sdcard/Switch2/nup-test/DKB.nup", 1, false));
        check(GameList.collapse(none, keyOf, e -> e.ready).equals(List.of(none.get(0))), "used kept");
        List<E> tie = List.of(new E("0400C3F00006E000", "/storage/emulated/0/Switch2/MKW.nup", 0, false), new E("0400C3F00006E000", "/sdcard/Switch2/MKW.nup", 0, false));
        check(GameList.collapse(tie, keyOf, e -> e.ready).equals(List.of(tie.get(1))), "latest kept");
        // an update is the same game: one card, the newest version; entries whose build cannot be told stay
        E base = new E("0100F43008C44000", "/g/base.nup", 9, false), update = new E("0100F43008C44000", "/g/update.nup", 0, false), other = new E("0100F43008C44000", "/g/other.nup", 1, false);
        keys.put("/g/base.nup", "0100F43008C44000:0-9410"); keys.put("/g/update.nup", "0100F43008C44000:393216-65bd"); keys.put("/g/other.nup", "0100F43008C44000:393216-77aa");
        check(GameList.version(keys.get("/g/update.nup")) == 393216 && GameList.version("DKB:458752:e25c") == 458752 && GameList.version("DKB:0:a1dd") == 0 && GameList.version(null) == -1, "version of a key");
        check(GameList.collapse(List.of(base, update), keyOf, e -> e.ready).equals(List.of(update)) && GameList.collapse(List.of(update, base), keyOf, e -> e.ready).equals(List.of(update)), "newest version kept");
        check(GameList.collapse(List.of(base, update, other), keyOf, e -> e.ready).equals(List.of(other)), "same version: the one played last");
        // the older one is prepared, the update is not: the card stays playable, and the update is the one that waits
        check(GameList.collapse(List.of(base, update), keyOf, e -> e == base).equals(List.of(base)), "playable kept until the update is prepared");
        check(GameList.newer(List.of(base, update), base, keyOf) == update && GameList.newer(List.of(base, update), update, keyOf) == null, "the waiting update");
        check(GameList.collapse(List.of(base, update), keyOf, e -> true).equals(List.of(update)), "both prepared: the newest");
        check(GameList.collapse(List.of(base, update, four.get(0)), keyOf, e -> e.ready).equals(List.of(update, four.get(0))), "another title stays");
        List<E> keep = List.of(four.get(0), new E("040074A01BF12000", "/gone/a", 0, false), new E("040074A01BF12000", "/gone/b", 0, false));
        check(GameList.collapse(keep, keyOf, e -> e.ready).size() == 3, "unknown builds are not merged");
        // transitive: a folder, its .nup by one spelling and by another
        List<E> chain = List.of(four.get(0), four.get(2), new E("040074A01BF12000", "/sdcard/Switch2/nup-test//DKB.nup", 9, false));
        check(GameList.collapse(chain, keyOf, e -> e.ready).equals(List.of(chain.get(1))), "transitive");
    }

    static void real(String[] a) throws Exception {
        File game = new File(a[1]), run = new File(a[2]);
        String[] builds = java.util.Arrays.copyOfRange(a, 5, a.length);
        Pack p = pack(new File(run, "realpack"), a[3], a[4], builds);
        BuildCheck.Result r = BuildCheck.build(p, game);
        String k = BuildCheck.gameKey(game, a[3]);
        if (!r.ok()) { System.out.println("real " + r.kind + ": " + r.detail + " | " + r.message); System.exit(1); }
        DumpLayout.Found f = DumpLayout.find(game);   // what Prepare checks: the layout, the build, the RomFS (romfs_check)
        if (f.error != null || f.version != Long.parseLong(a[4])) { System.out.println("real find: " + f.version + " " + f.error); System.exit(1); }
        System.out.println("real ok key=" + k);
    }
}
