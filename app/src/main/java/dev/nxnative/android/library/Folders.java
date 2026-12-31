package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Logs;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;
import android.content.Context;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.util.List;

/**
 * Folders… of one game (its Manage sheet, or Settings › Folders, which asks which game when there are several): the game folder, the pack folder (pack.tsv and
 * shaders/) and the save folder, each picked with the system folder picker and kept per title ID in the app's preferences (Prefs.folder), so an APK update keeps them
 * and the user never has to pick or pack again. Unset = the defaults: the best pack PackFind finds (the app's storage, packs/<id>, AppStorage, first, then
 * beside the game, then <id>-work/<any name> in the game's folder and up to three folders above it); the save in the app's storage (saves/<id>), into which an older version's save beside the game
 * (<Switch2 root>/saves(-test)/<id>) is copied at the game's next start (SaveMigrate; until then that folder is the save). A picked save folder is given to the
 * host as it is (GameActivity.saveDir); when it is empty and the current one has a save, the user is asked before anything is copied, and nothing is ever deleted
 * or moved.
 */
public final class Folders {
    static final int PICK_PACK = 20, PICK_SAVE = 21;

    /** The game whose folders the dialog shows: the pickers' results (activityResult) are for it */
    private static Game current;

    private Folders() {}

    /** The pack folder the user picked for a title (null: none). The older single-game key "pack" still counts for the title whose pack it holds */
    public static String pickedPack(Context a, String id) {
        String p = Prefs.folder(a, "pack_" + id);
        if (p != null) return p;
        String old = Prefs.folder(a, "pack");
        try {
            if (old != null && Pack.read(new File(old)).titleId.equals(id)) return old;
        } catch (IOException e) {
            // no longer a pack
        }
        return null;
    }

    public static void pickedPack(Context a, String id, String path) { Prefs.folder(a, "pack_" + id, path); }

    /**
     * The pack folder for a game folder: the best pack PackFind finds (the picked folder, the app's packs/&lt;id&gt;, beside and inside the game, then &lt;id&gt;-work/&lt;any&gt;
     * in the game's folder and its ancestors) that plays now or after the automatic shader update; else, as before, the picked one when it is a pack of this title,
     * else the app's, else Pack.find's (Prepare then redoes what does not fit there). null when there is no pack of this title at all. Reads pack.tsv files and the
     * game's module headers: call it off the main thread
     */
    public static File packFor(Context a, File game, String id) {
        String p = pickedPack(a, id);
        File picked = p != null && CopyPlan.otherApp(p, BuildConfig.APPLICATION_ID) == null && isPackOf(new File(p), id) ? new File(p) : null;   // a picked folder that lost its pack is not looked at
        PackFind.Found f = find(a, picked, game, id);
        if (f != null) return f.dir;
        return picked != null && Profile.dumpKey(game, id) == null ? picked : oldDefault(a, game, id);
    }

    /**
     * A card whose remembered pack folder is gone (GameFile.packFix): the pack the usual search finds instead (app storage first), else the app's packs/&lt;id&gt;; a
     * picked pack folder that is gone is forgotten. One in another app's storage counts as gone once this app has its own (GameFile.packStays: an update of Dev 831 and earlier
     * could write there and name it in the list; Job.notAnotherApps). The list entry is updated; returns the card as it is now. Reads packs: off the main thread
     */
    public static Game repack(Context a, Game g) {
        File pd = new File(g.packDir);
        String other = CopyPlan.otherApp(g.packDir, BuildConfig.APPLICATION_ID);
        boolean own = other != null && isPackOf(AppStorage.pack(a, new File(g.gameDir), g.titleId), g.titleId);
        if (GameFile.packStays(new File(pd, "pack.tsv").isFile(), other, own) || !own && !android.os.Environment.isExternalStorageManager() && !CopyPlan.inApp(AppStorage.root(a), g.packDir)) return g;   // there, or not to be told without access
        String picked = Prefs.folder(a, "pack_" + g.titleId);
        if (picked != null && !new File(picked).exists() && !AppStorage.away(a, new File(picked))) pickedPack(a, g.titleId, null);   // a picked pack folder that is gone: the search below takes over
        File found = packFor(a, new File(g.gameDir), g.titleId);
        String fix = GameFile.packFix(g.packDir, false, found != null && isPackOf(found, g.titleId) ? found.getPath() : null, AppStorage.pack(a, new File(g.gameDir), g.titleId).getPath());
        if (fix == null) return g;
        Logs.i("nxnative", g.titleId + ": the pack folder " + g.packDir + (own ? " is another app's (" + other + ")" : " is gone") + "; using " + fix);
        Game n = new Game(g.titleId, g.name, g.gameDir, fix, g.used);
        if (!own && AppStorage.away(a, pd)) return n;   // its card is out: the list keeps the place, so the pack is the game's again when the card is back
        synchronized (Game.class) {
            List<Game> list = Game.load(a);
            int i = GameFile.index(list, g.gameDir);
            if (i >= 0 && list.get(i).packDir.equals(g.packDir)) { list.set(i, new Game(g.titleId, g.name, g.gameDir, fix, list.get(i).used)); Game.save(a, list); }
        }
        return n;
    }

    /** A picked save folder that is gone (GameFile.saveGone), else null */
    public static File goneSave(Context a, Game g) {
        String id = g.currentSaveId();
        if (id == null) return null;
        String s = Prefs.folder(a, "save_" + id);
        boolean readable = android.os.Environment.isExternalStorageManager() || (s != null && CopyPlan.inApp(AppStorage.root(a), s));
        return GameFile.saveGone(s, s != null && new File(s).isDirectory(), readable) ? new File(s) : null;
    }

    /** The picked save folder that is gone: the app's own save from now on (the picked one is forgotten), or the folder picker */
    public static void saveGoneDialog(HomeScreen a, Game g, File gone) {
        Ui.explain(a, Tx.s(R.string.prepare_save_folder_gone), GameFile.saveGoneText(gone.getName()), gone.getPath())
                .setPositiveButton(Tx.s(R.string.prepare_use_the_app_s_save), (x, w) -> { if (gone.equals(goneSave(a, g))) Prefs.folder(a, "save_" + g.saveId(), null); a.refresh(); })
                .setNeutralButton(Tx.s(R.string.prepare_pick_the_folder), (x, w) -> { current = g; a.pickFolder(PICK_SAVE, Tx.s(R.string.prepare_pick_folder_for_save, g.name)); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** The default pack folder (the Folders "Default" button): packFor without the picked folder */
    static File defaultPack(Context a, File game, String id) {
        PackFind.Found f = find(a, null, game, id);
        return f != null ? f.dir : oldDefault(a, game, id);
    }

    /** PackFind over this game's candidates, with PackCheck.blocking as the judge of the code */
    public static PackFind.Found find(Context a, File picked, File game, String id) {
        List<File> c = PackFind.candidates(picked, AppStorage.pack(a, game, id), game, id, PackFind.volumeRoot(game));
        return PackFind.best(c, id, p -> PackCheck.blocking(a, p, game), Profile.dumpKey(game, id) == null && ShaderLibs.layerCovers(id, Prefs.layerEnv(a, id)));   // (a game the shader layer covers plays with no library of this version)
    }

    /** The app's packs/&lt;id&gt; when it holds this title's pack, else the older places beside the game (Pack.find) */
    private static File oldDefault(Context a, File game, String id) {
        File app = AppStorage.pack(a, game, id);
        return isPackOf(app, id) ? app : Profile.dumpKey(game, id) == null ? Pack.find(game, id) : null;
    }

    private static boolean isPackOf(File dir, String id) {
        try {
            return Pack.read(dir).titleId.equals(id);
        } catch (IOException e) {
            return false;
        }
    }

    /**
     * The next start's DM_SAVE (GameActivity.saveDir). Until an earlier save beside the game or in the private folder is copied, Back up and Restore use it too.
     */
    public static File save(Context a, Game g) {
        String id = g == null ? null : g.currentSaveId();
        if (id == null) return null;
        String s = Prefs.folder(a, "save_" + id);
        if (s != null) return new File(s);
        File app = AppStorage.save(a, id), old = SaveMigrate.source(Prefs.oldSaveDefault(new File(g.gameDir), id), AppStorage.firstSave(a, id), app, Prefs.saveInitialized(a, id));
        return old == null ? app : old;
    }

    /**
     * The save of the user games start with (Settings › Users): save(a, g) for the first user, else the folder beside it the host mounts for that user (DM_SAVE_user_&lt;uid&gt;,
     * Users.saveDir). Back up, Restore and Import also need the game's own folder for its lock and the shared device save.
     */
    public static SaveStore.Target userSave(Context a, Game g) {
        File base = save(a, g);
        return new SaveStore.Target(base, Users.activeSave(a, base));
    }

    /** The default save folder's state in words: in app storage (and copied there from where), or still beside the game until the next start copies it */
    static String saveState(Context a, Game g, File save) {
        File app = AppStorage.save(a, g.saveId());
        if (!SaveStore.same(save, app)) return Tx.s(R.string.prepare_save_default_earlier, app.toString());
        String from = Prefs.migratedFrom(a, g.saveId());
        return Tx.s(from != null ? R.string.prepare_save_default_in_app_copied : R.string.prepare_save_default_in_app, from) + (SaveWork.exports(a, g) ? " " + Tx.s(R.string.prepare_backup_makes_zip)
                : " " + Tx.s(R.string.prepare_backup_puts_copies, SaveWork.backups(g).toString()));
    }

    /** Settings › Folders: the only game's folders, else the user picks the game first */
    public static void dialog(HomeScreen a) {
        List<Game> list = Game.load(a);
        if (list.isEmpty()) { a.error(Tx.s(R.string.prepare_no_games_yet_add_game)); return; }
        if (list.size() == 1) { dialog(a, list.get(0)); return; }
        String[] names = new String[list.size()];
        for (int i = 0; i < names.length; i++) names[i] = list.get(i).name + "  (" + list.get(i).titleId + ")";
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_folders_of_which_game)).setItems(names, (d, w) -> dialog(a, list.get(w))).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    public static void dialog(HomeScreen a, Game g) {
        current = g;
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        AlertDialog[] d = new AlertDialog[1];

        String pack = pickedPack(a, g.titleId);
        String lp = Pack.libraryProblem(new File(g.packDir), g.titleId);
        String packState = "\n" + (lp == null ? "Shader library " + BuildConfig.NX_DMSH_VK_CHAIN + ": present." : lp
                + (Pack.shadersOnDemand(new File(g.packDir), g.titleId, Prefs.layerEnv(a, g.titleId)) ? " The game plays anyway and builds its shaders as you play." : ""));
        File save = save(a, g);

        row(a, box, Nup.isNup(new File(g.gameDir)) ? "Game (.nup file)" : "Game folder", g.gameDir, Tx.s(R.string.prepare_pick), v -> { d[0].dismiss(); a.addGame(); }, null, null);
        boolean inApp = SaveStore.inside(new File(g.packDir), AppStorage.packs(a));
        row(a, box, Tx.s(R.string.prepare_pack_and_shader_folder_pack), g.packDir + (pack != null ? Tx.s(R.string.prepare_picked_paren) : inApp ? Tx.s(R.string.prepare_default_in_app_paren) : Tx.s(R.string.prepare_default_beside_game_paren)) + packState,
                Tx.s(R.string.prepare_pick), v -> { d[0].dismiss(); a.pickFolder(PICK_PACK, Tx.s(R.string.common_pick_the_pack_folder_the)); },
                pack == null ? null : Tx.s(R.string.home_default), v -> {
                    d[0].dismiss();
                    pickedPack(a, g.titleId, null);
                    if (pack.equals(Prefs.folder(a, "pack"))) Prefs.folder(a, "pack", null);   // the older single-game key, when it was this game's
                    File f = defaultPack(a, new File(g.gameDir), g.titleId);
                    if (f != null) setPack(a, g.titleId, f);
                    dialog(a, g);
                });
        if (save == null) {
            Ui.add(box, Ui.small(a, Tx.s(R.string.err_cannot_be_read, Tx.s(R.string.prepare_save_folder))), 12);
        } else {
            String saveKey = "save_" + g.saveId();
            boolean savePicked = Prefs.folder(a, saveKey) != null;
            row(a, box, Tx.s(R.string.prepare_save_folder), save.getPath() + (savePicked ? Tx.s(R.string.prepare_picked_paren) : saveState(a, g, save)),
                    Tx.s(R.string.prepare_pick), v -> { d[0].dismiss(); a.pickFolder(PICK_SAVE, Tx.s(R.string.prepare_pick_folder_for_save, g.name)); },
                    savePicked ? Tx.s(R.string.home_default) : null, v -> { d[0].dismiss(); useSave(a, g, null); });
        }
        Ui.add(box, Ui.small(a, Tx.s(R.string.prepare_these_are_kept_when_the)), 16);
        d[0] = Ui.sheet(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_folders), g.name), box).setPositiveButton(Tx.s(R.string.common_done), null).show();
    }

    /** One folder: a soft card with its name, its path (selectable) and its buttons */
    private static void row(HomeScreen a, LinearLayout box, String title, String value, String b1, View.OnClickListener l1, String b2, View.OnClickListener l2) {
        LinearLayout c = Ui.inner(a, R.color.bn_tint);
        c.addView(Ui.text(a, title, 16, R.color.bn_text, 700));
        TextView v = Ui.small(a, value);
        v.setTextIsSelectable(true);
        Ui.add(c, v, 4);
        LinearLayout r = Ui.row(a);
        r.addView(Ui.button(a, b1, Ui.Kind.PRIMARY, l1));
        if (b2 != null) {
            LinearLayout.LayoutParams lp = Ui.wrap();
            lp.setMarginStart(Ui.dp(a, 10));
            r.addView(Ui.button(a, b2, Ui.Kind.QUIET, l2), lp);
        }
        Ui.add(c, r, 10);
        Ui.add(box, c, 12);
    }

    /** Every list entry of this title uses the pack folder from now on */
    public static void setPack(HomeScreen a, String id, File pack) {
        List<Game> list = Game.load(a);
        Profile profile = Pack.profileFor(pack, id);
        Profile title = Profile.of(id);
        if (title != null && title.generated && profile == null) return;
        for (int i = 0; i < list.size(); i++) {
            Game x = list.get(i);
            if (profile != null && profile.generated && !profile.buildKey.equals(Profile.dumpKey(new File(x.gameDir), id))) continue;
            if (x.titleId.equals(id)) list.set(i, new Game(x.titleId, x.name, x.gameDir, pack.getPath()));
        }
        Game.save(a, list);
        a.refresh();
    }

    /** Pick a pack folder for whichever game it holds (Prepare's "Pick another pack folder"), not for the game the dialog showed last */
    public static void pickPack(HomeScreen a) {
        current = null;
        a.pickFolder(PICK_PACK, Tx.s(R.string.common_pick_the_pack_folder_the));
    }

    public static boolean activityResult(HomeScreen a, int request, File dir) {
        if (request == PICK_PACK) { packPicked(a, dir); return true; }
        if (request == PICK_SAVE) { savePicked(a, dir); return true; }
        return false;
    }

    private static void packPicked(HomeScreen a, File dir) {
        Pack p;
        try {
            p = Pack.read(dir);
        } catch (IOException e) {
            a.error(Tx.s(R.string.err_not_a_pack_folder, e.getMessage()));
            return;
        }
        String why = Profile.missing(p.titleId, p.name);
        if (why != null) { a.error(why); return; }
        Game g = current;
        if (g != null && !p.titleId.equals(g.titleId)) { a.error(Tx.s(R.string.err_pack_is_for_other, p.titleId, g.name, g.titleId)); return; }
        pickedPack(a, p.titleId, dir.getPath());
        setPack(a, p.titleId, dir);
        String lp = Pack.libraryProblem(dir, p.titleId);
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_pack_folder_set)).setMessage(dir + "\n\n" + (lp == null ? Tx.s(R.string.prepare_has_this_apps_library, BuildConfig.NX_DMSH_VK_CHAIN)
                        : Pack.shadersOnDemand(dir, p.titleId, Prefs.layerEnv(a, p.titleId)) ? ShaderState.onDemandNote(g == null || Pack.isDump(new File(g.gameDir))) : lp))
                .setPositiveButton(android.R.string.ok, (x, w) -> { if (g != null) dialog(a, g); }).show();
    }

    private static void savePicked(HomeScreen a, File dir) {
        Game g = current;
        if (g == null) return;
        File old = save(a, g);
        if (old == null) { a.error(Tx.s(R.string.err_cannot_be_read, g.name)); return; }
        if (SaveStore.same(old, dir)) { dialog(a, g); return; }
        boolean copy;
        try {
            copy = isEmpty(dir) && hasSave(old);
        } catch (IOException | RuntimeException e) {
            a.error(Tx.s(R.string.err_copy_failed_save_unchanged, e.getMessage()));
            return;
        }
        if (copy) {
            new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_copy_the_save))
                    .setMessage(Tx.s(R.string.prepare_copy_save_question, old.toString(), dir.toString()))
                    .setPositiveButton(Tx.s(R.string.prepare_copy_and_use), (x, w) -> copySave(a, g, () -> {
                        String err = null;
                        try {
                            copyTree(old, dir);
                        } catch (IOException | RuntimeException e) {
                            err = e.getMessage() == null ? e.toString() : e.getMessage();
                        }
                        String fe = err;
                        a.runOnUiThread(() -> {
                            SaveWork.give(g.saveId());
                            if (fe != null) { a.error(Tx.s(R.string.err_copy_failed_save_unchanged, fe)); return; }
                            useSave(a, g, dir);
                        });
                    }))
                    .setNeutralButton(Tx.s(R.string.prepare_use_it_empty), (x, w) -> useSave(a, g, dir))
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            return;
        }
        useSave(a, g, dir);
    }

    private static void useSave(HomeScreen a, Game g, File dir) {
        String id = g.currentSaveId();
        if (id == null) { a.error(Tx.s(R.string.err_cannot_be_read, g.name)); return; }
        Prefs.folder(a, "save_" + id, dir == null ? null : dir.getPath());
        dialog(a, g);
    }

    private static void copySave(HomeScreen a, Game g, Runnable copy) {
        if (g.currentSaveId() == null) { a.error(Tx.s(R.string.err_cannot_be_read, g.name)); return; }
        if (!SaveWork.take(g.saveId())) { a.error(Tx.s(R.string.err_save_still_working, g.name)); return; }
        new Thread(copy, "nx-save-copy").start();
    }

    private static boolean isEmpty(File d) throws IOException {
        String[] l = d.list();
        if (l == null || Files.isSymbolicLink(d.toPath())) throw new IOException("cannot list " + d);
        return l.length == 0;
    }

    private static boolean hasSave(File save) throws IOException {
        boolean any = SaveStore.pending(save);
        for (File p : SaveStore.parts(save).values()) if (!Files.notExists(p.toPath())) any |= !isEmpty(p);
        for (File u : SaveStore.users(save)) any |= SaveStore.pending(u) || !isEmpty(u);
        return any;
    }

    /** The same checked copy as at startup. Here the player owns the surrounding folder too. */
    private static void copyTree(File from, File to) throws IOException {
        if (!isEmpty(to) || hasSave(to)) throw new IOException("no longer empty: " + to);
        for (File p : SaveStore.parts(from).values()) if (SaveStore.inside(to, p)) throw new IOException("inside the save: " + to);
        for (File u : SaveStore.users(from)) {
            if (SaveStore.inside(to, u)) throw new IOException("inside the save: " + to);
            File target = new File(to.getPath() + u.getName().substring(from.getName().length()));
            if (!Files.notExists(target.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("already exists: " + target);
        }
        File stage = SaveMigrate.staging(to), record = new File(stage.getPath() + SaveStore.MANIFEST);
        for (File f : new File[] {SaveStore.device(to), stage, new File(record.getPath() + ".tmp")})
            if (!Files.notExists(f.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("already exists: " + f);
        // A check that failed before publication leaves the migration's own record for a retry.
        if (!Files.notExists(record.toPath(), LinkOption.NOFOLLOW_LINKS) && (!Files.isRegularFile(record.toPath(), LinkOption.NOFOLLOW_LINKS)
                || !from.getAbsolutePath().equals(SaveStore.readManifest(record).source))) throw new IOException("already exists: " + record);
        SaveMigrate.Result r = SaveMigrate.migrate(from, to);
        if (r.state != SaveMigrate.State.COPIED) throw new IOException(r.message != null ? r.message : "cannot copy " + from + " to " + to);
        try (SaveStore.Lock lock = SaveStore.lock(to)) { SaveMigrate.finish(to, path -> {}); }
    }
}
