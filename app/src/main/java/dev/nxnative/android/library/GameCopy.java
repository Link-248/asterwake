package dev.nxnative.android.library;

import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nsp;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.formats.PathUtil;
import dev.nxnative.android.formats.PickedPath;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.view.WindowManager;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Add game › Copy into the app: the dump folder (a Storage Access Framework tree) the user picks, or a .nup the app cannot use where it is (a provider that only
 * streams it: PickedNup.Streamed; a .nup on the phone's storage is used in place, PickedNup), is copied into app storage
 * (&lt;app storage&gt;/games/&lt;its name&gt;, CopyPlan), which the app, the packer and the host read by plain paths without All files access. The permission on the
 * picked folder or file is kept (takePersistableUriPermission), so it shows in the system's list of the app's folder access and a later copy can read it again.
 * <p>
 * The cost: the copy takes the dump's size a second time (the original can then be deleted), and Android deletes app storage with the app unless the user keeps
 * its data on uninstall (hasFragileUserData). The copy is written as &lt;name&gt;.part and renamed when complete; a copy the end of the
 * app cut off goes on where it stopped when Home opens again (resume). If its provider is unavailable, pick the original again.
 * Remove from list deletes a copy on request (MainActivity.confirmRemove). All files access stays the way to read a dump in place.
 */
public final class GameCopy {
    private GameCopy() {}

    static final int PICK_TREE = 50;
    private static volatile boolean running;

    /** Whether a copy is being written (Settings › Storage waits for it) */
    public static boolean running() { return running; }

    /** The folder picker for a dump to copy, opened in the folder that holds near (a file of the dump that Add game's file picker was given) */
    public static void pickTree(HomeScreen a, Uri near) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, near);
        a.startActivityForResult(i, PICK_TREE);
    }

    /** A .nup the app cannot use where it is (a provider that only streams it: PickedNup.Streamed) copied into the app, on the picker's grant */
    public static void copyNup(HomeScreen a, Uri u) {
        try { a.getContentResolver().takePersistableUriPermission(u, Intent.FLAG_GRANT_READ_URI_PERMISSION); }
        catch (SecurityException e) { /* a provider that grants no lasting access: this copy runs on the picker's grant, and cannot go on after a restart */ }
        start(a, u, false);
    }

    private static final int MAX_TRIES = 3;   // starts in a row that got no further
    private static final long FURTHER = 256L << 20;
    private static boolean here;   // a copy ran in this process

    /** A new Home can still be waiting for its retry when the old Home finishes the copy. */
    static File waitingForHome(Context c) {
        SharedPreferences s = state(c);
        String done = s.getString("done", null);
        if (done == null || !s.contains("uri")) return null;
        File dest = new File(done);
        return CopyPlan.games(AppStorage.root(c)).equals(dest.getParentFile()) ? dest : null;
    }

    /** The copy that is not on the list yet: its source, how far it came, and the finished copy that no Home took */
    private static SharedPreferences state(Context c) { return Prefs.open(c, "game_copy"); }

    static File unfinished(Context c) {
        SharedPreferences s = state(c);
        if (!s.contains("uri") || !s.contains("what") || s.contains("done")) return null;
        File part = CopyPlan.recordedPart(CopyPlan.games(AppStorage.root(c)), s.getString("part", null));
        // A file in place of the recorded directory, or vice versa, belongs to someone else.
        if (part != null && part.exists() && !(s.getBoolean("tree", false) ? part.isDirectory() : part.isFile())) return null;
        return part;
    }

    // A stale record never takes a game that was added since, one of its files, or a picked save.
    private static File usable(Context c, File part) {
        if (part == null || !part.exists()) return null;
        List<Game> games = Game.load(c);
        StorageScan.Roots r = AppStorage.roots(c, games);
        return StorageScan.refuse(r, part) == null && !StorageScan.copyInUse(r, part) ? part : null;
    }

    private static int boots(Context c) { return Settings.Global.getInt(c.getContentResolver(), Settings.Global.BOOT_COUNT, -1); }

    /** A completed Storage cleanup must also retire the record, even if a file with that name appears later. */
    public static void forgetRemoved(Context c, File part) {
        if (!running && part != null && part.equals(unfinished(c)) && Files.notExists(part.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS))
            state(c).edit().clear().commit();
    }

    private static void reportFailure(HomeScreen a, SharedPreferences s, String why) {
        if (s.getBoolean("pick", false)) {
            s.edit().remove("failed").commit();   // report once, keep the interrupted copy
            String name = new File(s.getString("part", "")).getName().replaceFirst("\\.part$", "");
            a.error(Tx.s(R.string.prepare_paused_name, name) + "\n" + Tx.s(R.string.home_add_game) + " › " + Tx.s(R.string.home_pick_it_again));
        } else {
            s.edit().clear().commit();
            a.error(Tx.s(R.string.err_not_copied, why));
        }
    }

    /** Goes on with a copy that the end of the app cut off, and lists one that was finished while no Home was there */
    public static void resume(HomeScreen a) {
        SharedPreferences s = state(a);
        String uri = s.getString("uri", null), failed = s.getString("failed", null);
        if (failed != null && !running) {   // while no Home was there to say it
            reportFailure(a, s, failed);
            return;
        }
        if (uri == null) return;
        if (running) {
            a.getWindow().getDecorView().postDelayed(() -> { if (!a.isDestroyed()) resume(a); }, 1000);
            return;
        }
        if (s.getBoolean("pick", false)) return;   // wait for the picker, without spending retries on each Home
        String done = s.getString("done", null);
        if (done != null) {
            File games = CopyPlan.games(AppStorage.root(a)), dest = new File(done);
            if (games.equals(dest.getParentFile())) {
                File part = usable(a, CopyPlan.recordedPart(games, s.getString("part", null)));
                if (!dest.exists() && part != null) {
                    try { Files.move(part.toPath(), dest.toPath()); } catch (IOException e) { a.error(Tx.s(R.string.err_not_copied, e.getMessage())); }
                }
                if (dest.exists()) a.copied(dest);
            }
            s.edit().clear().commit();
            return;
        }
        int tries = s.getInt("tries", 0) + (here ? 0 : 1);
        if (tries > MAX_TRIES) {
            String part = s.getString("part", null);
            File cut = usable(a, unfinished(a));
            if (cut != null) deleteTree(cut);
            s.edit().clear().commit();
            a.error(Tx.s(R.string.home_import_keeps_stopping, part == null ? Tx.s(R.string.prepare_copy_into_the_app) : new File(part).getName().replaceFirst("\\.part$", "")));
            return;
        }
        s.edit().putInt("tries", tries).commit();
        start(a, Uri.parse(uri), s.getBoolean("tree", false));
    }

    /** MainActivity.onActivityResult: true when the request was one of these */
    public static boolean activityResult(HomeScreen a, int request, Intent data) {
        if (request != PICK_TREE) return false;
        Uri u = data.getData();
        try {
            a.getContentResolver().takePersistableUriPermission(u, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (SecurityException e) { /* a provider that grants no lasting access: the copy below still runs on this grant */ }
        start(a, u, true);
        return true;
    }

    private static final class Item { final Uri uri; final String rel; final long size, changed; Item(Uri u, String r, long s, long c) { uri = u; rel = r; size = s; changed = c; } }

    private static void start(HomeScreen a, Uri u, boolean tree) {
        if (running) { a.error(Tx.s(R.string.prepare_a_copy_is_already_running)); return; }
        ContentResolver cr = a.getContentResolver();
        File games = CopyPlan.games(AppStorage.root(a));
        TextView t = Ui.small(a, Tx.s(R.string.prepare_reading_the_list_of_files));
        t.setTextSize(15);
        AtomicBoolean cancel = new AtomicBoolean();
        AlertDialog d = Ui.sheet(a, Tx.s(R.string.prepare_copy_into_the_app), t).setNegativeButton(Tx.s(R.string.common_stop), (x, w) -> cancel.set(true)).setCancelable(false).show();
        a.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        running = here = true;
        SharedPreferences state = state(a);
        boolean goOn = u.toString().equals(state.getString("uri", null)) && tree == state.getBoolean("tree", false);
        boolean sure = goOn && boots(a) >= 0 && state.getInt("boots", -2) == boots(a);
        if (!goOn) state.edit().clear().putString("uri", u.toString()).putBoolean("tree", tree).commit();
        state.edit().remove("pick").remove("failed").putInt("boots", sure ? boots(a) : -2).commit();   // not sure stays so until all that was there has been compared
        new Thread(() -> {
            String err = null; File done = null, partF = null;
            boolean reading = true;
            try {
                List<Item> items = new ArrayList<>();
                String name;
                if (tree) {
                    String root = DocumentsContract.getTreeDocumentId(u);
                    name = CopyPlan.safeName(displayName(cr, DocumentsContract.buildDocumentUriUsingTree(u, root)));
                    if (name == null) throw new IOException("the folder has no name the app can use");
                    list(cr, u, root, "", items, cancel);
                    if (items.isEmpty()) throw new IOException(Tx.s(R.string.err_no_game_in_folder, name));
                } else {
                    name = CopyPlan.safeName(displayName(cr, u));
                    if (name == null) throw new IOException("the file has no name the app can use");
                    if (Nup.extOf(name) == null && !PickedPath.importArchive(name))
                        throw new IOException(Tx.s(R.string.home_pick_dump_archive));
                    items.add(new Item(u, "", size(cr, u), changed(cr, u)));
                }
                reading = false;
                StringBuilder all0 = new StringBuilder();
                java.util.Set<String> names = new java.util.HashSet<>();
                for (Item i : items) {
                    if (!names.add(i.rel)) throw new IOException("two files are named " + i.rel);
                    all0.append(i.rel).append('/').append(i.size).append('/').append(i.changed).append('\n');
                }
                String what = Nsp.hex(Nup.sha256().digest(all0.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8)), 0);
                File dest = new File(games, name);
                if (dest.exists() || Game.load(a).stream().anyMatch(g -> GameList.canon(g.gameDir).equals(GameList.canon(dest.getPath()))
                        && NxPlayback.only(a, g.titleId, dest)))
                    throw new IOException("a copy named " + name + " is already in the app (" + dest + Tx.s(R.string.prepare_remove_that_game_with_its));
                long total = 0;
                boolean known = true;
                for (Item i : items) {
                    if (i.size <= 0) known = false;
                    else total = Math.addExact(total, i.size);
                }
                if (Files.isSymbolicLink(games.toPath()) || !games.isDirectory() && !games.mkdirs()) throw new IOException("cannot make " + games);
                File previous = goOn ? usable(a, unfinished(a)) : null;
                boolean same = previous != null && what.equals(state.getString("what", null));
                File part;
                if (same) part = previous;
                else {
                    if (previous != null) deleteTree(previous);   // the original changed since the recorded copy
                    part = CopyPlan.partOf(dest);
                    if (tree) Files.createDirectory(part.toPath()); else Files.createFile(part.toPath());
                    if (!state.edit().putInt("boots", boots(a)).putString("what", what).putString("part", part.getPath()).remove("best").commit())
                        throw new IOException("cannot record the copy " + part);
                }
                partF = part;
                long there = 0;
                for (Item i : items) if (i.size > 0) {
                    if (cancel.get()) throw new IOException("stopped");
                    long have = (tree ? new File(part, i.rel) : part).length();
                    if (have <= i.size) there += have;
                }
                String fit = CopyPlan.fits(Math.max(0, total - there), games.getUsableSpace());
                if (fit != null) throw new IOException(fit);
                long all = known ? total : 0; long[] copied = {0}, shown = {0};
                CopyPlan plan = new CopyPlan();
                for (Item i : items) {
                    File out = tree ? new File(part, i.rel) : part;
                    File parent = out.getParentFile();
                    if (same && tree) for (File p = parent; !part.equals(p); p = p.getParentFile())
                        if (Files.isSymbolicLink(p.toPath())) throw new IOException("cannot copy through a link: " + p);
                    if (parent != null && !parent.isDirectory() && !parent.mkdirs()) throw new IOException("cannot make " + parent);
                    long wrote = plan.copy(() -> cr.openInputStream(i.uri), out, i.size, !same || sure, a.heldForPlay(cancel::get), n -> {
                        copied[0] += n;
                        if (copied[0] >= state.getLong("best", 0) + FURTHER) state.edit().putLong("best", copied[0]).remove("tries").apply();
                        if (copied[0] - shown[0] <= (64L << 20)) return;
                        shown[0] = copied[0];
                        String s = progress(name, copied[0], all, i.rel);
                        a.runOnUiThread(() -> t.setText(s));
                    });
                    String cut = CopyPlan.shortBy(i.size, wrote, i.rel.isEmpty() ? name : i.rel);   // a stream that ended early is not a copy
                    if (cut != null) throw new IOException(cut);
                }
                if (cancel.get()) throw new IOException("stopped");
                state.edit().putString("done", dest.getPath()).commit();
                Files.move(part.toPath(), dest.toPath());
                done = dest;
                String from = tree && known ? PathUtil.treeToPath(u) : null;   // (a single file is only copied from a place that streams it: it takes no room on the device)
                if (from != null) Originals.copied(dest, new File(from), total);
                Prefs.of(a).edit().putString("copied_from_" + dest.getName(), u.toString()).commit();   // where the copy came from (a later copy can read it again)
            } catch (IOException | RuntimeException e) {
                err = e.getMessage() != null ? e.getMessage() : Tx.s(R.string.home_cannot_use_this_file);
                File previous = reading && goOn ? usable(a, unfinished(a)) : null;
                if (previous != null && !cancel.get()) {
                    // The card or its grant can disappear. Even on the same boot, compare every byte before using it again.
                    state.edit().putBoolean("pick", true).putInt("boots", -2).remove("best").remove("tries").putString("failed", err).commit();
                } else {
                    if (previous != null) deleteTree(previous);   // Stop during the first lookup
                    if (partF != null && partF.equals(unfinished(a))) deleteTree(partF);
                    state.edit().clear().putString("failed", err).commit();
                }
            }
            File game = done; String why = err;
            a.runOnUiThread(() -> {
                a.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                running = false;   // here, so that no other Home takes the same copy meanwhile
                if (a.isDestroyed()) return;   // the next Home lists it (resume)
                d.dismiss();
                if (game != null) { state.edit().clear().commit(); a.copied(game); }
                else reportFailure(a, state, why);
            });
        }, "game-copy").start();
    }

    private static String progress(String name, long copied, long total, String rel) {
        if (total <= 0 || copied > total) return Tx.s(R.string.prepare_copy_into_the_app) + "\n" + name + " · " + CopyPlan.gib(copied) + " GiB\n" + rel;
        int pct = (int) (copied * 100.0 / total);
        return Tx.s(R.string.prepare_copying_progress, name, CopyPlan.gib(copied), CopyPlan.gib(total), pct, rel);
    }

    /** The tree's files below doc, with their paths relative to the tree's root */
    private static void list(ContentResolver cr, Uri tree, String doc, String rel, List<Item> out, AtomicBoolean cancel) throws IOException {
        Uri kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, doc);
        String[] cols = {DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
                DocumentsContract.Document.COLUMN_SIZE, DocumentsContract.Document.COLUMN_LAST_MODIFIED};
        try (Cursor c = cr.query(kids, cols, null, null, null)) {
            if (c == null) throw new IOException("cannot list " + (rel.isEmpty() ? "the folder" : rel));
            while (c.moveToNext()) {
                if (cancel.get()) throw new IOException("stopped");
                String id = c.getString(0), n = CopyPlan.safeName(c.getString(1)), mime = c.getString(2);
                if (n == null) throw new IOException("a file in " + (rel.isEmpty() ? "the folder" : rel) + Tx.s(R.string.prepare_has_a_name_the_app) + c.getString(1));
                String r = rel.isEmpty() ? n : rel + "/" + n;
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime)) list(cr, tree, id, r, out, cancel);
                else out.add(new Item(DocumentsContract.buildDocumentUriUsingTree(tree, id), r, c.isNull(3) ? 0 : c.getLong(3), c.isNull(4) ? 0 : c.getLong(4)));
            }
        }
    }

    private static String displayName(ContentResolver cr, Uri u) {
        try (Cursor c = cr.query(u, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            return c != null && c.moveToFirst() ? c.getString(0) : null;
        }
    }

    private static long size(ContentResolver cr, Uri u) {
        try (Cursor c = cr.query(u, new String[] {OpenableColumns.SIZE}, null, null, null)) {
            return c != null && c.moveToFirst() && !c.isNull(0) ? c.getLong(0) : 0;
        }
    }

    /** When a picked file was last changed, 0 when its provider does not say */
    private static long changed(ContentResolver cr, Uri u) {
        try (Cursor c = cr.query(u, null, null, null, null)) {
            int i = c != null && c.moveToFirst() ? c.getColumnIndex(DocumentsContract.Document.COLUMN_LAST_MODIFIED) : -1;
            return i < 0 || c.isNull(i) ? 0 : c.getLong(i);
        }
    }

    /** Deletes a copy (or a cut one) inside app storage's games folder; anything else is left alone */
    public static boolean deleteCopy(android.content.Context c, File f) {
        return deleteCopy(c, f, new StorageScan.Result());
    }

    public static boolean deleteCopy(android.content.Context c, File f, StorageScan.Result res) {
        if (!CopyPlan.isCopy(AppStorage.root(c), f.getPath())) return false;
        if (usable(c, f) == null) return Files.notExists(f.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS);
        try { StorageScan.deleteTree(f.toPath(), res); }
        catch (IOException | SecurityException e) { return false; }
        return !f.exists();
    }

    private static void deleteTree(File f) {
        File[] k = !Files.isSymbolicLink(f.toPath()) && f.isDirectory() ? f.listFiles() : null;
        if (k != null) for (File x : k) deleteTree(x);
        //noinspection ResultOfMethodCallIgnored
        f.delete();
    }
}
