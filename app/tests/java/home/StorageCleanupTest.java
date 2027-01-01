package dev.nxnative.android.home;

import android.content.*;
import android.os.Build;
import android.os.Environment;
import dev.nxnative.android.PackService;
import dev.nxnative.android.library.*;
import dev.nxnative.android.settings.Prefs;
import java.io.*;
import java.nio.file.Files;
import java.util.List;
import static dev.nxnative.android.home.StorageCleanup.roots;

public class StorageCleanupTest {
    static final String id = "0100000000001000";
    static File ext, dump, pack, job;

    static class Device extends Screen {
        boolean refuseStart, promoted;
        final PackService service = new PackService();
        public File getExternalFilesDir(String s) { return ext; }
        public ComponentName startService(Intent intent) {
            assert pack.exists() && intent.target == PackService.class;
            if (refuseStart) throw new IllegalStateException();
            if (promoted) try {
                PrepareQueue.write(PrepareLine.queueFile(this), List.of(), job.getPath());
            } catch (IOException e) { throw new AssertionError(e); }
            service.start(intent);
            return null;
        }
    }

    static File request(File work) throws Exception {
        Job j = Job.of(Job.fileOf(work), new org.json.JSONObject().put("format", 2).put("title_id", id)
                .put("dump", dump.getPath()).put("pack", pack.getPath()).put("work", work.getPath())
                .put("version", 1).put("created", 1).put("state", "paused").toString());
        j.save();
        return j.file;
    }

    static StorageScan.Result after(Context c, List<Game> games, StorageScan.Roots r, List<StorageScan.Item> selected) {
        return StorageScan.delete(StorageCleanup.recheck(c, games, r, selected), selected);
    }

    static void copies(Device c) throws Exception {
        ext = new File("app").getCanonicalFile();
        File copy = new File(ext, "games/game"), slot = put(new File(copy, "saves/name/progress"));
        for (String name : List.of("game/saves/name", "GAME/saves/name", "game")) {
            Prefs.folder(c, "save_" + id, new File(ext, "games/" + name).getPath());
            assert !GameCopy.deleteCopy(c, copy) && slot.isFile();
        }
        File other = new File(ext, "games/other");
        File data = put(new File(other, "data"));
        Files.createSymbolicLink(new File(other, "link").toPath(), slot.toPath());
        Files.writeString(data.toPath(), "before");
        assert StorageScan.size(other) == 6;
        Files.writeString(data.toPath(), "now");
        StorageScan.Result deleted = StorageScan.delete(roots(c, List.of()), List.of());
        assert GameCopy.deleteCopy(c, other, deleted) && deleted.freed == 3;
        assert GameCopy.deleteCopy(c, other) && Files.readString(slot.toPath()).equals("keep");
    }

    static File put(File f) throws Exception { f.getParentFile().mkdirs(); Files.writeString(f.toPath(), "keep"); return f; }
    static void cardOut(Device c, File root, String key) throws Exception {
        ext = new File(root, "app");
        File card = new File(root, "card");
        dump = put(new File(card, "game.nup"));
        String name = key.isEmpty() ? id : id + "-" + key;
        pack = put(new File(ext, "packs/" + name + "/main.patched.bin")).getParentFile();
        File temp = put(new File(ext, "temp/" + id + "/shader")).getParentFile();
        File save = put(new File(ext, "saves/" + id + "/progress"));
        Game g = new Game(id, "Game", dump.getPath(), pack.getPath());
        List<Game> games = List.of(g);
        StorageScan.Listed listed = new StorageScan.Listed(id, dump.getPath(), pack.getPath());
        StorageScan.Roots old = roots(c, games);
        List<StorageScan.Item> stale = StorageScan.gameData(old, listed, List.of(listed));
        assert stale.size() == 2;
        // Pause frees the queue. Home remembers the path, or keeps a receipt when another job took its place.
        job = request(new File(new File(card, id + "-work"), key));
        if (key.isEmpty()) Job.remember(c, job);
        else { Job.remember(c, job); Job.remember(c, new File("next")); }
        assert card.renameTo(new File(root, "ejected"));
        Environment.manager = false;
        StorageScan.Roots now = roots(c, games);
        StorageScan.Result removed = after(c, games, old, stale);
        assert pack.exists() && temp.exists() && removed.problems.size() == 2 : "card out: pack=" + pack.exists() + " temp=" + temp.exists();
        assert Files.readString(save.toPath()).equals("keep");
        assert StorageScan.gameData(now, listed, List.of(listed)).isEmpty();
        assert StorageScan.scan(now, List.of(), "", null).isEmpty();
        assert StorageScan.refuse(now, new File(pack, "shaders/layer")) != null;
        File other = new File(ext, "packs/" + id + "-42-" + "b".repeat(64));
        assert StorageScan.refuse(now, other) == null;
        Environment.manager = true;
        assert StorageScan.gameData(roots(c, games), listed, List.of(listed)).size() == 2 : "job gone on accessible storage";
        Job.remember(c, null);
        Environment.manager = false;
        PrepareQueue.write(PrepareLine.queueFile(c), List.of(), job.getPath());
        assert StorageScan.gameData(roots(c, games), listed, List.of(listed)).isEmpty() : "active job without request";
        Environment.manager = true;
    }
    static void copyReady(Device c, File root) throws Exception {
        ext = root;
        File copy = put(new File(ext, "games/finished.nup")), unused = put(new File(ext, "games/unused.nup"));
        StorageScan.Roots old = roots(c, List.of());
        List<StorageScan.Item> stale = StorageScan.scan(old, List.of(), "", null);
        assert stale.size() == 2;
        // The old Home finished the copy. The new Home has yet to take it.
        Prefs.open(c, "game_copy").edit().putString("done", copy.getPath()).putString("uri", "game").apply();
        List<StorageScan.Item> now = StorageScan.scan(roots(c, List.of()), List.of(), "", null);
        assert now.size() == 1 && now.get(0).file.equals(unused);
        assert after(c, List.of(), old, stale).problems.size() == 1;
        assert Files.readString(copy.toPath()).equals("keep") && !unused.exists();
        Prefs.open(c, "game_copy").edit().remove("uri").apply();
        assert GameCopy.deleteCopy(c, copy);
    }
    public static void main(String[] args) throws Exception {
        Device c = new Device();
        File base = new File(".").getCanonicalFile();
        copies(c);
        cardOut(c, new File(base, "paused"), "");
        cardOut(c, new File(base, "receipt"), "65536-" + "a".repeat(64));
        copyReady(c, new File(base, "ready"));
        for (String build : List.of("", "65536-abc")) {
            Build.VERSION.SDK_INT = build.isEmpty() ? 31 : 34;
            ext = new File(base, "root" + build);
            PrepareQueue.write(PrepareLine.queueFile(c), List.of(), null);
            dump = put(new File(ext, "games/game.nup"));
            pack = put(new File(ext, "packs/" + id + "/main.patched.bin")).getParentFile();
            File orphan = put(new File(ext, "games/unused.nup"));
            Prefs.folder(c, "save_" + id, new File(ext, "games/gone").getPath());
            StorageScan.Roots old = roots(c, List.of());
            if (StorageScan.refuse(old, new File(ext, "games/gone")) == null) throw new AssertionError("lost a removed game's save");
            List<StorageScan.Item> stale = StorageScan.scan(old, List.of(), "", null);
            assert stale.size() == 3 : stale;
            File work = new File(ext, "games/" + id + "-work");
            job = request(new File(work, build));
            File own = put(new File(work, "notes.txt"));
            StorageScan.Roots plain = AppStorage.roots(c, List.of());
            assert StorageScan.refuse(plain, new File(work, "../" + work.getName())) != null : "work stays without a readable job";
            List<StorageScan.Item> now = StorageScan.scan(roots(c, List.of()), List.of(), "", null);
            stale.add(new StorageScan.Item(StorageScan.Kind.UNUSED_COPIES, work, "work", 0));
            StorageScan.Result removed = after(c, List.of(), old, stale);
            assert now.size() == 1 && now.get(0).file.equals(orphan) && !orphan.exists() && removed.problems.size() == 3
                && job.isFile() && own.isFile() && dump.isFile() && pack.isDirectory()
                : now + " after cleanup: job=" + job.exists() + " input=" + dump.exists() + " pack=" + pack.exists();
            // Settings removes a pack that has a finished job waiting. It must leave other jobs and the input alone.
            Game g = new Game(id, "Game", dump.getPath(), pack.getPath());
            List<Game> games = List.of(g);
            String other = put(new File(ext, "other-job")).getPath(), active = new File(ext, "active").getPath();
            List<String> waiting = List.of(job.getPath(), other);
            PrepareQueue.write(PrepareLine.queueFile(c), waiting, active);
            List<StorageScan.Item> only = List.of(new StorageScan.Item(StorageScan.Kind.UNUSED_PACKS, pack, "pack", 4));
            assert !after(c, games, old, only).problems.isEmpty() && pack.exists() && PrepareLine.queued(c).equals(waiting) : "protected job " + PrepareLine.queued(c) + pack.exists();
            Job finished = Job.read(job);
            finished.state("done", "", "");
            finished.save();
            File temp = put(new File(ext, "temp/" + id + "/shader")).getParentFile();
            StorageScan.Roots r = roots(c, games);
            List<StorageScan.Item> clear = List.of(new StorageScan.Item(StorageScan.Kind.GAME_TEMP, temp, "temp", 4));
            assert after(c, games, r, clear).problems.isEmpty() && !temp.exists() && pack.exists() && PrepareLine.queued(c).equals(waiting);
            StorageScan.Listed listed = new StorageScan.Listed(id, g.gameDir, g.packDir);
            List<StorageScan.Item> pick = build.isEmpty() ? StorageScan.gameData(r, listed, List.of(listed)) : only;
            // A job can live beside a removable dump while its pack is still in app storage.
            File localJob = job;
            job = request(new File(base, "card" + build + "/" + id + "-work"));
            waiting = List.of(job.getPath(), other);
            PrepareQueue.write(PrepareLine.queueFile(c), waiting, active);
            Environment.manager = false;
            File away = new File(job + ".away");
            assert job.renameTo(away);
            assert !after(c, games, r, pick).problems.isEmpty() && pack.exists() && PrepareLine.queued(c).equals(waiting) : "lost pack while job away";
            File version = put(new File(ext, "packs/" + id + "-65536-abc/main.patched.bin")).getParentFile();
            File unrelated = put(new File(ext, "packs/0100000000002000/main.patched.bin")).getParentFile();
            List<StorageScan.Item> both = List.of(new StorageScan.Item(StorageScan.Kind.GAME_DATA, version, "version", 4),
                    new StorageScan.Item(StorageScan.Kind.UNUSED_PACKS, unrelated, "other", 4));
            assert after(c, games, r, both).problems.size() == 1 && version.exists() && !unrelated.exists() : "wrong title protected";
            assert away.renameTo(job);
            Environment.manager = true;
            job = localJob;
            waiting = List.of(job.getPath(), other);
            PrepareQueue.write(PrepareLine.queueFile(c), waiting, active);
            c.refuseStart = true;
            assert !after(c, games, r, pick).problems.isEmpty() && pack.exists() && PrepareLine.queued(c).equals(waiting) : "service unavailable";
            c.refuseStart = false;
            c.promoted = true;
            assert !after(c, games, r, pick).problems.isEmpty() && pack.exists() && PrepareLine.active(c).equals(job.getPath()) : "promoted during removal";
            c.promoted = false;
            PrepareQueue.write(PrepareLine.queueFile(c), waiting, active);
            File fail = new File(PrepareLine.queueFile(c) + ".tmp");
            assert fail.mkdir();
            android.util.Log.expectedError = message -> {
                assert message.endsWith("prepare_queue");
                android.util.Log.expectedError = null;
            };
            assert !after(c, games, r, pick).problems.isEmpty() && pack.exists() && PrepareLine.queued(c).equals(waiting) : "removed without saving the queue";
            assert android.util.Log.expectedError == null;
            assert fail.delete();
            assert after(c, games, r, pick).problems.isEmpty() && !pack.exists() && dump.exists() && job.exists();
            assert PrepareLine.queue(c).equals(List.of(active, other));
        }
    }
}
