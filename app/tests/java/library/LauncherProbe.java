package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.formats.*;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;
import java.util.Map;

/**
 * The launcher's pure-Java helpers on the JVM (no Android): SaveStore (save backup, restore, the roll-forward journal, the lock), SaveMigrate (the one-time copy of
 * the old default save into app storage).
 * Run by app/tests/test_android_saves.py, which compiles the launcher with the Android SDK.
 * <ul>
 * <li>{@code <scratch folder>}: every case; prints "ok <n>" and exits 0, or the first failure and exits 1</li>
 * <li>{@code recover <save>}: SaveStore.recover on that save, printing "recovered", "nothing" or "refused: …" (the journal cross-check against plat_swap_recover)</li>
 * <li>{@code hold <save>}: takes the save's lock, prints "held" and keeps it until stdin closes (another process holding it); {@code holdtwice <save>} asks for it
 *     again and checks inUse while holding it first (the one-channel rule: neither may drop the lock)</li>
 * <li>{@code locked <save>}: expects backup, restore and recover of that save to be refused while another process holds its lock; prints "refused 3"</li>
 * </ul>
 */
public final class LauncherProbe {
    private static int n;

    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
        n++;
    }

    static void write(File f, String s) throws IOException {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), s.getBytes(StandardCharsets.UTF_8));
    }

    /** A save like the host's: the files the game writes, in DM_SAVE */
    static File save(File root, String tag) throws IOException {
        File s = new File(root, "saves/040074A01BF12000");
        write(new File(s, "slot0.bin"), "slot0 " + tag);
        write(new File(s, "common/common.bin"), "common " + tag);
        new File(s, "empty").mkdirs();
        return s;
    }

    public static void main(String[] args) throws Exception {
        BuildConfig.NX_PROFILES = "040074A01BF12000\tDonkey Kong Bananza\t22852\tabcdef012345\t458752 main=aa";
        if (args[0].equals("sync")) { refused(() -> SaveStore.dirSync(new File(args[1])), "cannot sync a missing folder"); return; }
        if (args[0].equals("recover")) {
            try { System.out.println(SaveStore.recover(new File(args[1])) ? "recovered" : "nothing"); } catch (IOException e) { System.out.println("refused: " + e.getMessage()); }
            return;
        }
        if (args[0].equals("hold") || args[0].equals("holdtwice")) {
            try (SaveStore.Lock l = SaveStore.lock(new File(args[1]))) {
                if (args[0].equals("holdtwice") && (SaveStore.tryLock(new File(args[1])) != null || !SaveStore.inUse(new File(args[1])))) throw new AssertionError("held twice");
                System.out.println("held");
                System.out.flush();
                while (System.in.read() >= 0) { /* until stdin closes */ }
            }
            return;
        }
        if (args[0].equals("locked")) { locked(new File(args[1])); return; }
        File t = new File(args[0]);
        backup(new File(t, "backup"));
        restore(new File(t, "restore"));
        device(new File(t, "device"));
        userDevice(new File(t, "user-device"));
        ownBackup(new File(t, "own-backup"));
        undoParts(new File(t, "undo"));
        refused(() -> SaveStore.dirSync(new File(t, "missing/file")), "cannot sync a missing folder");
        damaged(new File(t, "damaged"));
        crash(new File(t, "crash"));
        markers(new File(t, "markers"));
        lockSameProcess(new File(t, "lock"));
        edges(new File(t, "edges"));
        review3(new File(t, "review3"));
        unreadable(new File(t, "unreadable"));
        migrate(new File(t, "migrate"));
        migrateUsers(new File(t, "migrate-users"));
        System.out.println("ok " + n);
    }

    static void backup(File t) throws Exception {
        File s = save(t, "v1"), bk = new File(t, "save-backups/040074A01BF12000");
        SaveStore.Manifest before = SaveStore.scan(s);
        SaveStore.Backup b = SaveStore.backup(s, bk, "20261103-140000");
        check(b.dir.equals(new File(bk, "20261103-140000")) && b.files == 2 && !b.device, "the backup's folder and file count, no device save");
        check(SaveStore.scan(new File(b.dir, "main")).diff(before) == null, "the backup holds the save in main/");
        check(SaveStore.scan(s).diff(before) == null, "the save is untouched");
        check(new File(bk, "20261103-140000" + SaveStore.MANIFEST).isFile() && new File(b.dir, "main/empty").isDirectory(), "the manifest beside it; empty folders kept");
        SaveStore.Backup b2 = SaveStore.backup(s, bk, "20261103-140000");
        check(b2.name.equals("20261103-140000-2"), "a second backup in the same second gets -2");
        new File(bk, SaveStore.PARTIAL + "20261103-150000").mkdirs();   // a backup stopped while it copied (fresh: kept)
        new File(bk, "loose").mkdirs();                                 // a folder without a manifest
        List<SaveStore.Backup> l = SaveStore.list(bk);
        check(l.size() == 2 && l.get(0).name.equals("20261103-140000-2"), "list: the two backups, newest first, nothing else");
        check(l.get(0).source.equals(s.getAbsolutePath()) && l.get(0).bytes == before.bytes, "list: source and size from the manifest");
        try { SaveStore.backup(s, new File(s, "inside"), "x"); check(false, "a backups folder inside the save is refused"); } catch (IOException e) { n++; }
        try { SaveStore.backup(new File(t, "nothing"), bk, "x"); check(false, "no save folder is refused"); } catch (IOException e) { n++; }
    }

    static void restore(File t) throws Exception {
        File s = save(t, "old"), bk = new File(t, "save-backups/040074A01BF12000");
        write(new File(s, "extra.bin"), "only in the old save");
        SaveStore.Manifest old = SaveStore.scan(s);
        File other = save(new File(t, "other"), "new");
        new File(other, "empty").delete();
        write(new File(other, "device-ish/settings.bin"), "settings");
        SaveStore.Backup b = SaveStore.backup(other, bk, "20261101-090000");
        SaveStore.Manifest want = SaveStore.scan(other);
        SaveStore.Restored r = SaveStore.restore(b.dir, s, bk, "20261103-160000");
        check(SaveStore.scan(s).diff(want) == null, "the save is the backup's");
        check(!new File(s, "extra.bin").exists() && !new File(s, "empty").exists(), "what the backup lacks is gone");
        check(r.before != null && r.before.name.equals("20261103-160000" + SaveStore.BEFORE_RESTORE), "the automatic backup first");
        check(SaveStore.scan(new File(r.before.dir, "main")).diff(old) == null, "the automatic backup holds the old save");
        check(!SaveStore.pending(s) && !new File(s.getPath() + SaveStore.RESTORE_SUFFIX).exists(), "no marker, set file or copy left");
        // import from a folder without a manifest, into a save folder that does not exist yet: no automatic backup (nothing to keep)
        File fresh = new File(t, "saves/0400C3F00006E000");
        SaveStore.Restored r2 = SaveStore.restore(other, fresh, new File(t, "save-backups/0400C3F00006E000"), "20261103-170000");
        check(r2.before == null && SaveStore.scan(fresh).diff(SaveStore.scan(other)) == null, "import into a new save folder");
        try { SaveStore.restore(new File(s, "common"), s, bk, "x"); check(false, "a source inside the save is refused"); } catch (IOException e) { n++; }
    }

    /** A game with a device save (<DM_SAVE>_device, hle_fs.c): one backup holds both, a restore swaps both */
    static void device(File t) throws Exception {
        File s = save(t, "a"), d = SaveStore.device(s), bk = new File(t, "save-backups/040074A01BF12000");
        write(new File(d, "island.dat"), "device a");
        SaveStore.Backup b = SaveStore.backup(s, bk, "20261103-100000");
        check(b.device && new File(b.dir, "device/island.dat").isFile() && new File(b.dir, "main/slot0.bin").isFile(), "the backup holds main/ and device/");
        SaveStore.Manifest wantMain = SaveStore.scan(s), wantDev = SaveStore.scan(d);
        write(new File(s, "slot0.bin"), "slot0 b");
        write(new File(d, "island.dat"), "device b");
        write(new File(d, "new.dat"), "only in b");
        SaveStore.Restored r = SaveStore.restore(b.dir, s, bk, "20261103-110000");
        check(r.parts.contains(SaveStore.DEVICE) && SaveStore.scan(s).diff(wantMain) == null && SaveStore.scan(d).diff(wantDev) == null, "both parts restored");
        check(r.before.device && new File(r.before.dir, "device/new.dat").isFile(), "the automatic backup holds the device save too");
        check(!new File(d.getPath() + SaveStore.RESTORE_SUFFIX).exists() && !SaveStore.pending(s), "nothing left beside the device save");
        // stopped after the set file, before the device part got its marker: recover gives it one and finishes both
        write(new File(s, "slot0.bin"), "slot0 c");
        write(new File(d, "island.dat"), "device c");
        File am = new File(s.getPath() + SaveStore.RESTORE_SUFFIX), ad = new File(d.getPath() + SaveStore.RESTORE_SUFFIX);
        SaveStore.copyTree(new File(b.dir, "main"), am);
        SaveStore.copyTree(new File(b.dir, "device"), ad);
        write(SaveStore.setFile(s), s.getAbsolutePath() + "\t" + am.getAbsolutePath() + "\n" + d.getAbsolutePath() + "\t" + ad.getAbsolutePath() + "\n");
        write(SaveStore.marker(s, 1), am.getAbsolutePath());
        check(SaveStore.recover(s), "recover finds the set file");
        check(SaveStore.scan(s).diff(wantMain) == null && SaveStore.scan(d).diff(wantDev) == null && !SaveStore.pending(s) && !am.exists() && !ad.exists(), "both parts finished");
        // a set file naming another folder is refused
        write(SaveStore.setFile(s), new File(t, "elsewhere").getAbsolutePath() + "\t" + am.getAbsolutePath() + "\n");
        try { SaveStore.recover(s); check(false, "a set file naming another folder is refused"); } catch (IOException e) { n++; }
        SaveStore.setFile(s).delete();
    }

    /** &lt;folder&gt;.old beside a save folder that is there can be the player's own backup: no start, backup or restore deletes it, and it is no unfinished restore */
    static void ownBackup(File t) throws Exception {
        File s = save(t, "MySave"), own = new File(s + ".old");
        write(new File(own, "slot"), "my backup");
        check(!SaveStore.pending(s) && !SaveStore.recover(s) && text(new File(own, "slot")).equals("my backup"), "the player's own backup stays");
    }

    static void undoParts(File t) throws Exception {
        File bk = new File(t, "backups"), pair = new File(t, "pair");
        write(new File(pair, "a"), "new");
        write(new File(SaveStore.device(pair), "b"), "new");
        List<String> failures = new java.util.ArrayList<>();
        for (boolean user : new boolean[] {false, true}) for (boolean device : new boolean[] {false, true}) {
            File base = new File(t, "save-" + user + device), dev = SaveStore.device(base);
            File main = user ? new File(base + "_user_00000000000000000000000000000002") : base;
            SaveStore.Target save = new SaveStore.Target(base, main);
            File old = new File(device ? dev : main, "old"), added = device ? main : dev, own = new File(added + ".old/keep");
            write(old, "progress");
            SaveStore.Restored installed = SaveStore.restore(pair, save, bk, "new");
            check(text(new File(main, "a")).equals("new") && text(new File(dev, "b")).equals("new"), "installed both");
            write(own, "mine");
            SaveStore.Restored undo;
            try { undo = SaveStore.restore(installed.before.dir, save, bk, "undo"); }
            catch (IOException e) { failures.add("undo refused for " + base + ": " + e); continue; }
            if (!text(old).equals("progress") || SaveStore.hasFiles(added) || !text(own).equals("mine")) failures.add("mixed undo for " + base);
            SaveStore.restore(undo.before.dir, save, bk, "redo");
            check(text(new File(main, "a")).equals("new") && text(new File(dev, "b")).equals("new"), "redo installed both");
        }
        File s = new File(t, "verify") {
            @Override public String[] list() {
                return !SaveStore.pending(this) && new File(this, "a").isFile() ? null : super.list();
            }
        };
        write(new File(s, "old"), "progress");
        try { SaveStore.restore(pair, s, bk, "verify"); check(false, "final listing failed"); }
        catch (IOException e) {
            check(!SaveStore.pending(s) && text(new File(s, "a")).equals("new"), "final read failed after install");
            if (!e.getMessage().startsWith(SaveStore.UNVERIFIED) || !e.getMessage().contains("verify-before-restore"))
                failures.add("missing undo path after failed verification");
        }
        check(failures.isEmpty(), failures.toString());
    }

    static void userDevice(File t) throws Exception {
        // A picked folder may itself look like a user's. Only the launcher knows the game's base.
        String suffix = "_user_00000000000000000000000000000002";
        File base = new File(t, "picked" + suffix), user = new File(base + suffix), dev = SaveStore.device(base), bk = new File(t, "bk");
        SaveStore.Target selected = new SaveStore.Target(base, user);
        write(new File(base, "first"), "keep");
        write(new File(user, "account"), "old");
        write(new File(dev, "shared"), "old device");
        File src = new File(t, "from");
        write(new File(src, "account"), "new");
        write(new File(SaveStore.device(src), "shared"), "new device");
        try (SaveStore.Lock l = SaveStore.lock(base)) {
            refused(() -> SaveStore.restore(src, selected, bk, "restore"), "the game lock also protects a second user's restore");
            refused(() -> SaveStore.backup(selected, bk, "backup"), "and the second user's backup");
        }
        SaveStore.Restored r = SaveStore.restore(src, selected, bk, "restore");
        check(text(new File(r.before.dir, "main/account")).equals("old") && text(new File(r.before.dir, "device/shared")).equals("old device"), "undo holds the account and shared device");
        SaveStore.Backup now = SaveStore.backup(selected, bk, "backup");
        check(text(new File(now.dir, "main/account")).equals("new") && text(new File(now.dir, "device/shared")).equals("new device"), "both in the manual backup");
        SaveStore.restore(r.before.dir, selected, bk, "undo");
        check(text(new File(user, "account")).equals("old") && text(new File(dev, "shared")).equals("old device"), "both restored together");
        check(text(new File(base, "first")).equals("keep") && !SaveStore.device(user).exists(), "the first user stays and there is no per-user device folder");
        // An older restore named a device folder under the user's name. Finish it there, without overwriting the game's shared device.
        File legacy = SaveStore.device(user);
        write(new File(user + ".restore", "account"), "earlier");
        write(new File(legacy + ".restore", "shared"), "earlier device");
        write(SaveStore.setFile(user), row(user) + row(legacy));
        check(SaveStore.recover(base) && text(new File(user, "account")).equals("earlier") && text(new File(legacy, "shared")).equals("earlier device")
                && text(new File(dev, "shared")).equals("old device"), "an older user's journal finishes at its original paths");
        // Check every target before starting stage 1, including the parent and the full Uid.
        write(new File(dev + ".restore", "replacement"), "next");
        for (File bad : new File[] {new File(t, "outside/" + user.getName()), new File(user + "a"), new File(base + "_user_short")}) {
            write(new File(bad + ".restore", "other"), "unrelated");
            write(SaveStore.setFile(base), "2\n" + row(dev) + row(bad));
            refused(() -> SaveStore.recover(base), "a set cannot name " + bad);
            check(text(new File(dev, "shared")).equals("old device") && !bad.exists(), "both targets left as they were");
        }
    }

    static String row(File part) { return part.getAbsolutePath() + "\t" + part.getAbsolutePath() + SaveStore.RESTORE_SUFFIX + "\n"; }

    static void damaged(File t) throws Exception {
        File s = save(t, "cur"), bk = new File(t, "save-backups/040074A01BF12000");
        SaveStore.Backup b = SaveStore.backup(s, bk, "20261101-000000");
        write(new File(b.dir, "main/slot0.bin"), "bit rot");
        write(new File(s, "slot0.bin"), "progress since");
        SaveStore.Manifest cur = SaveStore.scan(s);
        try { SaveStore.restore(b.dir, s, bk, "20261103-180000"); check(false, "a damaged backup is refused"); } catch (IOException e) { check(e.getMessage().contains("damaged"), "says damaged"); check(!e.getMessage().startsWith(SaveStore.UNVERIFIED), "the save is as it was"); }
        check(SaveStore.scan(s).diff(cur) == null, "the save is untouched");
        check(SaveStore.list(bk).size() == 1, "no automatic backup was made for a refused restore");
    }

    static void crash(File t) throws Exception {
        // stopped after the marker, before stage 1: recover finishes it
        File s = save(t, "old");
        write(new File(s, "stale.bin"), "stale");
        File a = new File(s.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(a, "slot0.bin"), "slot0 new");
        write(new File(a, "x/x.bin"), "x");
        SaveStore.Manifest want = SaveStore.scan(a);
        write(SaveStore.marker(s, 1), a.getAbsolutePath());
        check(SaveStore.recover(s), "recover finds the marker");
        check(SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s) && !a.exists(), "the swap was finished");
        check(!SaveStore.recover(s), "nothing left to recover");
        // stopped in stage 2 of a host commit (b.new): pend2 there, some files moved already
        File nw = new File(s.getPath() + ".new");
        write(new File(nw, "slot0.bin"), "slot0 newer");
        write(new File(nw, "common.bin"), "common newer");
        want = SaveStore.scan(nw);
        SaveStore.deleteTree(new File(s, "x"));
        write(SaveStore.marker(s, 2), nw.getAbsolutePath());
        check(new File(nw, "common.bin").renameTo(new File(s, "common.bin")), "a file moved before the stop");
        SaveStore.recover(s);
        check(SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s), "stage 2 finished");
    }

    /** The journal's rules (the same as plat_swap_recover's): which markers run, which are refused */
    static void markers(File t) throws Exception {
        File s = save(t, "cur"), foreign = new File(t, "foreign");
        write(new File(foreign, "keep.bin"), "not a save");
        SaveStore.Manifest cur = SaveStore.scan(s), fk = SaveStore.scan(foreign);
        // a marker naming anything but <save>.new / .re / .restore
        write(SaveStore.marker(s, 1), foreign.getAbsolutePath());
        try { SaveStore.recover(s); check(false, "a marker naming a foreign folder is refused"); } catch (IOException e) { n++; }
        check(SaveStore.scan(s).diff(cur) == null && SaveStore.scan(foreign).diff(fk) == null, "the save and the foreign folder are untouched");
        write(SaveStore.marker(s, 1), new File(foreign, s.getName() + ".new").getAbsolutePath());   // the right name in another folder
        try { SaveStore.recover(s); check(false, "a sibling's name in another folder is refused"); } catch (IOException e) { n++; }
        // .pend1 whose folder is gone
        write(SaveStore.marker(s, 1), new File(s.getPath() + ".new").getAbsolutePath());
        try { SaveStore.recover(s); check(false, ".pend1 with its folder gone is refused"); } catch (IOException e) { n++; }
        check(SaveStore.scan(s).diff(cur) == null, "and the save is untouched");
        try { SaveStore.backup(s, new File(t, "bk"), "x"); check(false, "no backup while the journal cannot be finished"); } catch (IOException e) { n++; }
        // an empty .pend2 is dropped and .pend1 is still looked at
        File a = new File(s.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(a, "only.bin"), "only");
        SaveStore.Manifest want = SaveStore.scan(a);
        write(SaveStore.marker(s, 1), a.getAbsolutePath());
        write(SaveStore.marker(s, 2), "");
        check(SaveStore.recover(s) && SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s), "empty .pend2 dropped, .pend1 finished");
        // .pend2 with its folder gone: stage 2 has nothing left to move, the markers go
        write(SaveStore.marker(s, 2), a.getAbsolutePath());
        check(SaveStore.recover(s) && !SaveStore.pending(s) && SaveStore.scan(s).diff(want) == null, ".pend2 with its folder gone is finished");
        // a legacy <save>.old with no save: it comes back (the host's rule), and then backs up like any save
        File s2 = new File(t, "saves2/0100000000010000"), old = new File(s2.getPath() + ".old");
        write(new File(old, "slot.bin"), "legacy");
        SaveStore.Backup b = SaveStore.backup(s2, new File(t, "bk2"), "20261103-120000");
        check(new File(s2, "slot.bin").isFile() && !old.exists() && new File(b.dir, "main/slot.bin").isFile(), "<save>.old with no save came back and was backed up");
        write(new File(old, "slot.bin"), "own copy");
        SaveStore.recover(s2);
        check(text(new File(old, "slot.bin")).equals("own copy") && SaveStore.sha256(new File(s2, "slot.bin")).equals(SaveStore.sha256(new File(b.dir, "main/slot.bin"))), "<save>.old beside a save stays");
        String user = "_user_00000000000000000000000000000002";
        File account = new File(s2 + user), dev = SaveStore.device(s2);
        write(new File(account, "a"), "old"); write(new File(dev, "d"), "old");
        write(new File(account + ".new/a"), "user"); write(new File(dev + ".new/d"), "device");
        write(new File(s2 + ".commit-set"), "commit\t2\n_device\n" + user + "\n");
        check(SaveStore.pending(s2) && SaveStore.recover(s2) && !SaveStore.pending(s2), "a list without the first account finishes at the game's next start");
        check(text(new File(account, "a")).equals("user") && text(new File(dev, "d")).equals("device"), "both listed saves were committed");
        check(text(new File(old, "slot.bin")).equals("own copy") && SaveStore.sha256(new File(s2, "slot.bin")).equals(SaveStore.sha256(new File(b.dir, "main/slot.bin"))),
                "recovery changes neither the unlisted account nor its owner's .old");
    }

    /** Within one process the lock is taken once */
    static void lockSameProcess(File t) throws Exception {
        File s = save(t, "x");
        try (SaveStore.Lock l = SaveStore.lock(s)) {
            check(SaveStore.inUse(s), "inUse while held");
            try { SaveStore.backup(s, new File(t, "bk"), "x"); check(false, "a backup while the lock is held is refused"); } catch (IOException e) { check(e.getMessage().contains("in use"), "says in use"); }
        }
        check(!SaveStore.inUse(s), "free after close");
        SaveStore.backup(s, new File(t, "bk"), "20261103-130000");
        n++;
    }

    /** Another process holds the lock (app/tests/test_android_saves.py runs "hold" first) */
    static void locked(File s) throws Exception {
        int k = 0;
        try { SaveStore.backup(s, new File(s.getParentFile(), "bk-locked"), "x"); } catch (IOException e) { if (e.getMessage().contains("in use")) k++; }
        try { SaveStore.restore(new File(s.getParentFile(), "src"), s, new File(s.getParentFile(), "bk-locked"), "x"); } catch (IOException e) { if (e.getMessage().contains("in use")) k++; }
        try { SaveStore.recover(s); } catch (IOException e) { if (e.getMessage().contains("in use")) k++; }
        System.out.println("refused " + k + (SaveStore.inUse(s) ? " inUse" : ""));
    }

    /** The re-review's cases: the crash between .pend2 and .pend1's delete, the set phase's empty marker, a restore that would mix device saves, a .partial finished */
    static void review3(File t) throws Exception {
        // both markers (a stop after .pend2 was written, before .pend1 went): .pend1 goes first, then stage 2
        File s = save(t, "old"), a = new File(s.getPath() + ".new");
        write(new File(a, "slot0.bin"), "new");
        SaveStore.Manifest want = SaveStore.scan(a);
        SaveStore.deleteTree(new File(s, "common"));
        SaveStore.deleteTree(new File(s, "empty"));   // stage 1 had run: what a lacks is gone
        write(SaveStore.marker(s, 1), a.getAbsolutePath());
        write(SaveStore.marker(s, 2), a.getAbsolutePath());
        check(SaveStore.recover(s) && SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s) && !a.exists(), "both markers: finished from .pend2");
        // the state an older recovery left by stopping after its stage 2 and before deleting .pend1: .pend1 naming an a of empty folders. Stage 1 would empty the save
        write(new File(s, "more.bin"), "more");
        want = SaveStore.scan(s);
        new File(a, "x/y").mkdirs();
        write(SaveStore.marker(s, 1), a.getAbsolutePath());
        check(SaveStore.recover(s) && SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s) && !a.exists(), ".pend1 naming an emptied copy: the save kept, the marker gone");
        File empty = new File(a, "empty");
        check(empty.mkdirs() && empty.setReadable(false), "make an unreadable empty stage");
        write(SaveStore.marker(s, 1), a.getAbsolutePath());
        try {
            if (empty.list() == null) {
                refused(() -> SaveStore.recover(s), "an unreadable stage might be the end of an older swap");
                check(SaveStore.scan(s).diff(want) == null && SaveStore.marker(s, 1).exists(), "the save and marker both stay");
            }
        } finally { empty.setReadable(true); }
        check(SaveStore.recover(s) && SaveStore.scan(s).diff(want) == null, "finish the older swap once the copy can be read");
        // the set phase: the set file there, main's .pend1 written but empty, the device part without one
        File s2 = save(new File(t, "set"), "old"), d2 = SaveStore.device(s2);
        write(new File(d2, "dev.bin"), "dev old");
        File am = new File(s2.getPath() + SaveStore.RESTORE_SUFFIX), ad = new File(d2.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(am, "slot0.bin"), "main new");
        write(new File(ad, "dev.bin"), "dev new");
        SaveStore.Manifest wm = SaveStore.scan(am), wd = SaveStore.scan(ad);
        write(SaveStore.setFile(s2), s2.getAbsolutePath() + "\t" + am.getAbsolutePath() + "\n" + d2.getAbsolutePath() + "\t" + ad.getAbsolutePath() + "\n");
        write(SaveStore.marker(s2, 1), "");
        check(SaveStore.recover(s2) && SaveStore.scan(s2).diff(wm) == null && SaveStore.scan(d2).diff(wd) == null && !SaveStore.pending(s2), "set phase with an empty .pend1: both parts restored");
        // A set still names complete copies. Check both before touching either, including an intentionally empty device part.
        write(new File(am, "other.bin"), "next");
        write(SaveStore.setFile(s2), s2 + "\t" + am + "\n" + d2 + "\t" + ad + "\n");
        write(SaveStore.marker(s2, 1), am.getAbsolutePath());
        refused(() -> SaveStore.recover(s2), "a missing copy stops the whole restore");
        check(SaveStore.scan(s2).diff(wm) == null && SaveStore.scan(d2).diff(wd) == null && SaveStore.setFile(s2).exists(), "neither part touched, set kept");
        check(ad.mkdir() && SaveStore.recover(s2) && !SaveStore.hasFiles(d2) && text(new File(s2, "other.bin")).equals("next"), "an empty copy in an older set clears the old device save");
        // the same, its set file cut off in the middle (1.3.4 wrote it in place): nothing had been changed yet, so nothing is, not one part without the other
        File s4 = save(new File(t, "cut"), "old"), d4 = SaveStore.device(s4), am4 = new File(s4.getPath() + SaveStore.RESTORE_SUFFIX), ad4 = new File(d4.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(d4, "dev.bin"), "dev old"); write(new File(am4, "slot0.bin"), "main new"); write(new File(ad4, "dev.bin"), "dev new");
        SaveStore.Manifest before = SaveStore.scanParts(SaveStore.parts(s4)), dn = SaveStore.scan(ad4);
        String list = s4.getAbsolutePath() + "\t" + am4.getAbsolutePath() + "\n" + d4.getAbsolutePath() + "\t" + ad4.getAbsolutePath() + "\n";
        for (int cut = 0; cut < list.length(); cut++) {
            write(SaveStore.setFile(s4), list.substring(0, cut));
            SaveStore.recover(s4);
            check(SaveStore.scanParts(SaveStore.parts(s4)).diff(before) == null && !SaveStore.pending(s4), "a set file cut off at " + cut + " restores no half of a save");
        }
        write(SaveStore.setFile(s4), list);
        check(SaveStore.recover(s4) && SaveStore.scan(d4).diff(dn) == null && new String(Files.readAllBytes(new File(s4, "slot0.bin").toPath()), StandardCharsets.UTF_8).equals("main new"), "the whole one restores both");
        File s7 = save(new File(t, "single"), "old"), a7 = new File(s7.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(a7, "slot0.bin"), "main new"); write(SaveStore.setFile(s7), s7.getAbsolutePath() + "\t" + a7.getAbsolutePath() + "\n");
        SaveStore.Manifest one = SaveStore.scan(a7);
        check(SaveStore.recover(s7) && SaveStore.scan(s7).diff(one) == null, "a save without a device save is restored from its one line");
        // another user's stopped restore is finished before the game starts, not over what that user plays afterwards
        File s5 = save(new File(t, "users"), "first"), u5 = new File(s5.getPath() + "_user_00000000000000000000000000000002"), a5 = new File(u5.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(u5, "slot0.bin"), "older"); write(new File(a5, "slot0.bin"), "restored");
        SaveStore.Manifest first = SaveStore.scan(s5), wu = SaveStore.scan(a5);
        write(SaveStore.setFile(u5), u5.getAbsolutePath() + "\t" + a5.getAbsolutePath() + "\n");
        check(SaveStore.recoverAll(s5) && SaveStore.scan(u5).diff(wu) == null && SaveStore.scan(s5).diff(first) == null, "the second user's restore is finished at the game's start");
        write(new File(u5, "slot0.bin"), "played on");
        check(!SaveStore.recover(u5) && new String(Files.readAllBytes(new File(u5, "slot0.bin").toPath()), StandardCharsets.UTF_8).equals("played on"), "and never again");
        // a copy into an empty save is there whole or not at all
        File s6 = new File(t, "whole/save"), link = new File(t, "whole/from/z");
        write(new File(t, "whole/from/a.bin"), "a"); s6.mkdirs(); Files.createSymbolicLink(link.toPath(), s6.toPath());
        try { SaveStore.copyWhole(new File(t, "whole/from"), s6); check(false, "a copy that fails says so"); } catch (IOException e) { check(s6.list().length == 0, "nothing half in the save"); }
        check(link.delete(), "link"); SaveStore.copyWhole(new File(t, "whole/from"), s6);
        check(new File(s6, "a.bin").isFile(), "the whole copy");
        // a backup without a device save into a save that has one: refused
        File s3 = save(new File(t, "mix"), "cur"), bk = new File(t, "mix/bk");
        SaveStore.Backup noDev = SaveStore.backup(s3, bk, "20261101-000000");
        write(new File(SaveStore.device(s3), "dev.bin"), "dev");
        SaveStore.Manifest cur = SaveStore.scanParts(SaveStore.parts(s3));
        try { SaveStore.restore(noDev.dir, s3, bk, "20261103-000000"); check(false, "a restore that would mix device saves is refused"); } catch (IOException e) { check(e.getMessage().contains("device save"), "says device save"); }
        check(SaveStore.scanParts(SaveStore.parts(s3)).diff(cur) == null, "and nothing changed");
        // a .partial whose manifest is beside it (stopped before the rename) gets its name; one without goes
        SaveStore.Backup b = SaveStore.backup(s3, bk, "20250101-000000");
        File partial = new File(bk, SaveStore.PARTIAL + b.name);
        check(b.dir.renameTo(partial), "made a stopped rename");
        File broken = new File(bk, SaveStore.PARTIAL + "20250102-000000");
        write(new File(broken, "main/x"), "x");
        long old = System.currentTimeMillis() - 2 * SaveStore.STALE_MS;
        partial.setLastModified(old); broken.setLastModified(old);
        SaveStore.cleanStale(bk, System.currentTimeMillis());
        check(b.dir.isDirectory() && !partial.exists() && !broken.exists() && SaveStore.list(bk).stream().anyMatch(x -> x.name.equals(b.name)), "the verified .partial finished, the other removed");
    }

    interface Io { void run() throws IOException; }

    static void refused(Io r, String what) {
        try { r.run(); } catch (IOException e) { n++; return; }
        throw new AssertionError(what);
    }

    /** A folder or file that cannot be read never passes for one that is empty or gone: refused, every file kept, and finished once it can be read again */
    static void unreadable(File t) throws Exception {
        for (int k = 1; k <= 2; k++) for (String shut : new String[] {"", "/common", null}) {   // a stopped commit; what cannot be read: the new version, a folder in it, the marker
            File s = save(new File(t, "commit" + k + (shut == null ? "marker" : shut)), "old"), a = new File(s.getPath() + ".new");
            write(new File(a, "slot0.bin"), "new");
            write(new File(a, "common/common.bin"), "new");
            SaveStore.Manifest want = SaveStore.scan(a);
            if (k == 2) SaveStore.deleteTree(new File(s, "empty"));   // stage 1 had run
            write(SaveStore.marker(s, k), a.getAbsolutePath());
            File f = shut == null ? SaveStore.marker(s, k) : new File(a.getPath() + shut);
            check(f.setReadable(false), "made unreadable");
            refused(() -> SaveStore.recover(s), "recovery from .pend" + k + " with " + f + " unreadable is refused");
            check(f.setReadable(true) && SaveStore.pending(s) && a.isDirectory(), "the marker and the new version stay");
            check(SaveStore.recover(s) && SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s) && !a.exists(), "finished once it can be read (.pend" + k + ", " + f + ")");
        }
        // a save that cannot be read: a restore is refused before anything changes, a migration does not take it for an empty one
        File s = save(new File(t, "restore"), "cur"), bk = new File(t, "restore/bk");
        SaveStore.Backup b = SaveStore.backup(s, bk, "20261101-000000");
        write(new File(s, "slot0.bin"), "newer");
        Map<String, String> before = snapshot(s);
        check(s.setReadable(false), "made unreadable");
        refused(() -> SaveStore.restore(b.dir, s, bk, "20261102-000000"), "a restore over a save that cannot be read is refused");
        check(SaveStore.hasFiles(s), "a folder that cannot be read counts as holding files");
        check(SaveMigrate.migrate(s, new File(t, "restore/app")).state == SaveMigrate.State.FAILED, "an old save that cannot be read is no missing one");
        check(s.setReadable(true) && snapshot(s).equals(before), "and nothing changed");
        // a stopped backup that cannot be read now may be a finished one: it stays, with its manifest
        File partial = new File(bk, SaveStore.PARTIAL + b.name), mf = new File(bk, b.name + SaveStore.MANIFEST), main = new File(partial, "main");
        check(b.dir.renameTo(partial), "made a stopped rename");
        long old = System.currentTimeMillis() - 2 * SaveStore.STALE_MS;
        check(partial.setLastModified(old) && mf.setLastModified(old) && main.setReadable(false), "old and unreadable");
        SaveStore.cleanStale(bk, System.currentTimeMillis());
        check(main.setReadable(true) && mf.isFile() && new File(main, "slot0.bin").isFile(), "a stopped backup that cannot be read stays");
        SaveStore.cleanStale(bk, System.currentTimeMillis());
        check(b.dir.isDirectory() && !partial.exists(), "and is finished once it can be read");
        // a marker is written whole or not at all: a full disk cannot leave half a path, which every later start would refuse
        File m = SaveStore.marker(s, 1), blocked = new File(m.getPath() + ".tmp/x");
        write(blocked, "x");   // the write itself cannot start
        refused(() -> SaveStore.writeSynced(m, "path".getBytes(StandardCharsets.UTF_8)), "a marker that cannot be written fails");
        check(!m.exists(), "and leaves no marker");
    }

    static void edges(File t) throws Exception {
        File s = save(t, "cur"), bk = new File(t, "save-backups/040074A01BF12000");
        File a = new File(s.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(a, "x.bin"), "x");
        try { SaveStore.restore(a, s, bk, "x"); check(false, "import from <save>.restore is refused"); } catch (IOException e) { n++; }
        try { SaveStore.restore(new File(s.getPath() + ".work"), s, bk, "x"); check(false, "import from <save>.work is refused"); } catch (IOException e) { n++; }
        // a path through a link to the save is the save (canonical paths)
        File link = new File(t, "link");
        Files.createSymbolicLink(link.toPath(), s.getParentFile().toPath());
        check(SaveStore.inside(new File(link, s.getName() + "/common"), s), "inside() by canonical paths");
        check(SaveStore.refuseSource(new File(link, s.getName()), s) != null, "the save through a link is refused as a source");
        // stale leftovers: old .partial-* and orphan manifests go, a finished backup (however old) and fresh leftovers stay
        SaveStore.Backup b = SaveStore.backup(s, bk, "20250101-000000");
        File partial = new File(bk, SaveStore.PARTIAL + "20250102-000000"), orphan = new File(bk, "20250103-000000" + SaveStore.MANIFEST), fresh = new File(bk, SaveStore.PARTIAL + "now");
        write(new File(partial, "main/x"), "x");
        write(orphan, "# nxnative save backup 1\n");
        fresh.mkdirs();
        long old = System.currentTimeMillis() - 2 * SaveStore.STALE_MS;
        for (File f : new File[] {partial, orphan, b.dir, new File(bk, b.name + SaveStore.MANIFEST)}) f.setLastModified(old);
        List<File> gone = SaveStore.cleanStale(bk, System.currentTimeMillis());
        check(gone.size() == 2 && !partial.exists() && !orphan.exists(), "stale .partial and orphan manifest removed");
        check(b.dir.isDirectory() && new File(bk, b.name + SaveStore.MANIFEST).isFile() && fresh.isDirectory(), "the finished backup and fresh leftovers stay");
        // the post-restore comparison ignores case (shared storage keeps a file's old case when a rename only changes it)
        SaveStore.Manifest x = new SaveStore.Manifest(), y = new SaveStore.Manifest();
        x.entries.put("Slot.bin", "f aa 1");
        y.entries.put("slot.bin", "f aa 1");
        check(x.diff(y) != null && x.diff(y, true) == null, "case-insensitive comparison");
    }

    /** Everything under a folder (path → hash, size and time, "d" for a folder), lock files left out: the old save's folder before and after */
    static Map<String, String> snapshot(File root) throws IOException {
        Map<String, String> m = new java.util.TreeMap<>();
        if (!root.exists()) return m;
        try (java.util.stream.Stream<java.nio.file.Path> w = Files.walk(root.toPath())) {
            for (java.nio.file.Path p : (Iterable<java.nio.file.Path>) w::iterator) {
                if (p.toString().endsWith(SaveStore.LOCK_SUFFIX)) continue;
                m.put(root.toPath().relativize(p).toString(), Files.isDirectory(p) ? "d" : SaveStore.sha256(p.toFile()) + " " + Files.size(p) + " " + Files.getLastModifiedTime(p));
            }
        }
        return m;
    }

    static String text(File f) throws IOException { return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8); }

    static void migrate(File t) throws Exception {
        // the old default beside the game (<Switch2>/saves/<id>, with its device save) and the app's save (Android/data/<pkg>/files/saves/<id>)
        File old = save(new File(t, "Switch2"), "old"), app = new File(t, "appdata/saves/040074A01BF12000");
        write(new File(SaveStore.device(old), "dev.bin"), "device old");
        File oldRoot = old.getParentFile();
        Map<String, String> before = snapshot(oldRoot);
        check(SaveMigrate.needed(old, app), "needed: the app save is empty, the old one has a save");
        SaveMigrate.Result r = SaveMigrate.migrate(old, app);
        check(r.state == SaveMigrate.State.COPIED, "copied: " + r);
        finishCopy(old, app);
        check(SaveStore.scanParts(SaveStore.parts(app)).diff(SaveStore.scanParts(SaveStore.parts(old))) == null, "the app save (main and device) is the old one, file by file");
        check(new File(app, "empty").isDirectory() && r.copied.files == 3, "empty folders kept; three files copied");
        check(snapshot(oldRoot).equals(before), "the old folder is untouched (files, sizes, hashes, times)");
        check(!SaveMigrate.staging(app).exists(), "no staging folder left");
        check(!SaveMigrate.needed(old, app), "not needed again");
        // never over a save: the app's own save stays as it is, however the old one changes
        write(new File(app, "slot0.bin"), "slot0 played in the app");
        write(new File(old, "slot0.bin"), "slot0 played by an older version");
        before = snapshot(oldRoot);
        Map<String, String> appBefore = snapshot(app.getParentFile());
        r = SaveMigrate.migrate(old, app);
        check(r.state == SaveMigrate.State.APP_HAS_SAVE, "a non-empty app save is never copied over: " + r);
        check(snapshot(app.getParentFile()).equals(appBefore) && snapshot(oldRoot).equals(before), "neither save changed");

        // the first versions' private save: copied once; a device save alone counts as the app's save, and what the game changed in it since is never given up for the older one
        File t0 = new File(t, "private"), none = new File(t0, "none/x"), priv = new File(t0, "save/x"), mine = new File(t0, "saves/x");
        write(new File(SaveStore.device(priv), "dev.bin"), "device old");
        check(priv.equals(SaveMigrate.source(none, priv, mine, false)), "a private device save alone is copied");
        check(SaveMigrate.migrate(priv, mine).state == SaveMigrate.State.COPIED && SaveMigrate.source(none, priv, mine, true) == null, "once");
        finishCopy(priv, mine);
        write(new File(SaveStore.device(mine), "dev.bin"), "device played");
        for (boolean done : new boolean[] {true, false}) check(SaveMigrate.source(none, priv, mine, done) == null, "the next start plays the app's changed device save");
        write(new File(priv, "slot0.bin"), "main old");
        check(SaveMigrate.source(none, priv, mine, false) == null, "also beside a private main save");
        write(new File(SaveStore.device(mine), "dev.bin"), "device old");
        check(SaveMigrate.source(none, priv, mine, true) == null, "a completed device-only migration stays complete, even when the device saves still match");
        check(priv.equals(SaveMigrate.source(none, priv, mine, false)), "a copy cut off between its two renames is made again");
        File staged = new File(SaveMigrate.staging(mine), "main/slot0.bin");
        write(staged, "part");
        check(SaveMigrate.source(none, priv, mine, true) == null, "an incomplete staged main is no proof of an earlier copy");
        write(staged, "main old");
        check(priv.equals(SaveMigrate.source(none, priv, mine, true)), "the older copy stopped after the device rename, with a complete staged main");
        check(SaveMigrate.migrate(priv, mine).state == SaveMigrate.State.COPIED && SaveMigrate.source(none, priv, mine, true) == null && new File(mine, "slot0.bin").isFile(), "and then whole");
        check(old.equals(SaveMigrate.source(old, priv, new File(t0, "saves/y"), false)) && priv.equals(SaveMigrate.source(old, priv, new File(t0, "saves/y"), true)), "the save beside the game first, and only once");

        // an app save with only empty folders (the host made them) takes the copy
        File t2 = new File(t, "emptyapp"), old2 = save(new File(t2, "Switch2"), "two"), app2 = new File(t2, "appdata/saves/040074A01BF12000");
        new File(app2, "sub/deeper").mkdirs();
        r = SaveMigrate.migrate(old2, app2);
        check(r.state == SaveMigrate.State.COPIED && SaveStore.scan(app2).diff(SaveStore.scan(old2)) == null, "empty folders only: copied, " + r);
        check(!SaveStore.device(app2).exists(), "no device save made when the old one has none");
        // no old save: nothing
        File t3 = new File(t, "none"), old3 = new File(t3, "Switch2/saves/040074A01BF12000"), app3 = new File(t3, "appdata/saves/040074A01BF12000");
        old3.mkdirs();
        r = SaveMigrate.migrate(old3, app3);
        check(r.state == SaveMigrate.State.NO_OLD_SAVE && !app3.exists(), "no old save: nothing copied, " + r);

        // an old save with an unfinished commit: not copied (the host finishes it in the old folder this start), the old folder untouched
        File t4 = new File(t, "pending"), old4 = save(new File(t4, "Switch2"), "four"), app4 = new File(t4, "appdata/saves/040074A01BF12000");
        write(new File(old4.getPath() + ".new/slot0.bin"), "newer");
        write(SaveStore.marker(old4, 2), old4.getPath() + ".new");
        before = snapshot(old4.getParentFile());
        r = SaveMigrate.migrate(old4, app4);
        check(r.state == SaveMigrate.State.FAILED && r.message.contains("unfinished"), "an old save with a journal is not copied: " + r);
        check(!SaveMigrate.hasSave(app4) && snapshot(old4.getParentFile()).equals(before), "nothing in the app, the old folder untouched");

        // a copy that fails part way leaves no save to play from, and the next start copies it whole
        File t5 = new File(t, "fail"), old5 = save(new File(t5, "Switch2"), "five"), app5 = new File(t5, "appdata/saves/040074A01BF12000");
        write(new File(SaveStore.device(old5), "dev.bin"), "device five");
        before = snapshot(old5.getParentFile());
        new File(app5, "stuck").mkdirs();
        check(app5.setWritable(false), "set up: a folder that cannot be cleared");   // the move of the main save fails after the device save went in
        r = SaveMigrate.migrate(old5, app5);
        app5.setWritable(true);
        check(r.state == SaveMigrate.State.FAILED, "the failed move is reported: " + r);
        check(SaveStore.hasFiles(SaveStore.device(app5)), "set up: the failure came after the device save went in");
        check(!SaveStore.hasFiles(app5) && SaveMigrate.needed(old5, app5), "no main save in the app: the old folder is played, and the copy is needed still");
        check(!SaveMigrate.staging(app5).exists() && snapshot(old5.getParentFile()).equals(before), "no staging left; the old folder untouched");
        // While the original is unavailable this is a known partial copy, not a game with only a device save.
        check(SaveMigrate.source(none, none, app5, true) == null, "no source available at this start");
        try (SaveStore.Lock l = SaveStore.lock(app5)) {
            refused(() -> SaveMigrate.finish(app5, path -> check(false, "unfinished copy recorded")), "never play the device half on its own");
        }
        check(old5.equals(SaveMigrate.source(none, old5, app5, true)), "an earlier migration preference does not hide this interrupted copy");
        File played = new File(SaveStore.device(app5), "dev.bin");
        write(played, "played since");
        for (boolean done : new boolean[] {true, false}) check(SaveMigrate.source(none, old5, app5, done) == null, "a changed device save wins even with a migration record");
        check(SaveMigrate.migrate(old5, app5).state == SaveMigrate.State.FAILED && text(played).equals("played since"), "checked again under the locks");
        write(played, "device five");
        r = SaveMigrate.migrate(old5, app5);
        check(r.state == SaveMigrate.State.COPIED && SaveStore.scanParts(SaveStore.parts(app5)).diff(SaveStore.scanParts(SaveStore.parts(old5))) == null,
                "the next start copies it whole (the device save left in the app was the old one's copy): " + r);
        // a device save in the app that is not the old one's copy: not played as half a save
        File t6 = new File(t, "foreigndevice"), old6 = save(new File(t6, "Switch2"), "six"), app6 = new File(t6, "appdata/saves/040074A01BF12000");
        write(new File(SaveStore.device(old6), "dev.bin"), "device six");
        write(new File(SaveStore.device(app6), "dev.bin"), "another device save");
        r = SaveMigrate.migrate(old6, app6);
        check(r.state == SaveMigrate.State.FAILED && !SaveStore.hasFiles(app6) && text(new File(SaveStore.device(app6), "dev.bin")).equals("another device save"),
                "a foreign device save: refused, kept, nothing copied: " + r);
        // the old save in use (a backup of it works in this process): refused, nothing copied
        File t7 = new File(t, "locked"), old7 = save(new File(t7, "Switch2"), "seven"), app7 = new File(t7, "appdata/saves/040074A01BF12000");
        try (SaveStore.Lock l = SaveStore.lock(old7)) {
            r = SaveMigrate.migrate(old7, app7);
        }
        check(r.state == SaveMigrate.State.FAILED && !SaveMigrate.hasSave(app7), "the old save in use: not copied, " + r);
    }

    static void finishCopy(File from, File app) throws Exception {
        try (SaveStore.Lock l = SaveStore.lock(app)) {
            String[] copied = {null};
            SaveMigrate.finish(app, path -> copied[0] = path);
            check(from.getAbsolutePath().equals(copied[0]), "the preference records the finished copy");
            SaveMigrate.finish(app, path -> check(false, "a completed copy is recorded only once"));
        }
    }

    static void migrateUsers(File t) throws Exception {
        String a = "_user_00000000000000000000000000000002", b = "_user_0123456789abcdef0123456789abcdef";
        File priv = new File(t, "save/x"), app = new File(t, "saves/x"), none = new File(t, "none/x");
        File u = new File(priv + a), copy = new File(u + ".restore");
        write(new File(copy, "slot"), "second");
        write(SaveStore.marker(u, 2), copy.getAbsolutePath());
        check(priv.equals(SaveMigrate.source(none, priv, app, false)), "even a user's journal alone selects the private folder");
        check(SaveMigrate.migrate(priv, app).state == SaveMigrate.State.FAILED && SaveStore.pending(u), "recovery runs there before any copy");
        check(SaveStore.recover(priv) && text(new File(u, "slot")).equals("second"), "the second user's journal finishes under the game lock");
        write(new File(priv + b, "slot"), "third");
        for (String tail : new String[] {a + ".work", a + ".new", a + "0", "_user_short", "y" + a}) write(new File(priv + tail, "other"), "unrelated");
        Map<String, String> before = snapshot(priv.getParentFile());
        check(SaveMigrate.migrate(priv, app).state == SaveMigrate.State.COPIED, "two users without a primary save");
        finishCopy(priv, app);
        check(SaveStore.users(app).size() == 2 && text(new File(app + a, "slot")).equals("second") && text(new File(app + b, "slot")).equals("third"), "both users copied");
        check(snapshot(priv.getParentFile()).equals(before) && !new File(app + a + ".work").exists() && !new File(app + "_user_short").exists(), "the originals and other names are left alone");
        File hidden = new File(t, "hidden");
        check(hidden.mkdirs() && hidden.setReadable(false), "set up: a folder that cannot be listed");
        check(!SaveMigrate.needed(new File(hidden, "x"), new File(t, "saves/new")), "a folder that cannot be listed is no older save: a new game plays from the app's");
        hidden.setReadable(true);
        write(new File(app + b, "slot"), "played");
        write(new File(priv, "main"), "old");
        check(SaveMigrate.source(none, priv, app, false) == null && SaveMigrate.source(none, priv, app, true) == null, "another user's app save also wins");
        check(SaveMigrate.migrate(priv, app).state == SaveMigrate.State.FAILED && text(new File(app + b, "slot")).equals("played"), "another user's progress is never replaced");
    }
}
