package dev.nxnative.android.library;

import java.io.*;
import java.nio.file.Files;
import java.util.*;
import android.app.AlertDialog;
import dev.nxnative.android.settings.Prefs;

public class SaveFolderTest {
    static File old, picked;
    static boolean asked;
    static final Game current = new Game("040074A01BF12000", "Game", "game", "pack");

    public static void copy(Screen a, Game card, File to) throws Exception {
        SaveFolder.pick(a, card, Folders.save(a, card), to, () -> {});
        AlertDialog.last.accept();
        a.complete();
        assert a.error == null : a.error;
    }

    static void savePicked(Screen a, File to) throws Exception {
        AlertDialog.last = null;
        String key = "save_" + current.titleId;
        Prefs.folder(a, key, null);
        SaveFolder.pick(a, current, old, to, () -> picked = new File(Prefs.folder(a, key)));
        asked = AlertDialog.last != null;
        if (asked) {
            AlertDialog.last.accept();
            if (a.error == null) {
                assert SaveWork.busy(current.saveId());
                a.complete();
            }
        }
        assert picked != null || Prefs.folder(a, key) == null;
    }

    static File shut(File f) { return new File(f.getPath()) {
        public String[] list() { return null; }
        public File[] listFiles() { return null; }
    }; }
    static void put(File f, String value) throws IOException {
        f.getParentFile().mkdirs();
        Files.writeString(f.toPath(), value);
    }
    static List<String> failed = new ArrayList<>();
    static void check(boolean ok, String what) { if (!ok) failed.add(what); }
    public static void main(String[] args) throws Exception {
        String user = "_user_" + "0".repeat(31) + "2", other = "_user_" + "a".repeat(32);
        for (String mode : List.of("all", "user", "device", "unlisted", "unreadable", "locked", "journal", "conflict", "existing",
                "staging", "neighbor", "emptyDevice", "emptyUser", "link", "inside", "dangling", "changed", "record")) {
            File root = new File(new File(".").getAbsoluteFile(), mode), from = new File(root, "old"), to = new File(root, "picked");
            to.mkdirs(); old = from; picked = null;
            if (!mode.equals("user") && !mode.equals("device")) put(new File(from, "sub/slot"), "old");
            if (!mode.equals("user")) put(new File(from + "_device", "slot"), "device");
            if (!mode.equals("device")) put(new File(from + user, "slot"), "user");
            if (mode.equals("all")) {
                put(new File(from + other, "third/slot"), "other");
                put(new File(from + user + "bad", "slot"), "unrelated");
            }
            if (mode.equals("unlisted")) to = shut(to);
            if (mode.equals("unreadable")) old = shut(old);
            if (mode.equals("journal")) put(new File(from + user + ".pend1"), "unfinished");
            if (mode.equals("conflict")) put(new File(to + "_device", "slot"), "mine");
            if (mode.equals("neighbor")) new File(to + "_device", "mine").mkdirs();
            if (mode.equals("emptyDevice")) new File(to + "_device").mkdir();
            if (mode.equals("emptyUser")) new File(to + user).mkdir();
            if (mode.equals("link")) Files.createSymbolicLink(new File(to + user).toPath(), Files.createDirectory(new File(root, "mine").toPath()));
            if (mode.equals("dangling")) Files.createSymbolicLink(new File(to + "_device").toPath(), new File(root, "missing").toPath());
            if (mode.equals("inside")) { to = new File(from + user, "picked"); to.mkdir(); }
            if (mode.equals("existing")) put(new File(to, "my-slot"), "mine");
            File foreign = new File(SaveMigrate.staging(to), "mine");
            if (mode.equals("changed")) old = new File(from.getPath()) {
                @Override public String[] list() {
                    if (foreign.getParentFile().isDirectory()) try { put(new File(from, "sub/slot"), "new"); }
                    catch (IOException e) { throw new AssertionError(e); }
                    return super.list();
                }
            };
            if (mode.equals("staging")) put(foreign, "mine");
            File record = new File(SaveMigrate.staging(to) + SaveStore.MANIFEST);
            if (mode.equals("record")) put(record, "mine");
            if (mode.equals("all")) {
                Screen busy = new Screen();
                check(SaveWork.take(current.saveId()), "start another save operation");
                savePicked(busy, to);
                check(asked && busy.error != null && picked == null && SaveWork.busy(current.saveId()), "busy copy button gave no answer or changed the save");
                SaveWork.give(current.saveId());
            }
            Screen a = new Screen();
            try (SaveStore.Lock lock = mode.equals("locked") ? SaveStore.lock(from) : null) {
                savePicked(a, to);
                check(a.error != null || picked != null, mode + " did not finish");
                check(!SaveWork.busy(), mode + " held the save after the copy");
            }
            if (List.of("all", "user", "device").contains(mode)) {
                check(asked && to.equals(picked), mode + " copy question and selection");
                check(!record.exists() && !foreign.getParentFile().exists(), "finished copy retired its record");
                for (String tail : List.of("", "_device", user, other)) {
                    File src = new File(from + tail), dst = new File(to + tail);
                    if (src.isDirectory()) check(dst.isDirectory() && SaveStore.scan(src).diff(SaveStore.scan(dst)) == null, mode + " lost " + tail);
                }
                check(!new File(to + user + "bad").exists(), "foreign account copied");
            } else if (mode.equals("existing")) {
                check(!asked && to.equals(picked) && new File(to, "my-slot").isFile() && !new File(to, "sub").exists(), "use a populated folder as it is");
            } else {
                check(picked == null && !new File(to, "sub").exists(), mode + " changed the save or preference");
                if (mode.equals("unlisted")) check(!asked, "offered a copy into a folder it could not list");
                if (mode.equals("conflict")) check(Files.readString(new File(to + "_device", "slot").toPath()).equals("mine"), "device overwritten");
                if (mode.equals("staging")) check(foreign.isFile() && Files.readString(foreign.toPath()).equals("mine"), "foreign staging");
                if (mode.equals("record")) check(record.isFile() && Files.readString(record.toPath()).equals("mine"), "foreign record");
                if (mode.equals("neighbor")) check(new File(to + "_device", "mine").isDirectory(), "deleted a neighboring folder");
                if (mode.equals("emptyDevice")) check(new File(to + "_device").list().length == 0, "took an empty neighboring device folder");
                if (mode.equals("emptyUser")) check(new File(to + user).list().length == 0, "took an empty neighboring user folder");
                if (mode.equals("link")) check(Files.isSymbolicLink(new File(to + user).toPath()), "replaced a neighboring link");
                if (mode.equals("dangling")) check(Files.isSymbolicLink(new File(to + "_device").toPath()), "replaced a dangling device link");
                if (mode.equals("changed")) {
                    check(Files.readString(new File(from, "sub/slot").toPath()).equals("new"), "source changed during copy");
                    old = from;
                    Screen retry = new Screen();
                    savePicked(retry, to);
                    check(to.equals(picked) && SaveStore.scan(from).diff(SaveStore.scan(to)) == null, "retry after a failed check");
                }
            }
        }
        if (!failed.isEmpty()) throw new AssertionError(failed);
    }
}
