package dev.nxnative.android.library;

import dev.nxnative.android.formats.CopyPlan;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/**
 * StorageScan on the JVM (app/tests/test_launcher.py): the save guard (a save, inside it, holding it, its working siblings, through "..", through a link,
 * outside the app's folders), what the scan lists and what it keeps (the current shader library, a listed game's pack, the newest log, the game's cache storage,
 * a replaced pack still needed), "Remove game data", and a deletion that leaves every save and a link's target as they were. Prints "ok" or throws.
 */
public final class StorageScanTest {
    private static void check(boolean c, String what) { if (!c) throw new AssertionError(what); }

    private static File put(File f, String text) throws IOException {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), text.getBytes(StandardCharsets.UTF_8));
        return f;
    }

    private static boolean listed(List<StorageScan.Item> l, File f) {
        for (StorageScan.Item i : l) if (i.file.getAbsolutePath().equals(f.getAbsolutePath())) return true;
        return false;
    }

    private static StorageScan.Kind kind(List<StorageScan.Item> l, File f) {
        for (StorageScan.Item i : l) if (i.file.getAbsolutePath().equals(f.getAbsolutePath())) return i.kind;
        return null;
    }

    static void originals(File root) throws IOException {
        File ext = new File(root, "app");
        File imported = put(new File(root, "Download/game.xci"), "keep"), used = put(new File(root, "Download/used.nsp"), "keep"), saved = put(new File(root, "dump/saves/x/save.bin"), "keep");
        StorageScan.Roots r = new StorageScan.Roots(ext, null, null, null);
        r.parts.add(used);
        r.saves.add(saved.getParentFile());
        assert !StorageScan.needed(r, imported) : "nothing uses it";
        assert StorageScan.needed(r, used) : "a listed game is read from it";
        assert StorageScan.needed(r, used.getParentFile()) : "a listed game lies in it";
        assert StorageScan.needed(r, new File(root, "dump")) : "a save lies in it";
        assert StorageScan.needed(r, put(new File(ext, "games/copied.xci"), "keep")) : "the app's own file";
    }

    public static void main(String[] args) throws IOException {
        originals(new File("originals").getCanonicalFile());
        File base = new File(".").getCanonicalFile();
        File ext = new File(base, "ext"), files = new File(base, "files"), cache = new File(base, "cache"), nb = new File(base, "nobackup"), outside = new File(base, "outside");
        for (File f : new File[] {ext, files, cache, nb, outside}) f.mkdirs();
        String A = "040074A01BF12000", B = "0400C3F00006E000", C = "0100000000001000", D = "0100000000002000", CUR = "c0ffee000001", OLD = "c0ffee000000";

        // Cache entries can change while the confirmation is on screen.
        File updates = new File(cache, "updates");
        File moved = put(new File(updates, "old.apk"), "before");
        File changed = put(new File(updates, "part/file"), "before");
        File single = put(new File(cache, "driver-test.zip"), "before");
        StorageScan.Roots cacheOnly = new StorageScan.Roots(null, null, cache, null);
        List<StorageScan.Item> selected = StorageScan.scan(cacheOnly, List.of(), CUR, null);
        check(StorageScan.total(selected) == 18, "scan before confirmation");
        File away = new File(outside, "moved.apk");
        Files.move(moved.toPath(), away.toPath());
        put(changed, "new");
        put(single, "x");
        StorageScan.Result removed = StorageScan.delete(cacheOnly, selected);
        check(removed.problems.isEmpty() && removed.freed == 4 && away.isFile() && !changed.exists() && !single.exists(),
                "only files actually removed count, got " + removed.freed);
        check(StorageScan.delete(cacheOnly, selected).freed == 0, "missing files earn no credit");

        // Saves: the app's default, a backup, a legacy private one, a save picked inside the app's temp folder, a picked one beside its device save and working files
        File saveA = put(new File(ext, "saves/" + A + "/save.bin"), "SAVE").getParentFile();
        put(new File(ext, "saves/" + A + "_device/d.bin"), "DEV");
        put(new File(ext, "save-backups/" + A + "/20260101-000000/main/save.bin"), "BK");
        put(new File(files, "save/" + A + "/save.bin"), "OLD");
        File pickedInTemp = put(new File(ext, "temp/" + D + "/mysave/s.bin"), "PICK").getParentFile();
        File picked = put(new File(ext, "custom/mysave/s.bin"), "PICK2").getParentFile();
        File pickedDev = put(new File(ext, "custom/mysave_device/d.bin"), "PICK2D").getParentFile();
        File pickedLock = put(new File(ext, "custom/mysave.lock"), "");
        put(new File(ext, "custom/other.txt"), "x");
        StorageScan.Roots r = new StorageScan.Roots(ext, files, cache, nb).save(saveA).save(pickedInTemp).save(picked);

        // The guard
        check(StorageScan.refuse(r, saveA) != null, "the save itself");
        check(StorageScan.refuse(r, new File(saveA, "save.bin")) != null, "inside the save");
        check(StorageScan.refuse(r, new File(ext, "saves")) != null, "the saves folder");
        check(StorageScan.refuse(r, new File(ext, "save-backups/" + A)) != null, "a backup");
        check(StorageScan.refuse(r, new File(files, "save")) != null, "the legacy private save");
        check(StorageScan.refuse(r, new File(ext, "save-import/x")) != null, "a save being imported");
        check(StorageScan.refuse(r, new File(ext, "saves/" + A + "_device")) != null, "the device save");
        check(StorageScan.refuse(r, new File(ext, "temp/" + D)) != null, "a folder holding a picked save");
        check(StorageScan.refuse(r, new File(ext, "custom")) != null, "the folder holding a picked save");
        check(StorageScan.refuse(r, pickedDev) != null && StorageScan.refuse(r, pickedLock) != null, "a picked save's siblings");
        check(StorageScan.refuse(r, new File(ext, "custom/other.txt")) == null, "a file beside a picked save not named after it");
        check(StorageScan.refuse(r, new File(ext, "packs/../saves/" + A)) != null, "through ..");
        check(StorageScan.refuse(r, ext) != null && StorageScan.refuse(r, cache) != null, "an app folder itself");
        check(StorageScan.refuse(r, new File(outside, "x")) != null && StorageScan.refuse(r, base) != null, "outside the app's folders");
        check(StorageScan.refuse(r, null) != null, "null");
        File toSave = new File(ext, "link-to-save");
        Files.createSymbolicLink(toSave.toPath(), saveA.toPath());
        check(StorageScan.refuse(r, toSave) != null, "a link that names a save");

        // Packs: A listed with this version's library, an old one and a restamp leftover; E listed with only an old library; B not listed
        String E = "0100000000003000";
        File packA = put(new File(ext, "packs/" + A + "/pack.tsv"), "p").getParentFile();
        File curLib = put(new File(packA, "shaders/v-" + CUR + "/dmsh_vk.lib"), "CURRENT");
        File oldLib = put(new File(packA, "shaders/v-" + OLD + "/dmsh_vk.lib"), "OLDER-LIB").getParentFile();
        File restamp = put(new File(packA, "shaders/.restamp-" + CUR + "/dmsh_vk.lib"), "half").getParentFile();
        File alias = new File(ext, "packs/" + D);
        Files.createSymbolicLink(alias.toPath(), packA.toPath());
        List<StorageScan.Listed> one = List.of(new StorageScan.Listed(A, new File(outside, "offline").getPath(), packA.getPath()));
        StorageScan.Roots packsOnly = new StorageScan.Roots(ext, null, null, null).save(pickedInTemp);
        long estimate = StorageScan.total(StorageScan.scan(packsOnly, one, CUR, null));
        Files.delete(alias.toPath());
        check(estimate == 13, "count the old library and restamp once through linked packs, got " + estimate);
        File packE = put(new File(ext, "packs/" + E + "/pack.tsv"), "p").getParentFile();
        File onlyOld = put(new File(packE, "shaders/v-" + OLD + "/dmsh_vk.lib"), "PLAYED").getParentFile();
        File layerE = put(new File(packE, "shaders/layer/built.tsv"), "x").getParentFile();   // the shader layer built while playing (LayerDir): its own item, deletable
        File packB = put(new File(ext, "packs/" + B + "/pack.tsv"), "p").getParentFile();
        File partial = put(new File(ext, "packs/" + A + ".partial/pack.tsv"), "p").getParentFile();
        File replacedA = put(new File(ext, "packs/" + A + ".replaced/pack.tsv"), "p").getParentFile();
        File replacedC = put(new File(ext, "packs/" + C + ".replaced/pack.tsv"), "p").getParentFile();   // C's pack missing: recover puts it back
        // Copies, logs, temp, drivers, the packer, the cache, DLC links
        File part = put(new File(ext, "games/x.nup.part"), "cut");
        File minePart = put(new File(ext, "games/mine.part/a"), "mine").getParentFile();
        File nested = put(new File(ext, "games/tree.part/sub/game.nup"), "game");
        File extra = put(new File(ext, "games/updates.part/sub/one.nup"), "update");
        File legacy = put(new File(ext, "games/unlisted.part/x"), "left").getParentFile();
        File companion = put(new File(ext, "games/addon.nup.part"), "addon");
        r.parts.add(extra);
        r.parts.add(companion);
        File copyA = put(new File(ext, "games/dkb/base/main"), "g").getParentFile().getParentFile();
        File update = put(new File(ext, "games/update-of-a.nup"), "nup");
        r.parts.add(update);
        File orphan = put(new File(ext, "games/orphan.nup"), "nup");
        File log1 = put(new File(ext, "logs/" + A + "-20260101-000000.log"), "l1"), dig1 = put(new File(ext, "logs/" + A + "-20260101-000000.digest.txt"), "d1");
        File log2 = put(new File(ext, "logs/" + A + "-20260102-000000.log"), "l2"), logB = put(new File(ext, "logs/" + B + "-20260101-000000.log"), "lb");
        File tempA = put(new File(ext, "temp/" + A + "/vk_pipelines-fp0.bin"), "pc").getParentFile();
        File cacheA = put(new File(ext, "temp/" + A + "_cache0/c.bin"), "cs").getParentFile();
        File root = put(new File(ext, "root/cheats/x"), "c").getParentFile();
        File inst = put(new File(files, "gpu_drivers/.installing/x"), "i").getParentFile();
        put(new File(files, "gpu_drivers/foo/meta.json"), "{}");
        File repFoo = put(new File(files, "gpu_drivers/.replaced-foo/meta.json"), "{}").getParentFile();
        File repBar = put(new File(files, "gpu_drivers/.replaced-bar/meta.json"), "{}").getParentFile();
        put(new File(files, "gpu_drivers/blocked"), "unrelated");
        File blocked = put(new File(files, "gpu_drivers/.replaced-blocked/meta.json"), "{}").getParentFile();
        put(new File(files, "gpu_drivers/empty/meta.json"), "");
        File emptyDriver = put(new File(files, "gpu_drivers/.replaced-empty/meta.json"), "{}").getParentFile();
        File packTmp = put(new File(files, "pack/0123456789abcdef.tmp/x"), "t").getParentFile();
        File packCur = put(new File(files, "pack/0123456789abcdef/x"), "t").getParentFile();
        File upOld = put(new File(cache, "updates/old.apk"), "apk"), upKeep = put(new File(cache, "updates/keep.apk"), "apk2");
        File drvZip = put(new File(cache, "driver-123.zip"), "z"), fb = put(new File(cache, "dm_fileback_AbC123"), "fb"), other = put(new File(cache, "other.bin"), "o");
        File target = put(new File(outside, "dlc.nca"), "DLC");
        File aocA = new File(files, "aoc/" + A);
        aocA.mkdirs();
        Files.createSymbolicLink(new File(aocA, "dlc.nca").toPath(), target.toPath());

        List<StorageScan.Listed> games = new ArrayList<>();
        games.add(new StorageScan.Listed(A, copyA.getPath(), packA.getPath()));
        games.add(new StorageScan.Listed(E, "/sdcard/Switch2/e", packE.getPath()));
        games.add(new StorageScan.Listed(D, "/sdcard/Switch2/d", "/sdcard/Switch2/d-work/android-pack"));
        games.add(new StorageScan.Listed(E, minePart.getPath(), null));
        games.add(new StorageScan.Listed(E, nested.getPath(), null));
        File linkedGame = new File(ext, "games/linkedGame.part/game.nup");
        linkedGame.getParentFile().mkdirs();
        Files.createSymbolicLink(linkedGame.toPath(), nested.toPath());
        games.add(new StorageScan.Listed(E, linkedGame.getPath(), null));
        List<StorageScan.Item> unrecorded = StorageScan.scan(r, games, CUR, upKeep);
        check(kind(unrecorded, part) == StorageScan.Kind.UNUSED_COPIES && !kind(unrecorded, part).preselected, "no record for the old copy");
        r.unfinished = minePart;
        check(!listed(StorageScan.scan(r, games, CUR, upKeep), minePart), "even a stale record cannot take a listed folder");
        r.unfinished = linkedGame.getParentFile();
        check(!listed(StorageScan.scan(r, games, CUR, upKeep), r.unfinished), "the listed path through a link still needs the folder holding the link");
        r.unfinished = part;
        List<StorageScan.Item> l = StorageScan.scan(r, games, CUR, upKeep);
        check(!listed(l, minePart) && !listed(l, nested.getParentFile().getParentFile()), "a listed .part folder or a game inside one is in use");
        check(!listed(l, companion) && !listed(l, extra.getParentFile().getParentFile()), "listed games' files stay, even nested");
        check(kind(l, legacy) == null || !kind(l, legacy).preselected, "a .part folder is not clearable by default");
        r.unfinished = null;
        for (StorageScan.Item it : l) if (it.file.equals(part))
            check(!StorageScan.delete(r, List.of(it)).problems.isEmpty() && part.isFile(), "the record must still name it at deletion");
        r.unfinished = part;

        check(kind(l, oldLib) == StorageScan.Kind.OLD_SHADERS, "an old library beside the current one: " + l);
        check(!listed(l, curLib.getParentFile()) && !listed(l, packA), "never the current library or a listed game's pack");
        check(!listed(l, onlyOld), "an old library the game still plays (no current one)");
        check(kind(l, restamp) == StorageScan.Kind.UNFINISHED && kind(l, partial) == StorageScan.Kind.UNFINISHED && kind(l, replacedA) == StorageScan.Kind.UNFINISHED, "pack leftovers");
        check(!listed(l, replacedC), "a replaced pack whose pack is missing");
        check(kind(l, packB) == StorageScan.Kind.UNUSED_PACKS && !listed(l, packE), "packs of no listed game");
        check(kind(l, layerE) == StorageScan.Kind.LAYER && !listed(l, packE) && !listed(l, onlyOld), "a listed game's shader layer is its own item; its pack and library stay");
        check(kind(l, part) == StorageScan.Kind.UNFINISHED && kind(l, orphan) == StorageScan.Kind.UNUSED_COPIES && !listed(l, copyA) && !listed(l, update), "copies");
        check(kind(l, log1) == StorageScan.Kind.OLD_LOGS && kind(l, dig1) == StorageScan.Kind.OLD_LOGS && !listed(l, log2) && !listed(l, logB), "old logs, the newest kept");
        check(kind(l, tempA) == StorageScan.Kind.GAME_TEMP && !listed(l, cacheA) && !listed(l, new File(ext, "temp/" + D)), "temp: not cache storage, not a folder holding a save");
        check(!listed(l, root), "never the host's root folder");
        check(kind(l, inst) == StorageScan.Kind.UNFINISHED && kind(l, repFoo) == StorageScan.Kind.UNFINISHED && !listed(l, repBar), "driver leftovers");
        check(!listed(l, blocked), "a blocked driver rollback is still needed");
        check(!listed(l, emptyDriver), "an empty metadata file is no replacement");
        check(kind(l, packTmp) == StorageScan.Kind.UNFINISHED && !listed(l, packCur), "the packer's stopped unpack");
        check(kind(l, upOld) == StorageScan.Kind.DOWNLOADS && !listed(l, upKeep) && kind(l, drvZip) == StorageScan.Kind.DOWNLOADS, "downloads");
        check(kind(l, fb) == StorageScan.Kind.FILEBACK && !listed(l, other), "RAM saver files; nothing unknown");
        for (StorageScan.Item i : l) check(StorageScan.refuse(r, i.file) == null, "every listed item passes the guard: " + i);
        check(StorageScan.total(l) > 0 && StorageScan.bytes(1536).equals("2 KB") && StorageScan.bytes(3L << 30).equals("3.00 GB"), "sizes");

        // Remove game data: A's pack (with its libraries), temp, logs, DLC links; for D (pack elsewhere, save picked in its temp) nothing of the temp folder
        List<StorageScan.Item> ga = StorageScan.gameData(r, games.get(0), games);
        check(listed(ga, packA) && listed(ga, tempA) && listed(ga, log2) && listed(ga, aocA) && !listed(ga, copyA), "game data of A: " + ga);
        for (StorageScan.Item i : ga) check(i.kind == StorageScan.Kind.GAME_DATA, "game data kind");
        check(StorageScan.gameData(r, games.get(2), games).isEmpty(), "game data of D: its temp holds a save, its pack is outside");
        List<StorageScan.Listed> twice = new ArrayList<>(games);
        twice.add(new StorageScan.Listed(A, "/sdcard/Switch2/a2", packA.getPath()));
        check(!listed(StorageScan.gameData(r, games.get(0), twice), packA), "a pack another entry uses is not taken");

        // Deletion: everything listed and A's data; an item pointing at a save is refused; every save and the link's target stay
        List<StorageScan.Item> all = new ArrayList<>(l);
        all.addAll(ga);
        all.add(new StorageScan.Item(StorageScan.Kind.OLD_LOGS, saveA, "forged", 4));
        all.add(new StorageScan.Item(StorageScan.Kind.OLD_LOGS, new File(ext, "custom"), "forged", 4));
        StorageScan.Result res = StorageScan.delete(r, StorageScan.distinct(all));
        check(res.problems.size() == 2, "two refused: " + res.problems);
        check(new File(minePart, "a").isFile() && nested.isFile() && extra.isFile() && companion.isFile(), "all the players' files stay");
        check(!packA.exists() && !oldLib.exists() && !packB.exists() && !fb.exists() && !log1.exists() && !aocA.exists() && !Files.exists(new File(aocA, "dlc.nca").toPath()), "removed");
        check(new File(saveA, "save.bin").isFile() && new File(ext, "saves/" + A + "_device/d.bin").isFile() && new File(ext, "save-backups/" + A + "/20260101-000000/main/save.bin").isFile()
                && new File(files, "save/" + A + "/save.bin").isFile() && new File(pickedInTemp, "s.bin").isFile() && new File(picked, "s.bin").isFile()
                && new File(pickedDev, "d.bin").isFile() && pickedLock.isFile(), "every save stays");
        check(target.isFile() && cacheA.isDirectory() && root.isDirectory() && other.isFile() && upKeep.isFile() && packCur.isDirectory() && onlyOld.isDirectory(), "what was not listed stays");

        // What a preparation left (Remove game): the private results under this title ID, and in the work folder beside the game only the job's own files
        String key = B + "-5-abc";
        List<File> mine = List.of(put(new File(nb, "split.scan/" + key + "/1.pkl"), "x").getParentFile(), put(new File(nb, "xlate/" + key + "/a"), "x").getParentFile(),
                put(new File(nb, "shader-index/" + B + "/" + key + ".tsv"), "x").getParentFile(), put(new File(nb, "gpu-leases/" + B + "/k"), "").getParentFile(),
                put(new File(nb, "generated-profiles/" + B + "/title"), "x").getParentFile(), put(new File(cache, "prepare/" + key + "/heads"), "x").getParentFile(), put(new File(files, "auto-mode/" + B), "7"));
        List<File> theirs = List.of(put(new File(nb, "xlate/" + C + "-5-abc/a"), "x"), put(new File(nb, "generated-profiles/" + C + "/title"), "x"), put(new File(nb, "generated-profiles/" + B + ".no-profile"), ""),
                put(new File(nb, "prepare_queue"), "x"), put(new File(cache, "prepare/" + C + "/heads"), "x"), put(new File(files, "auto-mode/" + C), "7"));
        File dl = new File(outside, "Download"), game = put(new File(dl, "Game [" + B + "].nup"), "GAME"), work = new File(dl, B + "-work"), job = new File(work, "5-abc/ondevice");
        for (String n : new String[] {"split/pkg/a.bin", "split/complete", "lib/v-1/dmsh_vk.lib", "logs/split.log", "pack-process", "job.json"}) put(new File(job, n), "JOB");
        List<File> foreign = List.of(put(new File(dl, "holiday.jpg"), "PHOTO"), put(new File(work, "notes.txt"), "MINE"), put(new File(job, "env.txt"), "MINE"), put(new File(dl, C + "-work/ondevice/job.json"), "C"));
        File linked = put(new File(outside, "music/song.ogg"), "SONG");
        Files.createSymbolicLink(new File(job, "xlate").toPath(), linked.getParentFile().toPath());
        StorageScan.Listed gone = new StorageScan.Listed(B, game.getPath(), new File(ext, "packs/" + B).getPath());
        List<StorageScan.Listed> with = new ArrayList<>(games);
        with.add(gone);
        StorageScan.Roots r2 = new StorageScan.Roots(ext, files, cache, nb).save(saveA);
        List<StorageScan.Item> left = StorageScan.preparation(r2, gone, with, List.of(job));
        for (File f : mine) check(listed(left, f), "left by the preparation: " + f + " in " + left);
        check(left.size() == mine.size() + 1 && listed(left, job), "nothing else: " + left);
        with.add(new StorageScan.Listed(B, "/sdcard/other.nup", null));
        check(StorageScan.preparation(r2, gone, with, List.of()).isEmpty(), "another entry with this title ID keeps the private results");
        check(!StorageScan.delete(new StorageScan.Roots(ext, files, cache, nb), List.of(left.get(left.size() - 1))).problems.isEmpty() && new File(job, "job.json").isFile(), "a folder no job proves is refused");
        File saveInJob = put(new File(dl, "s-work/ondevice/logs/save/s.bin"), "SAVE").getParentFile(), sJob = saveInJob.getParentFile().getParentFile();
        check(StorageScan.preparation(new StorageScan.Roots(ext, files, cache, nb).save(saveInJob), gone, with, List.of(sJob)).isEmpty(), "a job folder that holds a save is left whole");
        put(new File(job, "job.json"), "J");
        StorageScan.Result lr = StorageScan.delete(r2, left);
        check(lr.freed == StorageScan.total(left) - 2, "job changed after scan, link target stays");
        check(lr.problems.isEmpty(), "all removed: " + lr.problems);
        for (File f : mine) check(!f.exists(), "gone: " + f);
        for (File f : theirs) check(f.isFile(), "another game's, or nobody's: " + f);
        for (File f : foreign) check(f.isFile(), "a foreign file stays: " + f);
        check(List.of(job.list()).equals(List.of("env.txt")) && game.isFile() && linked.isFile() && new File(saveA, "save.bin").isFile() && new File(saveInJob, "s.bin").isFile(), "the game, the saves and a link's target stay");
        File clean = put(new File(dl, "0400000000009000-work/5-abc/ondevice/job.json"), "J").getParentFile();
        r2.jobs.add(clean);
        StorageScan.delete(r2, List.of(new StorageScan.Item(StorageScan.Kind.GAME_DATA, clean, "", 0)));
        check(!clean.getParentFile().getParentFile().exists() && dl.isDirectory(), "a work folder with nothing else in it goes whole, never the folder it is in");

        // A game with everything the app ever makes for it: after Remove game no path names it any more but its saves and the player's own files
        String G = "0400000000007000", key2 = G + "-0-aa", now = G + "-327680-bb";
        for (String n : new String[] {"packs/" + key2 + "/pack.tsv", "packs/" + now + "/pack.tsv", "packs/" + now + "/shaders/v-" + CUR + "/dmsh_vk.lib", "temp/" + G + "/x/pipelines.bin", "logs/" + G + "-1.log", "readiness-" + G + ".txt"})
            put(new File(ext, n), "x");
        for (String n : new String[] {"split.scan/" + now + "/a", "xlate/" + now + "/a", "shader-index/" + G + "/" + now + ".tsv", "gpu-leases/" + G + "/k-play", "glslc/" + G + "/k/glslc_capture/a", "generated-profiles/" + G + "/title"})
            put(new File(nb, n), "x");
        put(new File(files, "aoc/" + G + "/a"), "x"); put(new File(files, "auto-mode/" + G), "x"); put(new File(files, "auto-mode/" + G + ".mem"), "x"); put(new File(cache, "prepare/" + now + "/heads"), "x");
        List<File> stay = new ArrayList<>(List.of(put(new File(ext, "saves/" + G + "/save.bin"), "SAVE"), put(new File(ext, "saves/" + G + "_device/d.bin"), "SAVE"), put(new File(ext, "save-backups/" + G + "/1/save.bin"), "SAVE"),
                put(new File(files, "cheats/" + G + "/mine.txt"), "MINE"), put(new File(dl, "Game [" + G + "].nup"), "GAME"), put(new File(ext, "packs/" + C + "-0-aa/pack.tsv"), "OTHER")));
        File gJob = put(new File(dl, G + "-work/327680-bb/ondevice/job.json"), "J").getParentFile();
        put(new File(gJob, "split/a"), "x"); put(new File(gJob, "logs/split.log"), "x");
        StorageScan.Listed gg = new StorageScan.Listed(G, stay.get(4).getPath(), new File(ext, "packs/" + now).getPath());
        StorageScan.Roots r3 = new StorageScan.Roots(ext, files, cache, nb).save(new File(ext, "saves/" + G));
        List<StorageScan.Item> whole = new ArrayList<>(StorageScan.gameData(r3, gg, List.of(gg)));
        whole.addAll(StorageScan.preparation(r3, gg, List.of(gg), List.of(gJob)));
        check(StorageScan.delete(r3, whole).problems.isEmpty(), "the whole game goes");
        for (File f : stay) check(f.isFile() && f.length() > 0, "stays: " + f);
        List<String> left2 = new ArrayList<>();
        try (java.util.stream.Stream<java.nio.file.Path> all2 = Files.walk(base.toPath())) {
            all2.filter(p -> p.toFile().isFile() && p.toString().contains(G)).filter(p -> !stay.contains(p.toFile())).forEach(p -> left2.add(p.toString()));
        }
        check(left2.isEmpty(), "nothing else of the game stays: " + left2);
        System.out.println("ok");
    }
}
