package dev.nxnative.android.updates;

import android.app.AlertDialog;
import android.content.*;
import android.content.pm.*;
import android.os.*;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.library.*;
import dev.nxnative.android.settings.Setting;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.BooleanSupplier;
import static android.content.pm.PackageInstaller.*;

/** Stop at each main-thread handoff while the real lock checks, backups and staging run on workers. */
public class UpdateInstallTest extends Screen {
    static final PackageInstaller pi = PackageManager.installer;
    static final BlockingQueue<Runnable> ui = new LinkedBlockingQueue<>();
    static final Game card = new Game("040074A01BF12000", "Game", new File("games/dump").getAbsolutePath(), "pack");
    static BroadcastReceiver status;
    static final byte[] payload = new byte[131073];
    File apk, save;
    boolean preparing, launching, reject;
    int prompts;

    public boolean preparing() { return preparing; }
    public boolean canInstall() { return active && !launching; }
    public Intent registerReceiver(BroadcastReceiver r, IntentFilter filter, int flags) { status = r; return null; }
    public Intent registerReceiver(BroadcastReceiver r, IntentFilter filter) { status = r; return null; }
    public void startActivity(Intent i) {
        if ("confirm".equals(i.getAction())) {
            if (reject) throw new IllegalStateException();
            prompts++;
        }
        super.startActivity(i);
    }

    void next() throws Exception {
        Runnable r = ui.poll(3, TimeUnit.SECONDS);
        assert r != null : "missing callback, dialog " + (AlertDialog.last == null ? null : AlertDialog.last.title);
        r.run();
    }

    void until(BooleanSupplier done) throws Exception {
        for (int n = 0; !done.getAsBoolean(); n++) { assert n < 20; next(); }
    }

    void process(String name, int importance) {
        processes.process.processName = name == null ? null : "test:" + name;
        processes.process.importance = importance;
    }

    void begin(boolean backup) throws Exception {
        assert ui.isEmpty();
        process("home", 100);
        processes.denied = processes.unavailable = false;
        active = Environment.manager = PackageManager.installs = true;
        launching = preparing = destroyed = finished = reject = false;
        AlertDialog.last = null;
        started = null;
        prompts = 0;
        pi.fail = null;
        pi.committed = 0;
        pi.duringCopy = null;
        apk = Files.write(Files.createTempFile(Path.of("."), "update", ".apk"), payload).toFile();
        Setting.BACKUP_BEFORE_UPDATE.set(this, backup);
        Updater.resume(this);
        var begin = Updater.class.getDeclaredMethod("backupThenInstall", android.app.Activity.class, File.class);
        begin.setAccessible(true);
        begin.invoke(null, this, apk);
    }

    void retry() {
        assert apk.isFile() && Updater.pending() == apk && AlertDialog.last != null;
        AlertDialog.last.decline();
        assert !apk.exists() && Updater.pending() == null;
    }

    void blocked() throws Exception {
        next();
        assert pi.committed == 0;
        retry();
    }

    void activity() throws Exception {
        for (String name : List.of("game", "pack", "gpu_prepare", "oodle", "nx_convert")) {
            begin(false);
            process(name, 100);
            blocked();
        }
        begin(false);
        process("game", 400);
        processes.process.pid = 27;
        Files.writeString(ExitWatch.record(this).toPath(), "pid=27\nstate=running\n");
        blocked();
        Files.delete(ExitWatch.record(this).toPath());
        for (String state : List.of("launch", "prepare", "background", "unknown", "denied", "missing", "save", "finished", "played")) {
            begin(false);
            switch (state) {
                case "launch" -> launching = true;
                case "prepare" -> preparing = true;
                case "background" -> active = false;
                case "unknown" -> process(null, 100);
                case "denied" -> processes.denied = true;
                case "missing" -> processes.unavailable = true;
                case "save" -> { assert SaveWork.take("other"); }
                case "finished" -> { assert SaveWork.take("other"); SaveWork.give("other"); }
                case "played" -> Files.writeString(ExitWatch.record(this).toPath(), "run");
            }
            blocked();
            if (state.equals("save")) SaveWork.give("other");
        }
        for (Class<?> type : List.of(NspImport.class, GameCopy.class, NxPlayback.class)) {
            begin(false);
            var flag = type.getDeclaredField(type == NspImport.class ? "busy" : type == GameCopy.class ? "running" : "checking");
            flag.setAccessible(true);
            if (type == GameCopy.class) flag.setBoolean(null, true); else ((AtomicBoolean)flag.get(null)).set(true);
            try { blocked(); }
            finally {
                if (type == GameCopy.class) flag.setBoolean(null, false); else ((AtomicBoolean)flag.get(null)).set(false);
            }
        }
        try (SaveStore.Lock lock = SaveStore.tryLock(save)) {
            assert lock != null;
            begin(false);
            PackageManager.installs = false;
            blocked();
        }
    }

    void answer(int id, int code, boolean confirm) {
        Intent i = new Intent().putExtra(EXTRA_SESSION_ID, id).putExtra(EXTRA_STATUS, code);
        if (confirm) i.putExtra(Intent.EXTRA_INTENT, new Intent("confirm"));
        status.onReceive(this, i);
    }

    void stage() throws Exception {
        until(() -> pi.committed != 0);
        assert Arrays.equals(payload, pi.bytes.toByteArray()) && Updater.pending() == apk;
    }

    void confirm() throws Exception {
        answer(pi.committed + 1, STATUS_PENDING_USER_ACTION, true);
        assert ui.isEmpty() && prompts == 0 && apk.isFile();
        answer(pi.committed, STATUS_PENDING_USER_ACTION, true);
        next();
        assert prompts == 1 && Updater.pending() == null && !apk.exists();
        answer(pi.committed, STATUS_PENDING_USER_ACTION, true);
        assert ui.isEmpty() && prompts == 1;
    }

    void installation() throws Exception {
        pi.sessions.addAll(List.of(new SessionInfo(-3, "test", false), new SessionInfo(-2, "other", false), new SessionInfo(-1, "test", true)));
        for (int sdk : new int[]{31, 33}) {
            Build.VERSION.SDK_INT = sdk;
            begin(false);
            process(sdk == 31 ? "pack" : "game", 400);
            stage();
            assert pi.abandoned.contains(-3) && !pi.abandoned.contains(-2) && !pi.abandoned.contains(-1);
            confirm();
            answer(pi.committed, sdk == 31 ? STATUS_FAILURE_ABORTED : STATUS_FAILURE, false);
        }
        for (String fail : List.of("space", "write", "commit")) {
            begin(false);
            pi.fail = fail;
            until(() -> AlertDialog.last != null);
            assert pi.committed == 0;
            if (fail.equals("write")) assert pi.abandoned.contains(pi.next);
            pi.fail = null;
            AlertDialog.last.accept();
            stage();
            confirm();
        }
        begin(false);
        stage();
        answer(pi.committed, STATUS_FAILURE, false);
        assert Updater.pending() == null && !apk.exists() && prompts == 0;
        begin(false);
        stage();
        answer(pi.committed, STATUS_PENDING_USER_ACTION, false);
        retry();
        begin(false);
        stage();
        reject = true;
        answer(pi.committed, STATUS_PENDING_USER_ACTION, true);
        next();
        assert prompts == 0;
        retry();
    }

    void races() throws Exception {
        for (boolean confirm : new boolean[]{false, true}) {
            for (String state : List.of("game", "launch", "worker", "save", "lock", "prepare", "permission", "background", "destroy", "gone", "return")) {
                begin(state.equals("return") || state.equals("save"));
                if (confirm) stage();
                else {
                    next();
                    if (state.equals("return") || state.equals("save")) {
                        next();
                        until(() -> !AlertDialog.last.isShowing());
                    }
                }
                Runnable copy = confirm ? null : ui.poll(3, TimeUnit.SECONDS);
                try (SaveStore.Lock lock = state.equals("lock") ? SaveStore.tryLock(save) : null) {
                    Runnable change = () -> {
                        switch (state) {
                            case "game" -> process("game", 100);
                            case "worker" -> process("pack", 100);
                            case "launch" -> launching = true;
                            case "save" -> { assert SaveWork.take("other"); SaveWork.give("other"); }
                            case "prepare" -> preparing = true;
                            case "permission" -> PackageManager.installs = false;
                            case "background" -> active = false;
                            case "destroy" -> destroyed = true;
                            case "gone" -> { assert apk.delete(); }
                            case "return" -> Updater.resume(this);
                        }
                    };
                    if (confirm) {
                        change.run();
                        answer(pi.committed, STATUS_PENDING_USER_ACTION, true);
                    } else { pi.duringCopy = change; copy.run(); }
                    if (!destroyed || !confirm) next();
                    assert prompts == 0 && (confirm || pi.committed == 0) : state;
                    if (destroyed) { assert Updater.pending() == apk; assert apk.delete(); }
                    else if (!state.equals("gone")) retry();
                    else assert Updater.pending() == null;
                }
            }
        }
    }

    void permissions() throws Exception {
        for (String action : List.of("cancel", "deny", "gone", "busy", "allow")) {
            begin(false);
            PackageManager.installs = false;
            next();
            assert pi.committed == 0 && Updater.pending() == apk && apk.isFile();
            if (action.equals("cancel")) AlertDialog.last.decline();
            else {
                AlertDialog.last.accept();
                assert started.getAction().equals("android.settings.MANAGE_UNKNOWN_APP_SOURCES");
                if (action.equals("gone")) assert apk.delete();
                PackageManager.installs = !action.equals("deny");
                preparing = action.equals("busy");
                Updater.resume(this);
                if (preparing) blocked();
                else if (action.equals("allow")) { stage(); confirm(); }
            }
            assert Updater.pending() == null && !apk.exists();
        }
    }

    void backups() throws Exception {
        File dest = SaveWork.backups(card);
        begin(true);
        PackageManager.installs = Environment.manager = false;
        next();
        assert !dest.exists();
        AlertDialog.last.accept();
        PackageManager.installs = true;
        Updater.resume(this);
        next();
        next();
        assert !dest.exists();
        AlertDialog.last.accept();
        Path slot = new File(save, "slot").toPath();
        Files.writeString(slot, "after permission");
        Environment.manager = true;
        Updater.resume(this);
        stage();
        assert SaveStore.list(dest).size() == 1;
        assert Files.readString(new File(SaveStore.list(dest).get(0).dir, "main/slot").toPath()).equals("after permission");
        confirm();
        Files.writeString(slot, "original");
        for (boolean late : List.of(false, true)) {
            Game extra = new Game("040074A01BF13000", "Second", "games/other", "other");
            Game.save(this, List.of(card, extra));
            begin(true);
            Environment.manager = false;
            next();
            next();
            AlertDialog first = AlertDialog.last;
            if (late) {
                Path other = Folders.save(this, extra).toPath();
                Files.createDirectories(other);
                Files.writeString(other.resolve("slot"), "new");
            }
            first.neutral();
            if (late) {
                until(() -> AlertDialog.last != first && AlertDialog.last.title != null && AlertDialog.last.title.equals(
                        dev.nxnative.android.base.Tx.s(dev.nxnative.android.R.string.settings_update_backup_failed_title)));
                assert pi.committed == 0;
                AlertDialog.last.accept();
            }
            stage();
            confirm();
            Game.save(this, List.of(card));
        }
        begin(true);
        Environment.manager = false;
        next();
        next();
        AlertDialog.last.accept();
        Updater.resume(this);
        next();
        next();
        AlertDialog.last.decline();
        assert !apk.exists() && pi.committed == 0;
        begin(true);
        next();
        assert SaveWork.take("other");
        SaveWork.give("other");
        until(() -> AlertDialog.last != null && AlertDialog.last.title != null && AlertDialog.last.isShowing()
                && AlertDialog.last.title.equals(dev.nxnative.android.base.Tx.s(dev.nxnative.android.R.string.settings_update_not_installed)));
        assert pi.committed == 0;
        retry();
    }

    public static void main(String[] args) throws Exception {
        Looper.main = ui::add;
        UpdateInstallTest a = new UpdateInstallTest();
        Game.save(a, List.of(card));
        a.save = Folders.save(a, card);
        Files.createDirectories(a.save.toPath());
        Path slot = Files.writeString(new File(a.save, "slot").toPath(), "original");
        new Random(32).nextBytes(payload);
        a.activity();
        a.installation();
        a.permissions();
        a.backups();
        a.races();
        assert Files.readString(slot).equals("original");
    }
}
