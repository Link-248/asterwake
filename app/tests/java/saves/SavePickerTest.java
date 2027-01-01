package dev.nxnative.android.saves;

import android.app.AlertDialog;
import android.content.*;
import android.content.ContentResolver.Entry;
import android.net.Uri;
import android.os.*;
import dev.nxnative.android.formats.PickedPath;
import dev.nxnative.android.home.*;
import dev.nxnative.android.library.*;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import static dev.nxnative.android.saves.SaveUi.*;

public class SavePickerTest {
    static final Game game = new Game("040074A01BF12000", "Game", new File("games/dump").getAbsolutePath(), "pack");
    static final Intent result = new Intent().setData(Uri.parse("content://provider/root"));
    static byte[] zip;

    static Screen pick(int op) {
        Screen a = new Screen();
        if (op == CREATE_EXPORT) backup(a, game);
        else {
            importPick(a, game);
            AlertDialog.last.select(op == PICK_IMPORT_DIR ? 1 : 0);
        }
        assert a.request == op : a.error;
        Bundle state = new Bundle();
        a.savePicks(state);
        assert state.getBundle("save_pick") != null;
        Screen next = new Screen();
        next.restorePicks(state);
        return next;
    }

    public static List<SaveStore.Backup> backups(Screen screen, Game card) { return copies(screen, card); }

    public static void checkRestore(Screen a, Game card, boolean allowed) {
        a.error = null;
        importPick(a, card);
        assert (a.error == null) == allowed : a.error;
    }

    static void stale(int op) {
        for (String key : List.of("user", "save", "game", "pack", "title", "owner", "cancel", "lost", "missing", "wrong", "empty")) {
            Screen a = pick(op);
            switch (key) {
                case "cancel" -> {
                    assert documentResult(a, op, 0, null);
                    assert a.error == null && a.pendingSave == null;
                }
                case "lost" -> a = new Screen();
                case "missing" -> Game.save(a, List.of());
                case "wrong" -> a.pendingSave.putInt("request", 999);
                case "empty" -> {}
                default -> a.pendingSave.putString(key, "changed");
            }
            assert documentResult(a, op, -1, key.equals("empty") ? null : result);
            assert a.error != null && a.pendingSave == null && !SaveWork.busy() : key;
            Game.save(a, List.of(game));
        }
    }

    static void deliver(Screen a, int op) throws Exception {
        assert !documentResult(a, 999, -1, result);
        assert documentResult(a, op, -1, result);
        assert a.pendingSave == null && SaveWork.busy() : a.error;
        a.complete();
        assert !SaveWork.busy() && a.error == null : a.error;
        assert documentResult(a, op, -1, result);
        assert a.error != null && !SaveWork.busy();
        a.error = null;
    }

    static ContentResolver folder(String mode) {
        ContentResolver cr = mode.equals("stalled") ? new ContentResolver() {
            public InputStream openInputStream(Uri uri) {
                return new ByteArrayInputStream(new byte[]{1,2}) {
                    public int read(byte[] b, int off, int n) { return pos == 1 ? 0 : super.read(b, off, 1); }
                };
            }
        } : new ContentResolver();
        if (mode.equals("error")) cr.extras.putString("error", "unavailable");
        if (mode.equals("loading")) cr.extras.putBoolean("loading", true);
        cr.omitSize = mode.equals("no size");
        Long size = mode.equals("unknown") || mode.equals("stalled") ? null : mode.equals("short") ? 40L : 3L;
        Entry slot = new Entry("1", "slot", "file", size);
        Entry dir = new Entry("2", "sub", "vnd.android.document/directory", null);
        cr.children.put("2", List.of(slot));
        cr.children.put("root", switch (mode) {
            case "duplicate" -> List.of(slot, slot);
            case "trimmed" -> List.of(slot, new Entry("2", "slot ", "file", 3L));
            case "folders" -> List.of(dir, dir);
            case "unsafe" -> List.of(new Entry("1", "../slot", "file", size));
            default -> List.of(slot);
        });
        cr.files.put("1", "new".getBytes());
        return cr;
    }

    static void imports(Path slot) throws Exception {
        File base = new File("external/save-import");
        Path live = new File(base, "other/slot").toPath();
        Files.createDirectories(live.getParent());
        Files.writeString(live, "mine");
        assert live.getParent().toFile().setLastModified(1000);
        for (String mode : List.of("loading", "error", "duplicate", "folders", "trimmed", "unsafe", "short", "stalled",
                "broken", "destroyed", "zip", "no size", "unknown", "cancel", "late", "busy", "restore")) {
            int op = mode.equals("zip") || mode.equals("broken") ? PICK_IMPORT_ZIP : PICK_IMPORT_DIR;
            Screen a = pick(op);
            a.resolver = folder(mode);
            a.resolver.files.put("root", mode.equals("zip") ? zip : new byte[]{1});
            a.destroyed = mode.equals("destroyed");
            deliver(a, op);
            boolean confirm = List.of("zip", "no size", "unknown", "cancel", "late", "busy", "restore").contains(mode);
            assert a.saveDialogs.size() == (confirm ? 1 : 0) : mode + " " + AlertDialog.last.message;
            if (confirm) {
                assert base.list().length == 2;
                AlertDialog q = a.saveDialogs.get(0);
                if (mode.equals("late")) a.finished = true;
                if (mode.equals("busy")) assert SaveWork.take(game.saveId());
                if (List.of("late", "busy", "restore").contains(mode)) q.accept();
                else q.dismiss();
                q.accept(); // a second answer cannot take the staging directory
                if (mode.equals("busy")) SaveWork.give(game.saveId());
                if (mode.equals("restore")) a.complete();
            }
            long end = System.nanoTime() + 2_000_000_000L;
            while (base.list().length > 1 && System.nanoTime() < end) Thread.yield();
            assert !SaveWork.busy() && base.list().length == 1 && Files.readString(live).equals("mine") : mode;
            assert Files.readString(slot).equals(mode.equals("restore") ? "new" : "old") : mode;
        }
    }

    static void grants(Screen a) {
        String uri = "content://provider/game", key = PickedPath.key(uri);
        File path = PickedPath.standIn(AppStorage.root(a), key, "card.nup");
        a.getSharedPreferences("picked", 0).edit().putString(key, uri).apply();
        Game.save(a, List.of(new Game(game.titleId, "Card", path.getPath(), "pack")));
        PickedNup.forget(a, path);
        assert PickedNup.is(a, path) && a.resolver.released.isEmpty();
        Game.save(a, List.of());
        PickedNup.forget(a, path);
        assert !PickedNup.is(a, path) && a.resolver.released.equals(List.of(Uri.parse(uri)));
    }

    public static void main(String[] args) throws Exception {
        Environment.manager = false;
        Screen a = new Screen();
        grants(a);
        Bundle state = new Bundle(), out = new Bundle();
        state.putString("nx_card", "card");
        state.putString("nsp_input", "update.nsp");
        NxConvertUi nx = new NxConvertUi(null);
        AddGames add = new AddGames(null);
        nx.restore(state);
        add.restore(state);
        nx.save(out);
        add.save(out);
        assert "card".equals(out.getString("nx_card")) && "update.nsp".equals(out.getString("nsp_input"));
        Game.save(a, List.of(game));
        Path slot = Folders.userSave(a, game).main.toPath().resolve("slot");
        Files.createDirectories(slot.getParent());
        Files.writeString(slot, "old");
        for (int op : new int[]{CREATE_EXPORT, PICK_IMPORT_ZIP, PICK_IMPORT_DIR}) stale(op);
        a = pick(CREATE_EXPORT);
        a.resolver = new ContentResolver() {
            public InputStream openInputStream(Uri uri) { return new ByteArrayInputStream(output.toByteArray()); }
        };
        deliver(a, CREATE_EXPORT);
        zip = a.resolver.output.toByteArray();
        assert zip.length > 0;
        imports(slot);
    }
}
