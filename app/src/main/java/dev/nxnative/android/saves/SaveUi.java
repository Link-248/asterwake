package dev.nxnative.android.saves;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.library.SaveStore;
import dev.nxnative.android.library.SaveWork;
import dev.nxnative.android.library.SaveZip;
import dev.nxnative.android.library.Users;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * A game's Back up saves / Restore saves… / Import save… (its Manage sheet), over SaveStore. The save folder is the one the game's next start uses for the user
 * games start with (Folders.userSave: the game's save folder (Folders.save: the app's saves/&lt;id&gt;, the old default beside the game until it is copied in, or the picked one)
 * for the first user, else the &lt;save&gt;_user_&lt;uid&gt; folder beside it, Settings › Users). The running-game lock is the game's own save folder's. Each refuses while a game runs (the :game process is
 * alive): the host may be writing the save. While one works, Play waits for it (busy). Nothing here deletes a backup.
 * <ul>
 * <li><b>Back up</b>: to &lt;Switch2&gt;/save-backups/&lt;id&gt;/ on shared storage when the app may write there (All files access), so backups outlive an uninstall.
 *     Otherwise, or when that folder is in app storage (a game copied into the app, a .nup used where it is), the verified backup is made in the app's own
 *     save-backups/&lt;id&gt; and exported as one .zip to a place the user picks (ACTION_CREATE_DOCUMENT), read back and checked (SaveZip).</li>
 * <li><b>Restore</b> lists the backups the app can see: the shared folder's (with All files access) and the app's own; Import save… is offered there too.</li>
 * <li><b>Import</b> takes a .zip (from Back up saves, or a zip of a save folder) or a folder, both through the provider (ContentResolver streams, no /storage path),
 *     unpacked or copied into a staging folder in app storage (zip slip refused), then restored from as a backup is (SaveStore.restore: its manifest checked when
 *     it has one, the current save backed up first, the swap); the staging folder is removed afterwards.</li>
 * </ul>
 */
public final class SaveUi {
    static final int PICK_IMPORT_ZIP = 30, PICK_IMPORT_DIR = 31, CREATE_EXPORT = 32;

    private SaveUi() {}

    /**
     * Whether the game of this save runs now: its process holds the save's lock (GameActivity takes &lt;save&gt;.lock before the save is used and keeps it while the
     * process lives, and the kernel lets it go when the process ends, also after a crash). A :game process left idle, or another game's, does not count
     */
    public static boolean gameRunning(Context c, Game g) {
        File save = Folders.save(c, g);
        return save != null && SaveStore.inUse(save);
    }

    static String stamp() { return new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()); }

    /** Older copies can be filed under the program card, in either location. Leave them in place. */
    static List<SaveStore.Backup> copies(Context c, Game g) {
        List<SaveStore.Backup> copies = new ArrayList<>();
        String owner = g.saveId();
        if (owner == null) return copies;
        for (String id : owner.equals(g.titleId) ? List.of(owner) : List.of(owner, g.titleId)) {
            File shared = Prefs.backupsDir(new File(g.gameDir), id);
            File local = SaveZip.appBackups(AppStorage.root(c), id);
            if (Environment.isExternalStorageManager()) copies.addAll(SaveStore.list(shared));
            if (!SaveStore.same(local, shared)) copies.addAll(SaveStore.list(local));
        }
        copies.sort((x, y) -> y.name.compareTo(x.name));
        return copies;
    }

    /** The Manage sheet's line under Back up saves */
    public static String backupLine(Context c, Game g) {
        if (g.saveId() == null) return Tx.s(R.string.err_cannot_be_read, g.name);
        return SaveWork.exports(c, g) ? Tx.s(R.string.game_as_a_zip_to_a) : Ui.groups() ? "" : Tx.s(R.string.game_backup_to, SaveWork.backups(g).toString());
    }

    private static boolean ready(HomeScreen a, Game g, String what) {
        return ready(a, g, what, null);
    }

    /** A delayed restore must still point to the player and shared save named in the question. */
    private static boolean ready(HomeScreen a, Game g, String what, SaveStore.Target expected) {
        SaveStore.Target current = Folders.userSave(a, g);
        File save = current.base;
        if (save == null) { a.error(Tx.s(R.string.err_cannot_be_read, g.name)); return false; }
        if (expected != null && (!save.equals(expected.base) || !current.main.equals(expected.main))) {
            a.error(Tx.s(R.string.game_not_restored));
            return false;
        }
        if (!CopyPlan.inApp(AppStorage.root(a), save.getPath()) && a.needAccess(null)) return false;   // a save folder on shared storage (picked in Folders)
        if (SaveWork.busy(g.saveId())) { a.error(Tx.s(R.string.err_save_still_working, g.name)); return false; }
        if (SaveStore.inUse(save)) { a.error(Tx.s(R.string.err_game_running_holds_save, g.name, what)); return false; }
        return true;
    }

    /** Runs work off the main thread with a wait dialog; done gets null or the error */
    private static boolean run(HomeScreen a, Game g, String wait, Work work, Done done) {
        if (!SaveWork.take(g.saveId())) return false;
        AlertDialog w = new PadFocus.Builder(a).setMessage(wait).setCancelable(false).show();
        a.saveDialogs.add(w);
        new Thread(() -> {
            String err = null;
            Object r = null;
            try { r = work.run(); } catch (IOException | RuntimeException e) { err = e.getMessage() == null ? e.toString() : e.getMessage(); }
            String fe = err;
            Object fr = r;
            a.runOnUiThread(() -> {
                SaveWork.give(g.saveId());
                a.saveDialogs.remove(w);
                w.dismiss();
                done.done(fr, fe);
            });
        }, "nx-save").start();
        return true;
    }

    interface Work { Object run() throws IOException; }
    interface Done { void done(Object result, String error); }

    private static boolean hasSave(SaveStore.Target save) {
        if (SaveStore.pending(save)) return true;   // backup recovers under the lock before looking at the files
        for (File p : SaveStore.parts(save).values()) { String[] l = p.list(); if (l != null && l.length > 0) return true; }
        return false;
    }

    public static void backup(HomeScreen a, Game g) {
        if (!ready(a, g, Tx.s(R.string.game_back_up))) return;
        SaveStore.Target save = Folders.userSave(a, g);
        if (save.main == null) { a.error(Tx.s(R.string.err_cannot_be_read, g.name)); return; }
        if (!hasSave(save)) { a.error(Tx.s(R.string.err_no_save_yet, g.name)); return; }
        if (SaveWork.exports(a, g)) {   // the picker first: the backup is made when the user has said where its zip goes
            if (!remember(a, g, CREATE_EXPORT)) return;
            Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("application/zip")
                    .putExtra(Intent.EXTRA_TITLE, SaveZip.zipName(g.saveId(), stamp()));
            Toast.makeText(a, Tx.s(R.string.game_pick_where_the_backup_goes), Toast.LENGTH_LONG).show();
            a.startActivityForResult(i, CREATE_EXPORT);
            return;
        }
        File to = SaveWork.backups(g);
        run(a, g, Tx.s(R.string.game_backing_up_save, g.name), () -> SaveStore.backup(save, to, stamp()), (r, err) -> {
            if (a.isFinishing() || a.isDestroyed()) return;
            if (err != null) { Ui.explain(a, Tx.s(R.string.game_no_backup_made), Tx.s(R.string.game_the_save_could_not_be), err + "\nSave: " + save).setPositiveButton(android.R.string.ok, null).show(); return; }
            SaveStore.Backup b = (SaveStore.Backup) r;
            Ui.explain(a, Tx.s(R.string.game_saves_backed_up), Tx.s(R.string.game_backup_summary, b.files, SaveStore.size(b.bytes), b.device ? Tx.s(R.string.game_with_the_device_save) : ""), b.dir.getPath()).setPositiveButton(android.R.string.ok, null).show();
        });
    }

    /** The backup made in app storage, then written as a zip to the picked document, read back and checked */
    private static void exportTo(HomeScreen a, Game g, Uri doc) {
        if (!ready(a, g, Tx.s(R.string.game_back_up))) return;
        SaveStore.Target save = Folders.userSave(a, g);
        if (save.main == null) { a.error(Tx.s(R.string.err_cannot_be_read, g.name)); return; }
        ContentResolver cr = a.getContentResolver();
        run(a, g, Tx.s(R.string.game_backing_up_save, g.name), () -> {
            SaveStore.Backup b = SaveStore.backup(save, SaveWork.appBackups(a, g), stamp());
            try (OutputStream o = cr.openOutputStream(doc, "wt")) {
                if (o == null) throw new IOException("the picked place gave nothing to write to");
                SaveZip.write(b.dir, o);
            }
            String bad;
            try (InputStream in = cr.openInputStream(doc)) {
                if (in == null) throw new IOException("the zip cannot be read back");
                bad = SaveZip.check(in, b.dir);
            }
            if (bad != null) throw new IOException("the zip does not match the backup (" + bad + ")");
            return b;
        }, (r, err) -> {
            if (a.isFinishing() || a.isDestroyed()) return;
            if (err != null) {
                Ui.explain(a, Tx.s(R.string.game_backup_not_exported), Tx.s(R.string.game_the_zip_could_not_be), err + "\nZip: " + doc)
                        .setPositiveButton(android.R.string.ok, null).show();
                return;
            }
            SaveStore.Backup b = (SaveStore.Backup) r;
            Ui.explain(a, Tx.s(R.string.game_saves_backed_up), Tx.s(R.string.game_backup_zip_summary, b.files, SaveStore.size(b.bytes), b.device ? Tx.s(R.string.game_with_the_device_save) : ""), "Zip: " + doc + Tx.s(R.string.game_nin_the_app) + b.dir)
                    .setPositiveButton(android.R.string.ok, null).show();
        });
    }

    /** Restore saves…: the backups the app can see (the shared folder's with All files access, the app's own), newest first, and Import save… */
    public static void restoreList(HomeScreen a, Game g) {
        if (!ready(a, g, "restore")) return;
        List<SaveStore.Backup> l = copies(a, g);
        String[] labels = new String[l.size() + 1];
        for (int i = 0; i < l.size(); i++) {
            SaveStore.Backup b = l.get(i);
            String from = b.source.isEmpty() ? "" : "\n" + Tx.s(R.string.game_backup_from, new File(b.source).getParentFile().getName() + "/" + new File(b.source).getName());
            labels[i] = SaveStore.when(b.name) + "\n" + Tx.s(R.string.game_files_size_device, b.files, SaveStore.size(b.bytes), b.device ? Tx.s(R.string.game_with_the_device_save) : "") + from;
        }
        labels[l.size()] = Tx.s(R.string.game_import_save_a_zip_or);
        new PadFocus.Builder(a).setTitle(l.isEmpty() ? Tx.s(R.string.game_no_backups_of_name, g.name) : Tx.s(R.string.game_restore_save_from, g.name))
                .setItems(labels, (d, w) -> {
                    if (w == l.size()) importPick(a, g);
                    else confirm(a, g, l.get(w).dir, labels[w], null);
                })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** Import save…: a .zip or a folder, through the system picker */
    public static void importPick(HomeScreen a, Game g) {
        if (!ready(a, g, "import")) return;
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_import_save_from, g.name))
                .setItems(new String[] {Tx.s(R.string.game_a_zip_from_back_up), Tx.s(R.string.game_a_save_folder)}, (d, w) -> {
                    if (!remember(a, g, w == 0 ? PICK_IMPORT_ZIP : PICK_IMPORT_DIR)) return;
                    if (w == 0) {
                        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
                        a.startActivityForResult(i, PICK_IMPORT_ZIP);
                    } else {
                        Toast.makeText(a, Tx.s(R.string.game_pick_the_save_folder_the), Toast.LENGTH_LONG).show();
                        a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PICK_IMPORT_DIR);
                    }
                })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private static boolean remember(HomeScreen a, Game g, int request) {
        File main = Folders.userSave(a, g).main;
        if (main == null) { a.error(Tx.s(R.string.err_cannot_be_read, g.name)); return false; }
        Bundle b = new Bundle();
        b.putInt("request", request);
        b.putString("title", g.titleId);
        b.putString("owner", g.saveId());
        b.putString("game", g.gameDir);
        b.putString("pack", g.packDir);
        b.putString("user", Users.defaultUid(a));
        b.putString("save", main.getPath());
        a.pendingSave = b;
        return true;
    }

    /** Consume this pick once, even on cancellation. Use the current card only if the same player and save are still selected. */
    public static boolean documentResult(HomeScreen a, int request, int result, Intent data) {
        if (request != PICK_IMPORT_ZIP && request != PICK_IMPORT_DIR && request != CREATE_EXPORT) return false;
        Bundle b = a.pendingSave;
        a.pendingSave = null;
        if (result != HomeScreen.RESULT_OK) return true;
        Uri doc = data == null ? null : data.getData();
        if (doc != null && b != null && b.getInt("request") == request && Users.defaultUid(a).equals(b.getString("user"))) {
            for (Game g : Game.load(a)) {
                if (!g.titleId.equals(b.getString("title")) || !g.gameDir.equals(b.getString("game")) || !g.packDir.equals(b.getString("pack"))) continue;
                File main = Folders.userSave(a, g).main;
                if (main == null || !g.saveId().equals(b.getString("owner")) || !main.getPath().equals(b.getString("save"))) continue;
                if (request == CREATE_EXPORT) exportTo(a, g, doc);
                else stage(a, g, doc, request == PICK_IMPORT_DIR);
                return true;
            }
        }
        a.error(Tx.s(request == CREATE_EXPORT ? R.string.game_backup_not_exported : R.string.game_not_imported));
        return true;
    }

    /** The picked zip unpacked (or folder copied) into a staging folder in app storage, then restored from (confirm); the staging folder goes afterwards */
    private static void stage(HomeScreen a, Game g, Uri doc, boolean tree) {
        if (!ready(a, g, "import")) return;
        SaveStore.Target target = Folders.userSave(a, g);
        ContentResolver cr = a.getContentResolver();
        File base = new File(AppStorage.root(a), "save-import");
        File[] staged = new File[1];
        run(a, g, Tx.s(R.string.game_reading_the_save), () -> {
            if (Files.isSymbolicLink(base.toPath()) || !base.isDirectory() && !base.mkdirs()) throw new IOException("cannot create " + base);
            File st = staged[0] = Files.createTempDirectory(base.toPath(), stamp() + "-").toFile();
            try {
                if (tree) copyTree(cr, doc, new File(st, name(cr, DocumentsContract.buildDocumentUriUsingTree(doc, DocumentsContract.getTreeDocumentId(doc)), "save")));
                else try (InputStream in = cr.openInputStream(doc)) {
                    if (in == null) throw new IOException("the zip cannot be opened");
                    SaveZip.unpack(in, st);
                }
                return SaveZip.importRoot(st, g.saveId());
            } catch (SaveStore.EmptySave e) { return null; }
            catch (SaveZip.ImportError e) { return e; }
        }, (r, err) -> {
            File st = staged[0];
            if (a.isFinishing() || a.isDestroyed()) { discard(st); return; }
            if (r == null || r instanceof SaveZip.ImportError) {
                discard(st);
                String why = r instanceof SaveZip.ImportError ? ((SaveZip.ImportError) r).getMessage()
                        : err == null ? Tx.s(R.string.game_no_save_files) : tree ? Tx.s(R.string.game_folder_not_a_save) : Tx.s(R.string.game_zip_not_a_save);
                Ui.explain(a, Tx.s(R.string.game_not_imported), why, err == null ? doc.toString() : err + "\n" + doc).setPositiveButton(android.R.string.ok, null).show();
                return;
            }
            if (!ready(a, g, "import", target)) { discard(st); return; }
            confirm(a, g, (File) r, tree ? Tx.s(R.string.game_the_picked_folder) : Tx.s(R.string.game_the_picked_zip), st);
        });
    }

    /** Only the directory created by this import, including any unselected titles. */
    private static void discard(File stage) {
        if (stage != null) new Thread(() -> SaveStore.deleteTree(stage), "nx-save-cleanup").start();
    }

    private static String name(ContentResolver cr, Uri u, String or) {
        try (Cursor c = cr.query(u, new String[] {DocumentsContract.Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            String n = c != null && c.moveToFirst() ? CopyPlan.safeName(c.getString(0)) : null;
            return n != null ? n : or;
        } catch (RuntimeException e) {
            return or;
        }
    }

    /** A picked folder's files copied through the provider into to (names checked: a name with a path separator is refused); at most SaveZip's limits */
    private static void copyTree(ContentResolver cr, Uri tree, File to) throws IOException {
        long[] left = {SaveZip.MAX_FILES, SaveZip.MAX_BYTES};
        copyTree(cr, tree, DocumentsContract.getTreeDocumentId(tree), to, left);
    }

    private static void copyTree(ContentResolver cr, Uri tree, String doc, File to, long[] left) throws IOException {
        if (!to.isDirectory() && !to.mkdirs()) throw new IOException("cannot make " + to);
        String[] cols = {DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_SIZE};
        try (Cursor c = cr.query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, doc), cols, null, null, null)) {
            if (c == null) throw new IOException("cannot list " + to.getName());
            int size = c.getColumnIndex(DocumentsContract.Document.COLUMN_SIZE);
            byte[] buf = new byte[1 << 16];
            while (c.moveToNext()) {
                String n = CopyPlan.safeName(c.getString(1));
                if (n == null) throw new IOException("a file in " + to.getName() + " has a name the app cannot use: " + c.getString(1));
                File f = new File(to, n);
                if (f.exists()) throw new IOException("duplicate name in " + to + ": " + n);
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))) { copyTree(cr, tree, c.getString(0), f, left); continue; }
                if (--left[0] < 0) throw new IOException("the folder has more than " + SaveZip.MAX_FILES + " files: it is not a save");
                try (InputStream in = cr.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0))); OutputStream o = new FileOutputStream(f)) {
                    if (in == null) throw new IOException("cannot open " + n);
                    long start = left[1];
                    for (int k; (k = in.read(buf)) >= 0; ) {
                        if (k == 0) throw new IOException("incomplete file " + n);
                        if ((left[1] -= k) < 0) throw new IOException("the folder holds more than " + (SaveZip.MAX_BYTES >> 30) + Tx.s(R.string.game_gib_it_is_not_a));
                        o.write(buf, 0, k);
                    }
                    if (size >= 0 && !c.isNull(size) && c.getLong(size) >= 0 && start - left[1] != c.getLong(size)) throw new IOException("incomplete file " + n);
                }
            }
            if (c.getExtras().getBoolean(DocumentsContract.EXTRA_LOADING) || c.getExtras().getString(DocumentsContract.EXTRA_ERROR) != null)
                throw new IOException("incomplete folder " + to);
        }
    }

    private static void confirm(HomeScreen a, Game g, File from, String what, File stage) {
        SaveStore.Target save = Folders.userSave(a, g);
        if (save.main == null) { discard(stage); a.error(Tx.s(R.string.err_cannot_be_read, g.name)); return; }
        String why = SaveStore.refuseSource(from, save);
        if (why != null) { discard(stage); a.error(Tx.s(R.string.err_not_restored, why)); return; }
        String st = stamp();
        File to = SaveWork.target(a, g);
        // Dismiss also follows the positive button. Only one path can take the staged files.
        boolean[] answered = {false};
        AlertDialog dialog = Ui.confirmDanger(a, Tx.s(R.string.game_restore_save_question, g.name), Tx.s(R.string.game_restore_save_message, what, save.toString(), new File(to, st + SaveStore.BEFORE_RESTORE).toString()),
                Tx.s(R.string.game_restore), () -> {
                    if (answered[0] || a.isFinishing() || a.isDestroyed()) return;
                    answered[0] = true;
                    if (!ready(a, g, "restore", save) || !restore(a, g, from, save, to, st, stage)) discard(stage);
                });
        a.saveDialogs.add(dialog);
        dialog.setOnDismissListener(d -> {
            a.saveDialogs.remove(dialog);
            if (!answered[0]) {
                answered[0] = true;
                discard(stage);
            }
        });
    }

    private static boolean restore(HomeScreen a, Game g, File from, SaveStore.Target save, File to, String st, File stage) {
        return run(a, g, Tx.s(R.string.game_restoring_save, g.name), () -> {
            try { return SaveStore.restore(from, save, to, st); }
            finally { if (stage != null) SaveStore.deleteTree(stage); }
        }, (r, err) -> {
            if (a.isFinishing() || a.isDestroyed()) return;
            if (err != null) {
                boolean unverified = err.startsWith(SaveStore.UNVERIFIED);
                Ui.explain(a, Tx.s(unverified ? R.string.game_error : R.string.game_not_restored),
                        unverified ? err : SaveStore.pending(save) ? Tx.s(R.string.game_save_as_it_was_but_swap) : Tx.s(R.string.game_save_as_it_was),
                        (unverified ? "" : err + "\n") + Tx.s(R.string.home_the_save_at, save)).setPositiveButton(android.R.string.ok, null).show();
                return;
            }
            SaveStore.Restored x = (SaveStore.Restored) r;
            Toast.makeText(a, Tx.s(R.string.game_restored_files, x.now.files, SaveStore.size(x.now.bytes), x.parts.contains(SaveStore.DEVICE) ? Tx.s(R.string.game_with_the_device_save) : "")
                    + (x.before != null ? Tx.s(R.string.game_the_old_save_is_in, x.before.dir.toString()) : ""),
                    Toast.LENGTH_LONG).show();
        });
    }
}
