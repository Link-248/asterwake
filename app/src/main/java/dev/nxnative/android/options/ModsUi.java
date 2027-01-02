package dev.nxnative.android.options;

import dev.nxnative.android.library.Pack;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Logs;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.library.ModVariant;
import dev.nxnative.android.prepare.ModBuildService;
import dev.nxnative.android.settings.Mods;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.provider.OpenableColumns;
import android.text.format.Formatter;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;

/**
 * Game settings' Mods row, for every game: a sheet that lists the game's mods (a tap turns one on or off or removes it) and imports a .zip or a folder as a
 * new one. The folders and the checks are Mods.java's; this class is the picker and the dialogs. Only &lt;files&gt;/mods/&lt;title ID&gt;/ is written, never a dump or a save.
 */
public final class ModsUi {
    private ModsUi() {}

    static final int PICK_MOD = 63, PICK_MOD_FOLDER = 65;
    private static Import current;   // Home's main thread owns this slot, even when the activity is made again.

    static File root(Context c, String titleId) { return Mods.root(c.getFilesDir(), titleId); }

    /** The row, into Game settings' Game options */
    public static void row(HomeScreen a, Game g, java.util.function.Consumer<Ui.Setting> add, Runnable again) {
        a.modsRow = new Ui.Setting(a, "🧩", Tx.s(R.string.game_mods), R.string.help_mods, v -> sheet(a, g, again))
                .value(summary(a, g)).badge(Tx.s(R.string.game_experimental)).note(Tx.s(R.string.game_mods_note)).chevron(a);
        if (current != null && current.titleId.equals(g.titleId)) a.modsRow.status(current.progress(a));
        add.accept(a.modsRow);
    }

    private static String summary(HomeScreen a, Game g) {
        File root = root(a, g.titleId);
        int on = Mods.on(root, Prefs.modsOff(a, g.titleId)), all = Mods.list(root).size();
        return all == 0 ? Tx.s(R.string.game_mods_none) : Tx.s(R.string.game_mods_on_of, on, all);
    }

    /** The Mods sheet: one line per mod, then Import */
    static void sheet(HomeScreen a, Game g, Runnable again) {
        File root = root(a, g.titleId);
        Set<String> off = Prefs.modsOff(a, g.titleId);
        List<File> mods = Mods.list(root);
        List<String> items = new ArrayList<>();
        for (File f : mods) items.add(f.getName() + "  ·  " + Tx.s(off.contains(f.getName()) ? R.string.game_off : R.string.game_mods_on));
        items.add(Tx.s(R.string.game_mods_import));
        items.add(Tx.s(R.string.game_mods_import_folder));
        List<File> code = ModVariant.enabled(a, g);
        int build = items.size();
        if (!code.isEmpty()) {
            items.add(Tx.s(R.string.mods_build));
            items.add(Tx.s(R.string.mods_play));
            items.add(Tx.s(R.string.mods_play_normal));
            if (ModBuildService.log(a, g).isFile()) items.add(Tx.s(R.string.common_details));
        }
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_mods_title, g.name)).setItems(items.toArray(new String[0]), (d, w) -> {
            if (w == mods.size() || w == mods.size() + 1) { pick(a, g, w > mods.size()); return; }
            if (w >= build) {
                if (w == build + 2) { a.launch(g); return; }
                if (w == build + 3) { a.error(Logs.tail(ModBuildService.log(a, g), 4096)); return; }
                try {
                    Pack normal = Pack.read(new File(g.packDir));
                    ModVariant variant = new ModVariant(a, g, normal, code);
                    if (w == build) {
                        a.startForegroundService(ModBuildService.intent(a, g, variant));
                        Toast.makeText(a, Tx.s(R.string.prepare_starting), Toast.LENGTH_SHORT).show();
                    } else if (variant.ready()) {
                        a.launch(new Game(g.titleId, g.name, g.gameDir, variant.pack.getPath()));
                    } else a.error(Tx.s(R.string.mods_build_first));
                } catch (IOException | RuntimeException e) { a.error(e.getMessage()); }
                return;
            }
            File f = mods.get(w);
            boolean isOff = off.contains(f.getName());
            new PadFocus.Builder(a).setTitle(f.getName() + " · " + Tx.s(R.string.game_mods_files, Mods.countFiles(f)))
                    .setItems(new String[] {Tx.s(isOff ? R.string.game_mods_turn_on : R.string.game_mods_turn_off), Tx.s(R.string.game_mods_remove)}, (x, k) -> {
                        if (k == 0) { Prefs.modOff(a, g.titleId, f.getName(), !isOff); again.run(); return; }
                        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_mods_remove_q, f.getName())).setMessage(Tx.s(R.string.game_mods_remove_note))
                                .setPositiveButton(Tx.s(R.string.game_mods_remove), (y, z) -> { Mods.remove(root, f.getName()); Prefs.modOff(a, g.titleId, f.getName(), false); again.run(); })
                                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
                    }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        }).setNegativeButton(Tx.s(R.string.common_close), null).show();
    }

    private static void pick(HomeScreen a, Game g, boolean folder) {
        if (a.pendingMod != null) return;
        if (current != null) {
            Toast.makeText(a, Tx.s(R.string.game_mods_title, current.game) + "\n" + current.progress(a), Toast.LENGTH_LONG).show();
            return;
        }
        Bundle b = new Bundle();
        b.putString("title", g.titleId);
        b.putString("game", g.name);
        a.pendingMod = b;
        try {
            if (folder) a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), PICK_MOD_FOLDER);
            else a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), PICK_MOD);
        } catch (RuntimeException e) {
            a.pendingMod = null;
            a.error(Tx.s(R.string.game_mods_refused, String.valueOf(e.getMessage())));
        }
    }

    /** Consume the original game's pick once, including on cancellation. */
    public static boolean documentResult(HomeScreen a, int request, int result, Intent data) {
        if (request != PICK_MOD && request != PICK_MOD_FOLDER) return false;
        Bundle b = a.pendingMod;
        a.pendingMod = null;
        Uri doc = data == null ? null : data.getData();
        if (b == null || result != HomeScreen.RESULT_OK || doc == null || current != null) return true;
        Import job = new Import(b);
        current = job;
        Context app = a.getApplicationContext();
        new Thread(() -> job.read(app, doc, request == PICK_MOD_FOLDER), "mod-import").start();
        a.modTick();
        return true;
    }

    /** Only a resumed Home takes the result. Leave the current page, scroll and controller focus alone. */
    public static boolean tick(HomeScreen a, Game g) {
        Import job = current;
        if (job == null) return false;
        boolean here = g != null && job.titleId.equals(g.titleId) && a.modsRow != null;
        String message = job.message;
        if (message == null) {
            if (here) a.modsRow.status(job.progress(a));
            return true;
        }
        current = null;
        if (here) a.modsRow.status(null).value(summary(a, g));
        else message = Tx.s(R.string.game_mods_title, job.game) + "\n" + message;
        if (here && job.failed) a.error(message);
        else Toast.makeText(a, message, Toast.LENGTH_LONG).show();
        return false;
    }

    private static final class Import {
        final String titleId, game;
        volatile long bytes;
        boolean failed;
        volatile String message;   // written last, once the stream has closed

        Import(Bundle b) { titleId = b.getString("title"); game = b.getString("game"); }

        String progress(Context c) {
            return Tx.s(R.string.home_unpack_progress, Formatter.formatFileSize(c, bytes));
        }

        void read(Context app, Uri doc, boolean folder) {
            try {
                ContentResolver cr = app.getContentResolver();
                Mods.Imported r;
                if (folder) r = Mods.importFolder(Picked.root(cr, doc), root(app, titleId), n -> bytes = n);
                else try (InputStream in = cr.openInputStream(doc)) {
                    if (in == null) throw new IOException("the file cannot be opened");
                    r = Mods.importZip(in, root(app, titleId), name(cr, doc), n -> bytes = n);
                }
                message = Tx.s(Mods.codeMod(r.dir) ? R.string.mods_imported : R.string.game_mods_imported, r.dir.getName(), r.files);
            } catch (IOException | RuntimeException e) {
                failed = true;
                message = Tx.s(R.string.game_mods_refused, String.valueOf(e.getMessage()));
            }
        }
    }

    /** A file or folder below the one picked in Android's file dialog */
    private static final class Picked implements Mods.Entry {
        private static final String[] COLUMNS = {Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE};
        final ContentResolver cr;
        final Uri tree;
        final String id, name;
        final boolean folder;

        Picked(ContentResolver cr, Uri tree, String id, String name, boolean folder) { this.cr = cr; this.tree = tree; this.id = id; this.name = name; this.folder = folder; }

        static Picked root(ContentResolver cr, Uri tree) {
            String id = DocumentsContract.getTreeDocumentId(tree);
            return new Picked(cr, tree, id, ModsUi.name(cr, DocumentsContract.buildDocumentUriUsingTree(tree, id)), true);
        }

        @Override public String name() { return name; }
        @Override public boolean folder() { return folder; }
        @Override public InputStream open() throws IOException { return cr.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, id)); }
        @Override public List<Picked> children() throws IOException {
            List<Picked> out = new ArrayList<>();
            try (Cursor c = cr.query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, id), COLUMNS, null, null, null)) {
                if (c == null) throw new IOException("cannot list " + name);
                while (c.moveToNext()) out.add(new Picked(cr, tree, c.getString(0), c.getString(1), Document.MIME_TYPE_DIR.equals(c.getString(2))));
            }
            return out;
        }
    }

    private static String name(ContentResolver cr, Uri doc) {
        try (Cursor c = cr.query(doc, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getString(0);
        } catch (RuntimeException ignored) { }
        String p = doc.getLastPathSegment();
        return p == null ? "mod" : p;
    }

    /** The overlay folders for a start: the mods that are on, "" when the game has none */
    public static String overlay(Context c, String titleId) {
        return Mods.overlay(root(c, titleId), Prefs.modsOff(c, titleId));
    }
}
