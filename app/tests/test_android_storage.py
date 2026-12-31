"""The launcher's Settings > Storage (StorageScan.java with app/src/jvmtest's StorageScanJvmTest; StorageUi shows it on the phone): the save guard, what the
scan lists and keeps, Remove game data, and a deletion that leaves every save as it was. Also checks that the file names StorageScan repeats still match the classes
that write them. The JVM part is skipped without a JDK."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/StorageScanJvmTest.java'


class StorageNames(unittest.TestCase):
    def test_names_match(self):
        scan = (SRC / 'StorageScan.java').read_text()

        def const(text, name):
            m = re.search(r'\b' + name + r'\s*=\s*"([^"]*)"', text)
            self.assertIsNotNone(m, name)
            return m.group(1)
        pz, dz, lp = (SRC / 'PackZip.java').read_text(), (SRC / 'DriverZip.java').read_text(), (SRC / 'LogProvider.java').read_text()
        self.assertEqual(const(scan, 'PACK_PARTIAL'), const(pz, 'PARTIAL'))
        self.assertEqual(const(scan, 'PACK_REPLACED'), const(pz, 'REPLACED'))
        self.assertEqual(const(scan, 'DRIVER_INSTALLING'), const(dz, 'INSTALLING'))
        self.assertEqual(const(scan, 'DRIVER_REPLACED'), const(dz, 'REPLACED'))
        self.assertEqual(const(scan, 'DIGEST'), const(lp, 'DIGEST'))


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class StorageScanJvm(unittest.TestCase):
    def test_remove_copy(self):
        # Exercise Delete the copy after the card has left the list.
        copy = (SRC / 'GameCopy.java').read_text()
        usable = copy[copy.index('    private static File usable('):copy.index('    private static int boots(')]
        code = usable + copy[copy.index('    static boolean deleteCopy('):].replace('android.content.Context', 'Context')
        delete = (SRC / 'GameDelete.java').read_text()
        estimate = delete[delete.index('final boolean takeCopy'):delete.index('a.runOnUiThread')]
        total = delete.split('R.string.game_in_all_cannot_be_undone, ', 1)[1].split('));', 1)[0]
        result = delete[delete.index('StorageScan.Result res ='):delete.index('File work =')]
        stub = '''package dev.nxnative.android;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.*;
class RemoveCopy {
    static File root;
    static StorageScan.Roots paths;
    static class Context {}
    static class AppStorage {
        static File root(Context c) { return root; }
        static StorageScan.Roots roots(Context c, List<Game> games) { return paths; }
    }
    static class R { static class string { static int err_not_all_deleted; } }
    static class Tx { static String s(int key, String path) { return path; } }
    static class Game { String gameDir; static List<Game> load(Context c) { return List.of(); } }
    static void checkTotal(File copy) throws Exception {
        Context app = new Context();
        Game g = new Game();
        g.gameDir = copy.getPath();
        StorageScan.Roots r = paths;
        List<StorageScan.Item> items = List.of();
        long nxBytes = 2;
        boolean isCopy = true, saveInside = false;
        ''' + estimate + '''
        String shown = ''' + total + ''';
        Files.writeString(new File(copy, "data").toPath(), "now");
        ''' + result.replace('GameCopy.', '') + '''
        if (!shown.equals("8 B") || done != 5 || copy.exists() || !problems.isEmpty())
            throw new AssertionError("including the copy: shown " + shown + ", credited " + done);
    }
    public static void main(String[] args) throws Exception {
        root = new File(args[0]);
        File copy = new File(root, "games/game"), picked = new File(copy, "saves/name");
        File slot = new File(picked, "progress");
        picked.mkdirs();
        Files.writeString(slot.toPath(), "player");
        paths = new StorageScan.Roots(root, null, null, null).save(picked);
        if (deleteCopy(new Context(), copy) || !slot.isFile() || !Files.readString(slot.toPath()).equals("player"))
            throw new AssertionError("removed a picked save inside the game copy");
        paths = new StorageScan.Roots(root, null, null, null).save(new File(root, "games/GAME/saves/name"));
        if (deleteCopy(new Context(), copy) || !slot.isFile()) throw new AssertionError("different case");
        paths = new StorageScan.Roots(root, null, null, null).save(new File(root, "games/game"));
        if (deleteCopy(new Context(), copy) || !slot.isFile()) throw new AssertionError("same folder");
        File other = new File(root, "games/other");
        other.mkdirs();
        Files.writeString(new File(other, "data").toPath(), "before");
        Files.createSymbolicLink(new File(other, "link").toPath(), slot.toPath());
        checkTotal(other);
        if (!Files.readString(slot.toPath()).equals("player")) throw new AssertionError("link followed");
        if (!deleteCopy(new Context(), other)) throw new AssertionError("copy already removed");
    }
'''
        with tempfile.TemporaryDirectory() as temp:
            d = Path(temp)
            src = d/'RemoveCopy.java'
            src.write_text(stub+code)
            subprocess.run(['javac', '-encoding', 'UTF-8', '-d', d, WORDS, SRC/'StorageScan.java', SRC/'CopyPlan.java', SRC/'Pace.java', src], check=True)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.RemoveCopy', d/'app'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_paused_copy_with_no_card(self):
        """A paused job can outlive its service. Repeat the real scan and confirmation with a job appearing while the dialog is up."""
        ui = (SRC / 'StorageUi.java').read_text()
        storage = (SRC / 'AppStorage.java').read_text()
        start = storage.index('static StorageScan.Roots roots(')
        roots = storage[start:storage.index('/**', start)]
        protect = ui[ui.index('private static final java.util.regex.Pattern JOB_PATH'):ui.index('static List<StorageScan.Listed> listed(')]
        scan = ui[ui.index('StorageScan.Roots r = AppStorage.roots(app, games);'):ui.index('List<StorageScan.Item> items = StorageScan.scan')]
        remove = ui[ui.index('new Thread(() -> {', ui.index('private static void confirm(')):].split('-> {', 1)[1].split('a.runOnUiThread', 1)[0]
        od = launcher_src.APP / 'ondevice/java/dev/nxnative/android'
        service = (od / 'PackService.java').read_text()
        start = service[service.index('public int onStartCommand('):service.index('if (ACTION_QUEUE_FIRST.equals(action))')]
        receiver = service[service.index('private static android.os.ResultReceiver replyReceiver('):service.index('private static boolean recoverable(')]
        dequeue = service[service.index('static boolean removeQueued('):service.index('private boolean storeQueue(')].replace('android.os.ResultReceiver', 'ResultReceiver')
        probe = '''package dev.nxnative.android;
import java.io.*;
import java.util.*;
import java.nio.file.Files;
class Check {
    static File ext, dump, pack, update, job;
    static String id = "0100000000001000";
    static class Bundle {}
    static class Build { static class VERSION { static int SDK_INT; } }
    static class ResultReceiver {
        ResultReceiver(Object handler) {}
        void send(int code, Bundle data) { onReceiveResult(code, data); }
        protected void onReceiveResult(int code, Bundle data) {}
    }
    static class Intent {
        String action, path;
        ResultReceiver reply;
        Intent(Context c, Class<?> service) { assert service == PackService.class; }
        Intent setAction(String a) { action = a; return this; }
        String identifier;
        Intent setIdentifier(String id) { identifier = id; return this; }
        String getIdentifier() { return identifier; }
        String getAction() { return action; }
        String getStringExtra(String k) { return k.equals(PackService.EXTRA_JOB) ? path : null; }
        boolean hasExtra(String k) { return k.equals(PackService.EXTRA_RESUME_REPLY) && reply != null; }
        ResultReceiver getParcelableExtra(String k, Class<?>... type) { return hasExtra(k) ? reply : null; }
        Intent putExtra(String k, String p) { assert k.equals(PackService.EXTRA_JOB); path = p; return this; }
        Intent putExtra(String k, ResultReceiver r) { assert k.equals(PackService.EXTRA_RESUME_REPLY); reply = r; return this; }
    }
    static class Context {
        boolean refuseStart, promoted, cardOut;
        void startService(Intent i) {
            if (refuseStart) throw new IllegalStateException("service unavailable");
            assert pack.exists() : "removed before asking the service";
            assert PackService.ACTION_CANCEL_QUEUED.equals(i.action);
            if (promoted) {
                List<String> waiting = PrepareLine.queued(this);
                assert waiting.remove(i.path) && new PackService().storeQueue(waiting, i.path);
            }
            new PackService().onStartCommand(i, 0, 1);
        }
        File getFilesDir() { return new File(ext,"files"); }
        File getCacheDir() { return new File(ext,"cache"); }
        File getNoBackupFilesDir() { return new File(ext,"private"); }
        Context getApplicationContext() { return this; }
    }
    static class Game { String titleId, gameDir, packDir; String saveId() { return titleId; } }
    static class GameCopy {
        static File ready;
        static File unfinished(Context c) { return null; }
        static File waitingForHome(Context c) { return ready; }
    }
    static class Profile { String titleId; static List<Profile> all() { return List.of(); } }
    static class Prefs {
        static Prefs of(Context c) { return new Prefs(); }
        java.util.Map<String, ?> getAll() { return java.util.Map.of("folder_save_gone", new File(ext,"games/gone/progress").getPath()); }
        static File oldSaveDefault(File f, String t) { return null; } static String folder(Context c, String k) { return null; } }
    static class Folders { static File save(Context c, Game g) { return null; } }
    static class AppStorage {
        ''' + roots + '''
        static File root(Context c) { return ext; }
        static File save(Context c, String t) { return null; }
        static boolean away(Context c, File f) { return CopyPlan.unseen(f, !c.cardOut || CopyPlan.inApp(ext, f.getPath())); }
    }
    static class GameList { static boolean samePath(String a, String b) { return a.equals(b); } }
    static class PrepareLine {
        static File file() { return new File(ext, "queue"); }
        static File queueFile(Context c) { return file(); }
        static List<String> queue(Context c) {
            try { return file().exists() ? PrepareQueue.read(file()) : new ArrayList<>(List.of("")); }
            catch (IOException e) { throw new AssertionError(e); }
        }
        static List<String> queued(Context c) { List<String> q = queue(c); q.remove(0); return q; }
        static String active(Context c) { return queue(c).get(0); }
    }
    static class PackService extends Context {
        static final String ACTION_CANCEL_QUEUED = "cancel", EXTRA_JOB = "job", EXTRA_RESUME_REPLY = "reply";
        static Job queuedJob(Context c, String path) throws IOException { return Job.read(new File(path)); }
        static Job readJob(List<String> q, String path) {
            try { return Job.read(new File(path)); } catch (IOException e) { return null; }
        }
        boolean storeQueue(List<String> waiting, String active) {
            try { PrepareQueue.write(PrepareLine.file(), waiting, active); return true; }
            catch (IOException e) { return false; }
        }
        Object worker;
        static final int START_NOT_STICKY = 2;
        void clearWriteError() {}
        void stopSelf(int id) {}
        int restartWithQueue() { throw new AssertionError("no worker"); }
        ''' + start.replace('android.os.', '') + '''
            throw new AssertionError(action);
        }
        ''' + receiver.replace('android.os.', '') + dequeue + '''
    }
    static class Ondevice { static List<File> jobsOf(Game g) { return List.of(); } }
    static class Job {
        File file = job;
        String buildKey() { return ""; } long created() { return 1; }
        int program() { return 0; } int version() { return 1; }
        static File last;
        static List<String> pending = List.of();
        static File remembered(Context c) { return last; }
        static List<String> receipts(Context c) { return pending; }
        static File fileOf(File w) { return new File(w, "ondevice/job.json"); }
        static Job queued(File f, String request) throws IOException { return read(f); }
        static Job read(File f) throws IOException { if (!f.equals(job) || !f.isFile()) throw new IOException(); return new Job(); }
        static String status = "paused";
        String state() { return status; } String titleId() { return id; }
        File dump() { return dump; } File pack() { return pack; } File work() { return job.getParentFile().getParentFile(); }
    }
    static class Nup {
        File file = update;
        static List<Nup> companions(File f) { return f.equals(dump) ? List.of(new Nup()) : List.of(); }
        static java.security.MessageDigest sha256() {
            try { return java.security.MessageDigest.getInstance("SHA-256"); }
            catch (Exception e) { throw new AssertionError(e); }
        }
    }
    ''' + protect + '''
    static StorageScan.Roots before(Context app, List<Game> games) {
        ''' + scan + '''
        return r;
    }
    static StorageScan.Result after(Context a, List<Game> current, StorageScan.Roots r, List<StorageScan.Item> l) {
        ''' + remove + '''
        return res;
    }
    static File put(File f) throws IOException { f.getParentFile().mkdirs(); Files.writeString(f.toPath(), "keep"); return f; }
    static void cardOut(Context c, File root, String key) throws IOException {
        ext = new File(root, "app");
        File card = new File(root, "card");
        dump = put(new File(card, "game.nup"));
        String name = key.isEmpty() ? id : id + "-" + key;
        pack = put(new File(ext, "packs/" + name + "/main.patched.bin")).getParentFile();
        File temp = put(new File(ext, "temp/" + id + "/shader")).getParentFile();
        File save = put(new File(ext, "saves/" + id + "/progress"));
        Game g = new Game(); g.titleId = id; g.gameDir = dump.getPath(); g.packDir = pack.getPath();
        List<Game> games = List.of(g);
        StorageScan.Listed listed = new StorageScan.Listed(id, dump.getPath(), pack.getPath());
        StorageScan.Roots old = before(c, games);
        List<StorageScan.Item> stale = StorageScan.gameData(old, listed, List.of(listed));
        assert stale.size() == 2;
        // Pause frees the queue. Home remembers the path, or keeps a receipt when another job took its place.
        job = put(Job.fileOf(new File(new File(card, id + "-work"), key)));
        if (key.isEmpty()) Job.last = job;
        else Job.pending = List.of(job.getPath());
        assert card.renameTo(new File(root, "ejected"));
        c.cardOut = true;
        StorageScan.Roots now = before(c, games);
        StorageScan.Result removed = after(c, games, old, stale);
        assert pack.exists() && temp.exists() && removed.problems.size() == 2 : "card out: pack=" + pack.exists() + " temp=" + temp.exists();
        assert Files.readString(save.toPath()).equals("keep");
        assert StorageScan.gameData(now, listed, List.of(listed)).isEmpty();
        assert StorageScan.scan(now, List.of(), "", null).isEmpty();
        assert StorageScan.refuse(now, new File(pack, "shaders/layer")) != null;
        File other = new File(ext, "packs/" + id + "-42-" + "b".repeat(64));
        assert StorageScan.refuse(now, other) == null;
        c.cardOut = false;
        assert StorageScan.gameData(before(c, games), listed, List.of(listed)).size() == 2 : "job gone on accessible storage";
        Job.last = null;
        Job.pending = List.of();
        c.cardOut = true;
        PrepareQueue.write(PrepareLine.file(), List.of(), job.getPath());
        assert StorageScan.gameData(before(c, games), listed, List.of(listed)).isEmpty() : "active job without request";
        c.cardOut = false;
    }
    static void copyReady(Context c, File root) throws IOException {
        ext = root;
        File copy = put(new File(ext, "games/finished.nup")), unused = put(new File(ext, "games/unused.nup"));
        StorageScan.Roots old = before(c, List.of());
        List<StorageScan.Item> stale = StorageScan.scan(old, List.of(), "", null);
        assert stale.size() == 2;
        // The old Home finished the copy. The new Home has yet to take it.
        GameCopy.ready = copy;
        List<StorageScan.Item> now = StorageScan.scan(before(c, List.of()), List.of(), "", null);
        assert now.size() == 1 && now.get(0).file.equals(unused);
        assert after(c, List.of(), old, stale).problems.size() == 1;
        assert Files.readString(copy.toPath()).equals("keep") && !unused.exists();
        GameCopy.ready = null;
        assert !StorageScan.copyInUse(before(c, List.of()), copy);
    }
    static void originals(Context c, File root) throws IOException {
        ext = new File(root, "app");
        File imported = put(new File(root, "Download/game.xci")), used = put(new File(root, "Download/used.nsp")), saved = put(new File(root, "dump/saves/x/save.bin"));
        StorageScan.Roots r = before(c, List.of());
        r.parts.add(used);
        r.saves.add(saved.getParentFile());
        assert !StorageScan.needed(r, imported) : "nothing uses it";
        assert StorageScan.needed(r, used) : "a listed game is read from it";
        assert StorageScan.needed(r, used.getParentFile()) : "a listed game lies in it";
        assert StorageScan.needed(r, new File(root, "dump")) : "a save lies in it";
        assert StorageScan.needed(r, put(new File(ext, "games/copied.xci"))) : "the app's own file";
    }
    public static void main(String[] args) throws IOException {
        Context c = new Context();
        originals(c, new File(args[0], "originals"));
        cardOut(c, new File(args[0], "paused"), "");
        cardOut(c, new File(args[0], "receipt"), "65536-" + "a".repeat(64));
        copyReady(c, new File(args[0], "ready"));
        for (String build : List.of("", "65536-abc")) {
            Build.VERSION.SDK_INT = build.isEmpty() ? 31 : 34;
            ext = new File(args[0], "root" + build);
            dump = put(new File(ext, "games/game.nup")); update = put(new File(ext, "games/update.nup"));
            pack = put(new File(ext, "packs/" + id + "/main.patched.bin")).getParentFile();
            File orphan = put(new File(ext, "games/unused.nup"));
            StorageScan.Roots old = before(c, List.of());
            if (StorageScan.refuse(old, new File(ext, "games/gone")) == null) throw new AssertionError("lost a removed game's save");
            List<StorageScan.Item> stale = StorageScan.scan(old, List.of(), "", null);
            assert stale.size() == 4 : stale;
            File work = new File(ext, "games/" + id + "-work");
            job = put(Job.fileOf(new File(work, build)));
            File own = put(new File(work, "notes.txt"));
            StorageScan.Roots plain = new StorageScan.Roots(ext, null, null, null);
            assert StorageScan.refuse(plain, new File(work, "../" + work.getName())) != null : "work stays without a readable job";
            List<StorageScan.Item> now = StorageScan.scan(before(c, List.of()), List.of(), "", null);
            stale.add(new StorageScan.Item(StorageScan.Kind.UNUSED_COPIES, work, "work", 0));
            StorageScan.Result removed = after(c, List.of(), old, stale);
            assert now.size() == 1 && now.get(0).file.equals(orphan) && !orphan.exists() && removed.problems.size() == 4
                && job.isFile() && own.isFile() && dump.isFile() && update.isFile() && pack.isDirectory()
                : now + " after cleanup: job=" + job.exists() + " input=" + dump.exists() + " pack=" + pack.exists();
            // Settings removes a pack that has a finished job waiting. It must leave other jobs and the input alone.
            Game g = new Game(); g.titleId = id; g.gameDir = dump.getPath(); g.packDir = pack.getPath();
            List<Game> games = List.of(g);
            String other = new File(ext, "other-job").getPath(), active = new File(ext, "active").getPath();
            List<String> waiting = List.of(job.getPath(), other);
            PrepareQueue.write(PrepareLine.file(), waiting, active);
            List<StorageScan.Item> only = List.of(new StorageScan.Item(StorageScan.Kind.UNUSED_PACKS, pack, "pack", 4));
            assert !after(c, games, old, only).problems.isEmpty() && pack.exists() && PrepareLine.queued(c).equals(waiting) : "protected job";
            Job.status = "done";
            File temp = put(new File(ext, "temp/" + id + "/shader")).getParentFile();
            StorageScan.Roots r = before(c, games);
            List<StorageScan.Item> clear = List.of(new StorageScan.Item(StorageScan.Kind.GAME_TEMP, temp, "temp", 4));
            assert after(c, games, r, clear).problems.isEmpty() && !temp.exists() && pack.exists() && PrepareLine.queued(c).equals(waiting);
            StorageScan.Listed listed = new StorageScan.Listed(id, g.gameDir, g.packDir);
            List<StorageScan.Item> pick = build.isEmpty() ? StorageScan.gameData(r, listed, List.of(listed)) : only;
            // A job can live beside a removable dump while its pack is still in app storage.
            File away = new File(job + ".away");
            assert job.renameTo(away);
            assert !after(c, games, r, pick).problems.isEmpty() && pack.exists() && PrepareLine.queued(c).equals(waiting) : "lost pack while job away";
            File version = put(new File(ext, "packs/" + id + "-65536-abc/main.patched.bin")).getParentFile();
            File unrelated = put(new File(ext, "packs/0100000000002000/main.patched.bin")).getParentFile();
            List<StorageScan.Item> both = List.of(new StorageScan.Item(StorageScan.Kind.GAME_DATA, version, "version", 4),
                    new StorageScan.Item(StorageScan.Kind.UNUSED_PACKS, unrelated, "other", 4));
            assert after(c, games, r, both).problems.size() == 1 && version.exists() && !unrelated.exists() : "wrong title protected";
            assert away.renameTo(job);
            c.refuseStart = true;
            assert !after(c, games, r, pick).problems.isEmpty() && pack.exists() && PrepareLine.queued(c).equals(waiting) : "service unavailable";
            c.refuseStart = false;
            c.promoted = true;
            assert !after(c, games, r, pick).problems.isEmpty() && pack.exists() && PrepareLine.active(c).equals(job.getPath()) : "promoted during removal";
            c.promoted = false;
            PrepareQueue.write(PrepareLine.file(), waiting, active);
            File fail = new File(PrepareLine.file() + ".tmp");
            assert fail.mkdir();
            assert !after(c, games, r, pick).problems.isEmpty() && pack.exists() && PrepareLine.queued(c).equals(waiting) : "removed without saving the queue";
            assert fail.delete();
            assert after(c, games, r, pick).problems.isEmpty() && !pack.exists() && dump.exists() && job.exists();
            assert PrepareLine.queue(c).equals(List.of(active, other)) : "would prepare again: " + PrepareLine.queue(c);
            Job.status = "paused";
        }
    }
}
'''
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'Check.java'
            src.write_text(probe)
            subprocess.run(['javac', '-d', d, WORDS, SRC / 'StorageScan.java', SRC / 'CopyPlan.java', SRC / 'Pace.java', SRC / 'Streams.java', od / 'PrepareQueue.java', src], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.Check', d], check=True)

    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(d / 'classes'), str(WORDS), str(SRC / 'StorageScan.java'), str(SRC / 'CopyPlan.java'), str(SRC / 'Pace.java'),
                                str(TEST)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            (d / 'run').mkdir()
            r = subprocess.run(['java', '-cp', str(d / 'classes'), 'dev.nxnative.android.StorageScanJvmTest', str(d / 'run')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
