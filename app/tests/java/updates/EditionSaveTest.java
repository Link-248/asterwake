package dev.nxnative.android.updates;

import dev.nxnative.android.library.*;
import dev.nxnative.android.settings.Prefs;
import java.io.*;
import java.nio.file.*;
import java.util.List;
import static dev.nxnative.android.library.GameListProbe.*;
import static dev.nxnative.android.saves.SavePickerTest.*;
import static dev.nxnative.android.updates.UpdateBackupUi.items;

public class EditionSaveTest {
    static final String APP = "010015100B514000", EDITION = "040015100B514001";
    static final String OTHER = "2".repeat(32), REMOVED = "3".repeat(32);
    static final File game = new File("dump").getAbsoluteFile();

    static Game card(String title, File pack) { return new Game(title, "Game", game.getPath(), pack.getPath()); }
    static String slot(File dir) throws IOException { return Files.readString(new File(dir, "slot").toPath()); }
    public static void main(String[] args) throws Exception {
        Screen c = new Screen();
        File root = AppStorage.root(c);
        var prefs = Prefs.of(c);
        version(new File(game, "base/program/0"), APP, 16, true);
        version(new File(game, "updates/65536/program/1"), EDITION, 17, true);
        File packDir = new File("edition-pack");
        pack(packDir, EDITION, "65536", "main=" + id(17));
        Files.writeString(new File(packDir, "pack.tsv").toPath(), "program\t1\napplication\t" + APP + "\n", StandardOpenOption.APPEND);
        Game card = card(EDITION, packDir), base = card(APP, new File("base-pack"));
        File save = AppStorage.save(c, Pack.read(packDir).saveId(EDITION));
        File earlier = Prefs.oldSaveDefault(game, APP);
        write(new File(Users.saveDir(earlier, OTHER), "slot"), "earlier");
        assert Folders.save(c, card).equals(earlier);
        String program = APP.substring(0, 14) + "01";
        File soloPack = new File("solo-pack");
        String owner = pack(soloPack, program, "0", "main=" + id(18)).saveId(program);
        Game solo = new Game(program, "Game", new File("solo-dump").getAbsolutePath(), soloPack.getPath());
        version(new File(solo.gameDir, "base"), program, 18, true);
        File oldSolo = Prefs.oldSaveDefault(new File(solo.gameDir), program);
        write(new File(oldSolo, "slot"), "solo");
        assert owner.equals(program) && Prefs.gameKey("x", owner).equals("x@" + APP);
        assert Prefs.markSaveInitialized(c, Pack.read(packDir).saveId(EDITION));
        assert Folders.save(c, card).equals(save) && Folders.save(c, base).equals(save);
        assert Folders.save(c, solo).equals(oldSolo) : "application marker hid the standalone save";
        prefs.getAll().keySet().forEach(k -> prefs.edit().remove(k).apply());
        assert Prefs.markSaveInitialized(c, owner);
        assert Folders.save(c, card).equals(earlier) : "standalone marker hid the application save";
        prefs.getAll().keySet().forEach(k -> prefs.edit().remove(k).apply());
        prefs.edit().putString("save_migrated@" + APP, oldSolo.getPath()).apply();
        assert Folders.save(c, solo).equals(AppStorage.save(c, owner)) && Folders.save(c, card).equals(earlier);
        Prefs.migratedFrom(c, APP, earlier.getPath());
        assert oldSolo.getPath().equals(Prefs.migratedFrom(c, owner));
        prefs.getAll().keySet().forEach(k -> prefs.edit().remove(k).apply());
        prefs.edit().putString("save_migrated@" + APP, earlier.getPath()).apply();
        assert Folders.save(c, solo).equals(oldSolo) && slot(oldSolo).equals("solo");
        prefs.edit().putString("save_migrated@" + owner, oldSolo.getPath()).apply();
        assert Folders.save(c, solo).equals(AppStorage.save(c, owner)) : "migration before shared settings";
        Prefs.migratedFrom(c, owner, oldSolo.getPath());
        assert earlier.getPath().equals(Prefs.migratedFrom(c, APP));
        assert Folders.save(c, card).equals(save);
        write(new File(save, "slot"), "first");
        write(new File(SaveStore.device(save), "slot"), "shared");
        for (String uid : List.of(OTHER, REMOVED)) write(new File(Users.saveDir(save, uid), "slot"), uid);
        File stale = new File("old-pick").getAbsoluteFile();
        write(new File(stale, "slot"), "unrelated");
        Prefs.folder(c, "save_" + EDITION, stale.getPath());
        assert save.equals(Folders.save(c, card)) : "Play uses " + save + ", card uses " + Folders.save(c, card);
        File copy = new File("copy").getAbsoluteFile();
        Files.createDirectory(copy.toPath());
        SaveFolderTest.copy(c, card, copy);
        assert Folders.save(c, card).equals(copy) && Folders.save(c, base).equals(copy);
        assert SaveWork.backups(card).equals(SaveWork.backups(base)) && SaveWork.backups(card).getName().equals(APP);
        assert SaveWork.appBackups(c, card).equals(SaveWork.appBackups(c, base));
        SaveStore.backup(stale, Prefs.backupsDir(game, EDITION), "earlier");
        SaveStore.backup(stale, SaveZip.appBackups(root, EDITION), "local");
        assert backups(c, card).size() == 2 && backups(c, base).isEmpty();
        assert backups(c, card).stream().allMatch(b -> b.source.equals(stale.getPath()));
        prefs.edit().putString("users", OTHER + "\tOther\n").apply();
        Game.save(c, List.of(card, base));
        List<UpdateBackup.Item> all = items(c);
        assert all.size() == 2 && all.stream().allMatch(it -> it.lock.equals(copy) && it.titleId.equals(APP));
        try (SaveStore.Lock lock = SaveStore.tryLock(copy)) {
            assert UpdateBackup.inUse(all);
            checkRestore(c, card, false);
        }
        checkRestore(c, card, true);
        List<UpdateBackup.Result> results = UpdateBackup.run(all, root, "update", null, null);
        assert results.size() == 3 && results.stream().allMatch(r -> r.outcome == UpdateBackup.Outcome.BACKED_UP);
        assert backups(c, card).size() == 5 && backups(c, base).size() == 3;
        assert slot(new File(results.get(0).detail, "device")).equals("shared");
        for (UpdateBackup.Result r : results) {
            assert slot(new File(r.detail, "main")).equals(slot(r.item.save));
            String uid = r.item.user.isEmpty() ? Users.FIRST : r.item.user.equals("22222222") ? OTHER : REMOVED;
            prefs.edit().putString("users", uid + "\tSelected\n").apply();
            Users.setDefault(c, uid);
            SaveStore.Target target = Folders.userSave(c, card);
            assert target.base.equals(copy) && target.main.equals(r.item.save);
            SaveStore.Backup b = SaveStore.backup(target, r.item.backups, "manual");
            assert slot(new File(b.dir, "device")).equals("shared");
            write(new File(target.main, "slot"), "changed");
            write(new File(SaveStore.device(copy), "slot"), "changed");
            SaveStore.restore(b.dir, target, r.item.backups, "undo");
            assert slot(target.main).equals(slot(Users.saveDir(save, uid))) && slot(SaveStore.device(copy)).equals("shared");
        }
        prefs.edit().putString("users", OTHER + "\tOther\n").apply();
        Users.setDefault(c, Users.FIRST);
        File manifest = new File(packDir, "pack.tsv");
        String rows = Files.readString(manifest.toPath());
        Files.move(manifest.toPath(), new File(packDir, "backup.tsv").toPath());
        assert Folders.save(c, card(EDITION, packDir)).equals(copy) : "missing pack";
        for (String bad : List.of(rows.replace(EDITION, "040015100B514002"), rows.replace(APP, "010015100B515000"),
                rows.replace("program\t1", "program\t2"))) {
            write(manifest, bad);
            try { Pack.read(packDir).saveId(EDITION); throw new AssertionError("wrong pack accepted"); }
            catch (IOException rejected) {}
            assert Folders.save(c, card(EDITION, packDir)).equals(copy) : "replaced pack";
        }
        Game missing = new Game(EDITION, "Game", "offline", packDir.getPath());
        assert Folders.save(c, missing) == null && Folders.userSave(c, missing).main == null;
        Game.save(c, List.of(missing, base));
        List<UpdateBackup.Item> mixed = items(c);
        assert !UpdateBackup.inUse(mixed) && UpdateBackup.blocked(mixed, root).isEmpty();
        List<UpdateBackup.Result> attempted = UpdateBackup.run(mixed, root, "mixed", null, null);
        assert attempted.size() == 4 && UpdateBackup.with(attempted, UpdateBackup.Outcome.FAILED).size() == 1;
        assert UpdateBackup.with(attempted, UpdateBackup.Outcome.FAILED).get(0).item.titleId.equals(EDITION);
        write(manifest, rows);
        assert Folders.save(c, missing).equals(copy) : "pack back";
        Pack single = pack(packDir, EDITION, "65536", "main=" + id(17));
        assert single.saveId(EDITION).equals(EDITION);
        assert Folders.save(c, card) == null : "pack changed while dialog open";
        checkRestore(c, card, false);
        Game standalone = new Game(EDITION, "Game", "standalone", packDir.getPath());
        version(new File(standalone.gameDir, "base"), EDITION, 17, true);
        assert Folders.save(c, standalone).equals(stale);
        Files.delete(manifest.toPath());
        assert Folders.save(c, standalone).equals(stale) : "standalone without pack";
        assert Folders.save(c, card).equals(copy) : "program card without pack";
        assert slot(stale).equals("unrelated") && slot(save).equals("first");
    }
}
