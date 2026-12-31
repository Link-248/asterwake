package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.library.PackCheck;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Logs;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.GameInput;
import dev.nxnative.android.formats.Nsp;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.formats.PathUtil;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.DumpLayout;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameCopy;
import dev.nxnative.android.library.GameFile;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.NspImport;
import dev.nxnative.android.library.Originals;
import dev.nxnative.android.library.PackFind;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.library.ShaderState;
import dev.nxnative.android.library.StorageScan;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.text.TextUtils;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/** Picking, linking and importing games, their packs, updates and DLC, and removing games from the list. */
public final class AddGames {
    private final MainActivity a;

    public AddGames(MainActivity a) { this.a = a; }

    private static final int PICK_PACK = 2, PICK_NSP_KEYS = 109, PICK_NSP_BASE = 110;
    private File pendingNsp;
    private NspImport nspImport;
    private File pendingGame;   // a game folder (or .nup) waiting for its pack folder
    private String pendingId;
    private File pendingPackPick;   // the pack folder the user just picked (remembered in Prefs once it is accepted)

    public void restore(Bundle saved) {
        if (saved != null && saved.getString("nsp_input") != null) pendingNsp = new File(saved.getString("nsp_input"));
    }

    public void save(Bundle out) {
        if (pendingNsp != null) out.putString("nsp_input", pendingNsp.getPath());
    }

    public void stop() {
        if (nspImport != null) nspImport.stop();
    }

    public void resumeAccess() {
        if (accessFor != null) {   // back from the access settings for a picked file of a dump folder: its folder is added if the access is now on
            Uri u = accessFor;
            accessFor = null;
            if (Environment.isExternalStorageManager()) documentPicked(u, null);
        }
    }

    public boolean importResult(int request, int result, Intent data) {
        if (request == PICK_NSP_BASE) {
            File update = pendingNsp;
            pendingNsp = null;
            if (update != null && result == Activity.RESULT_OK && data != null && data.getData() != null)
                nspImport = NspImport.start(a, List.of(update), data.getData());
            return true;
        }
        if (request == PICK_NSP_KEYS) {
            File input = pendingNsp;
            pendingNsp = null;
            if (result == Activity.RESULT_OK && data != null && data.getData() != null) importNspKeys(data.getData(), input);
            return true;
        }
        return false;
    }

    public Game takeRelink() {
        Game target = relinkFor;
        relinkFor = null;
        return target;
    }

    public void folderPicked(int request, File dir, Game target) {
        if (request == MainActivity.PICK_GAME) gamePicked(dir, dir.getName(), target);
        else if (request == PICK_PACK && pendingGame != null) { pendingPackPick = dir; addWithPack(pendingGame, pendingId, dir); }
    }

    public void fromIntent(Intent i) {
        String ag = i.getStringExtra("add_game");   // Add game's own path for a picked folder or .nup (gamePicked), without the picker
        if (ag != null) { if (!needAccess(new File(ag))) gamePicked(new File(ag)); return; }
        String game = i.getStringExtra("game");
        if (game == null) return;
        File dir = new File(game);   // a game folder or a .nup (NUP.md)
        String id;
        try { id = Pack.playableIdOf(dir); } catch (IOException e) { a.error(e.getMessage()); return; }   // (a Switch 2 Edition this APK runs beside a game it does not)
        String p = i.getStringExtra("pack");
        File pack = p != null ? new File(p) : Folders.packFor(a, dir, id);
        if (pack == null) { a.error(Tx.s(R.string.err_no_pack_found_next_to, id, game)); return; }
        List<String> others = new ArrayList<>();
        for (Game g : Game.load(a)) if (g.titleId.equalsIgnoreCase(id)) others.add(g.gameDir);
        if (!addWithPack(dir, id, pack, others)) return;   // a command names its file: that one takes the card, whatever version the card has
        String save = i.getStringExtra("save");
        if (save != null) {
            String owner = Pack.saveId(dir, pack, id);
            if (owner == null) { a.error(Tx.s(R.string.err_cannot_be_read, dir.toString())); return; }
            Prefs.folder(a, "save_" + owner, new File(save).getPath());
        }
        if (i.getBooleanExtra("run", false)) for (Game g : a.grid.games) if (GameList.samePath(g.gameDir, dir.getPath())) { a.starter.launchEarly(g); break; }   // (a test's start, never a question)
    }

    void openAccessSettings() {
        try {
            a.startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + a.getPackageName())));
        } catch (Exception e) {
            a.startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
        }
    }

    /** A game in app storage (Copy into the app, GameCopy) or a .nup picked in place (PickedNup: its stand-in path is in app storage) is read without All files access */
    public boolean needAccess(File game) { return (game == null || !CopyPlan.inApp(AppStorage.root(a), game.getPath())) && needAccess(); }

    /** Whether file access is still off and this game cannot be read without it; null: whether it is off at all */
    boolean lacksAccess(Game g) { return !Environment.isExternalStorageManager() && (g == null || !NxPlayback.appLocal(a, g)); }

    /** Whether Home's access card is worth showing: no game yet, or one that is read where it is by its path */
    boolean listNeedsAccess() {
        List<Game> l = Game.load(a);
        if (l.isEmpty()) return true;
        for (Game g : l) if (!NxPlayback.appLocal(a, g)) return true;
        return false;
    }

    /** An import that the end of the app cut off goes on by itself */
    public void resumeImport() { if (nspImport == null) nspImport = NspImport.resume(a); }

    /** What Import made: one game goes on as a picked one (its Prepare comes next), several are added together */
    public void imported(List<File> made) {
        if (made.size() == 1) { copied(made.get(0)); return; }
        addAll(made, false);
    }

    /** A game copied into the app (Add game › Copy into the app): it is added as a picked one */
    public void copied(File game) {
        Toast.makeText(a, Tx.s(R.string.home_copied_into_the_app, game.getName()), Toast.LENGTH_LONG).show();
        gamePicked(game);
    }

    boolean needAccess() {
        if (Environment.isExternalStorageManager()) return false;
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_allow_file_access)).setMessage(Tx.s(R.string.home_the_app_needs_all_files))
                .setPositiveButton(Tx.s(R.string.common_open_settings), (d, w) -> openAccessSettings()).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        return true;
    }

    public void pickFolder(int request, String title) {
        Toast.makeText(a, title, Toast.LENGTH_LONG).show();
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, Uri.parse("content://com.android.externalstorage.documents/document/primary%3A"));
        a.startActivityForResult(i, request);
    }

    /**
     * Add game: the system file picker at once, anywhere on the phone. A .nup or .nsp (NUP.md) is the game; any other file stands for the dump folder it is in
     * (documentPicked). That folder is read where it is, which needs All files access: without it, the app asks for it once and adds the folder when the user comes
     * back with it on (dumpNeedsAccess)
     */
    public void addGame() {
        if (Environment.isExternalStorageManager()) pickNup(MainActivity.PICK_NUP);
        else pickNupHere(MainActivity.PICK_NUP_HERE);
    }

    /** A file of a dump folder picked without All files access, while the user is in the access settings: its folder is added on return when the access is on */
    private Uri accessFor;

    /**
     * A picked file that is not a .nup or .nsp, without All files access: most likely a file of a dump folder, which the app can only read with that access (the
     * picker grants the one file). Open settings; on return with the access on, the folder is added (onResume → documentPicked). Or the folder is copied into the app
     * (GameCopy), for a user who keeps the access off
     */
    private void dumpNeedsAccess(Uri u, String name) {
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_allow_file_access)).setMessage(Tx.s(R.string.home_dump_file_needs_access, name))
                .setPositiveButton(Tx.s(R.string.common_open_settings), (d, w) -> { accessFor = u; openAccessSettings(); })
                .setNeutralButton(Tx.s(R.string.home_copy_its_dump_folder), (d, w) -> {
                    Toast.makeText(a, Tx.s(R.string.home_pick_your_dump_folder_with), Toast.LENGTH_LONG).show();
                    GameCopy.pickTree(a, u);
                })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /**
     * A picked document with All files access: a .nup or .nsp by its path, any other file as the dump folder it is in (PackFind.dumpOf), else it is no game. A document the picker names
     * by a MediaStore number (Downloads, Recent) gets its path from MediaStore; with none, it is used where it is (PickedNup)
     */
    public void documentPicked(Uri u, Game target) {
        String p = PathUtil.documentToPath(u);
        if (p == null) p = PathUtil.mediaPath(a, u);
        if (p == null) { nupHere(u, target); return; }
        File f = new File(p);
        File game = Nup.extOf(f.getName().toLowerCase(Locale.ROOT)) != null || GameInput.imports(f) || GameInput.kind(f) != GameInput.Kind.OTHER ? f : PackFind.dumpOf(f);
        gamePicked(game, f.getName(), target);
    }

    /** The file picker for a .nup used where it is (PickedNup) */
    private void pickNupHere(int request) {
        Toast.makeText(a, Tx.s(R.string.home_pick_dump_archive), Toast.LENGTH_LONG).show();
        a.startActivityForResult(PickedNup.pickIntent(), request);
    }

    /** Only the replacement picker owns this card. Take it on return, even on cancellation, before opening the document. */
    private Game relinkFor;

    /**
     * Pick the file again for a card whose file is gone (GameFile): a .nup with the file picker (used where it is without All files access, by its path with it), a
     * dump folder with the folder picker (All files access). The picked file takes the card's place when it holds the same game (relinkTo)
     */
    void relink(Game g) {
        if (g.nxOnly(a)) { a.error(Tx.s(R.string.nx_only_unavailable)); return; }
        boolean nup = Nup.extOf(g.gameDir) != null;
        if (!nup && needAccess()) return;
        if (!nup) pickFolder(MainActivity.PICK_GAME, Tx.s(R.string.home_pick_dump_folder_again, g.name));
        else if (Environment.isExternalStorageManager()) pickNup(MainActivity.RELINK_NUP);
        else pickNupHere(MainActivity.RELINK_NUP_HERE);
        relinkFor = g;
    }

    /** The picked file in the card's place (its pack, settings and saves stay: they belong to the card and its title ID), when it holds the same game */
    private void relinkTo(Game g, File game) {
        new Thread(() -> {
            String id = null, err;
            try { id = Pack.playableIdOf(game); err = GameFile.relinkProblem(g.titleId, g.name, id, game.getName()); } catch (IOException e) { err = e.getMessage(); }
            String pack = g.packDir;
            Profile p = Profile.of(g.titleId);
            if (err == null && p != null && p.generated) {
                DumpLayout.Found found = DumpLayout.find(game);
                err = found.error;
                String previous = Profile.dumpKey(new File(g.gameDir), g.titleId);
                if (err == null && !found.profile.buildKey.equals(previous)) pack = AppStorage.pack(a, game, g.titleId).getPath();
            }
            if (err == null) {
                synchronized (Game.class) {
                    List<Game> list = Game.load(a);
                    int i = GameFile.index(list, g.gameDir);
                    if (i >= 0 && !list.get(i).nxOnly(a)) list.set(i, new Game(g.titleId, g.name, game.getPath(), pack, list.get(i).used));
                    else list.add(new Game(g.titleId, g.name, game.getPath(), pack, g.used));
                    Game.save(a, list);
                }
                if (!game.getPath().equals(g.gameDir)) PickedNup.forget(a, new File(g.gameDir));   // the old .nup's permission, when it was one used where it is
            } else if (!game.getPath().equals(g.gameDir)) PickedNup.forget(a, game);   // a picked file of another game: not kept
            String fe = err;
            a.runOnUiThread(() -> {
                if (a.isFinishing()) return;
                if (fe != null) { a.error(fe); return; }
                Toast.makeText(a, Tx.s(R.string.home_game_now_uses, g.name, game.getName()), Toast.LENGTH_LONG).show();
                a.refresh();
            });
        }, "nx-relink").start();
    }

    /** A .nup picked to use where it is: its permission kept and the file opened off the main thread, then added as any picked game */
    public void nupHere(Uri u, Game target) {
        new Thread(() -> {
            File f = null;
            String err = null;
            boolean streamed = false;
            String notNup = null;   // the picked file's name when it is not a .nup or .nsp
            try { f = PickedNup.picked(a, u); }
            catch (PickedNup.Streamed e) { err = e.getMessage(); streamed = true; }
            catch (PickedNup.NotNup e) { err = e.getMessage(); notNup = e.name; }
            catch (IOException e) { err = e.getMessage(); }
            File ff = f;
            String fe = err, fn = notNup;
            boolean fs = streamed;
            a.runOnUiThread(() -> {
                if (a.isFinishing()) return;
                if (ff == null) {
                    if (fn != null && target == null && !Environment.isExternalStorageManager()) { dumpNeedsAccess(u, fn); return; }
                    AlertDialog.Builder b = Ui.explain(a, Tx.s(R.string.home_cannot_use_this_file), fe, u.toString()).setNegativeButton(android.R.string.ok, null);
                    if (fs) b.setPositiveButton(Tx.s(R.string.home_copy_into_the_app), (d, w) -> GameCopy.copyNup(a, u));
                    b.show();
                    return;
                }
                if (target != null) { relinkTo(target, ff); return; }
                if (GameInput.imports(ff)) gamePicked(ff);
                else addAll(List.of(ff), true);
            });
        }, "nx-pick-nup").start();
    }

    /**
     * The system file picker for a .nup; its document is turned into its /storage path (PathUtil.documentToPath), as a picked folder is. A document without such a path
     * (Recent, Downloads) is used where it is (PickedNup), so the picker asks for a lasting read permission too
     */
    private void pickNup(int request) {
        Toast.makeText(a, Tx.s(R.string.home_pick_dump_archive), Toast.LENGTH_LONG).show();
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, Uri.parse("content://com.android.externalstorage.documents/document/primary%3A"));
        a.startActivityForResult(i, request);
    }

    public void askImportFile(File input, String why, boolean base) {
        new PadFocus.Builder(a).setTitle(input.getName()).setMessage(why)
                .setNegativeButton(android.R.string.cancel, (d, w) -> NspImport.forgetRest())
                .setPositiveButton(base ? R.string.home_pick_base_dump : R.string.home_import_keys_file, (d, w) -> {
                    if (base) {
                        pendingNsp = input;
                        a.startActivityForResult(PickedNup.pickIntent(), PICK_NSP_BASE);
                    } else pickNspKeys(input);
                }).show();
    }

    void pickNspKeys(File input) {
        pendingNsp = input;
        Intent picker = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                .setType("*/*").putExtra(Intent.EXTRA_LOCAL_ONLY, true);
        a.startActivityForResult(picker, PICK_NSP_KEYS);
    }

    private void importNspKeys(Uri uri, File input) {
        new Thread(() -> {
            try { NspImport.saveKeys(a, uri); }
            catch (IOException | SecurityException e) {
                a.runOnUiThread(() -> {
                    if (!a.isFinishing() && !a.isDestroyed()) a.error(Tx.s(R.string.home_key_file_failed, e.getMessage()));
                });
                return;
            }
            a.runOnUiThread(() -> {
                if (a.isFinishing() || a.isDestroyed()) return;
                if (input != null) nspImport = NspImport.start(a, input);
                else Toast.makeText(a, Tx.s(R.string.home_key_file_saved), Toast.LENGTH_SHORT).show();
            });
        }, "nsp-keys").start();
    }

    /**
     * A picked game: one .nup, one dump folder (base/exefs/main.npdm or exefs/main.npdm), or a folder that holds games (PackFind.gamesIn: its .nup files and
     * dump subfolders), all of which are added (addAll); a folder with one game is that game
     */
    void gamePicked(File picked) { gamePicked(picked, picked.getName(), null); }

    private void gamePicked(File picked, String pickedName, Game target) {
        File game;
        try { game = PickedNup.fit(a, picked); } catch (IOException e) { a.error(e.getMessage()); return; }
        if (target != null) { relinkTo(target, game); return; }
        if (GameInput.imports(game)) { nspImport = NspImport.start(a, game); return; }
        if (Nup.isNup(game) || Nup.wrongCase(game)) { nupPicked(game); return; }
        if ((Pack.npdmOf(game) != null || DumpLayout.Split.from(game) != null)) { addAll(List.of(game), true); return; }
        List<File> found = PackFind.gamesIn(game);
        if (found.size() == 1) { gamePicked(found.get(0)); return; }
        if (found.isEmpty()) {
            a.error(Tx.s(R.string.err_no_game_in_folder, pickedName));
            return;
        }
        List<File> fit = new ArrayList<>();
        for (File f : found) try { fit.add(PickedNup.fit(a, f)); } catch (IOException e) { fit.add(f); }
        addAll(fit, false);
    }

    /** A single .nup (NUP.md): its name and access checked here, the rest as every game (addAll) */
    private void nupPicked(File nup) {
        if (Nup.wrongCase(nup)) { a.error(Tx.s(R.string.err_nup_rename, nup.getName())); return; }
        if (!Nup.picked(nup) && !nup.canRead()) { a.error(Tx.s(R.string.err_cannot_be_read, nup.toString())); return; }
        addAll(List.of(nup), true);
    }

    /** What the background check of Add game found for one game */
    private static final class Pick {
        final File game;
        String id, name, error;   // error: why it cannot be added (unreadable, no profile in this APK), in a sentence
        String plain;             // an NSP this app does not read (Nsp.Refused): what to tell the player; error is then the technical detail
        boolean unsupported;      // no profile in this APK
        boolean dump;             // a dump Prepare starts from (Pack.isDump)
        boolean imports;          // it has to be converted first (NspImport), one after the other when a folder has several
        boolean noEdition;        // called a Switch 2 Edition, with only the Switch version inside (Nup.lacksEdition)
        PackFind.Found pack;      // a pack that plays now or after the automatic shader update (Folders.find), null: none
        DumpLayout.Found found;   // without a pack: the version Prepare would start from, or why it cannot (DumpLayout.find)
        String key;               // its game build (Game.key: title, version, main's build ID), null when it cannot be told
        final List<Game> others = new ArrayList<>();   // Home's entries of the same title that are a newer version, or one that cannot be told: the user decides
        boolean listed;           // the title has a card already, of another version: this file is its update, or an older copy
        String said;              // of an update or DLC with an owner: what it means for that game (attach)
        boolean offer;            // and whether its update can be prepared now
        boolean start;            // an update of a game that is prepared: it starts by itself, the game plays its version until then
        Game owner;               // the listed game this update or DLC file is beside (ownerOf): it is that game's, not a game of its own

        Pick(File game) { this.game = game; name = game.getName(); }
    }

    /**
     * Add game for one or more games: each is identified off the main thread (a .nup's TOC is hashed) with its best pack (Folders.find: the picked folder,
     * the app's, beside the game, &lt;id&gt;-work/&lt;any&gt; above it) and checked (PackCheck.blocking), then added on the main thread. A game with a pack that plays
     * now or after the automatic shader update is added with it, with no question. single: one picked game, as before: a dump without such a pack goes to Prepare
     * (Ondevice asks first; it offers an existing pack folder or Import pack… too), a one-version folder to the pack folder picker, and a problem is one message.
     * Several (a picked folder's games): a dump without a usable pack gets a card with its Prepare button (one job at a time is the user's to start), and one
     * message sums up what was added, what this app cannot run and what needs Prepare.
     * One card per game (Game.put): a newer version takes the game's card, at once when it is prepared, else when Prepare is done with it, so the older one stays
     * playable until then. An older version than the card's is asked about (single) or left out (several, said in the summary)
     */
    private void addAll(List<File> picked, boolean single) {
        Toast.makeText(a, single ? Tx.s(R.string.home_checking_name, picked.get(0).getName()) : Tx.n(R.plurals.home_checking_games, picked.size(), picked.size()), Toast.LENGTH_SHORT).show();
        new Thread(() -> {
            List<Pick> out = new ArrayList<>();
            for (File g : picked) {
                Pick k = new Pick(g);
                out.add(k);
                if (GameInput.imports(g)) { k.imports = true; continue; }
                if (Nup.wrongCase(g)) { k.error = Tx.s(R.string.err_nup_rename, g.getName()); continue; }
                if ((k.owner = ownerOf(g)) != null) { attach(k); continue; }
                try { k.id = Pack.playableIdOf(g); } catch (IOException e) {   // playableIdOf: program 0, else a program n > 0 this APK runs (a Switch 2 Edition)
                    k.error = e.getMessage();
                    if (e instanceof Nsp.Refused) k.plain = ((Nsp.Refused) e).plain;
                    k.imports = !single && Nsp.imported(k.plain);   // a single one is asked about first (added)
                    if (k.imports) continue;
                    Game of = dlcOf(g);
                    if (of != null) k.plain = Tx.s(R.string.dlc_other_folder, of.name);
                    else if (dlcOnly(g)) k.plain = Nsp.DLC_ONLY;
                    android.util.Log.w("nxnative", "[RED] Add game: " + g.getName() + ": " + e);
                    continue;
                }
                if (Profile.curated(k.id) == null && Profile.canGenerate(k.id)) {
                    k.found = DumpLayout.find(g);
                    if (k.found.error != null) { k.error = k.found.error; continue; }
                }
                String why = Profile.missing(k.id, single ? null : g.getName());
                if (why != null) { k.unsupported = true; k.error = why; continue; }
                k.name = Profile.of(k.id).name;
                k.dump = Pack.isDump(g);
                try { k.noEdition = Nup.isNup(g) && Nup.open(g).lacksEdition(); } catch (IOException e) { /* nothing to say about its name */ }
                String pp = Folders.pickedPack(a, k.id);
                File pd = pp == null ? null : new File(pp);
                try { if (pd != null && !Pack.read(pd).titleId.equals(k.id)) pd = null; } catch (IOException e) { pd = null; }
                k.pack = Folders.find(a, pd, g, k.id);
                if (k.pack == null) {
                    if (k.found == null) k.found = DumpLayout.find(g);
                }   // no pack: whether Prepare can start from it (any layout), or why not (another build, incomplete)
                else if (!k.pack.pack.gameVersion(g).equals(k.pack.pack.version))   // the pack's build under another version number of this dump: the same code, played as it is
                    Logs.i("nxnative", "Add game: " + g.getName() + " keeps the pack's build (version " + k.pack.pack.version + ") as version " + k.pack.pack.gameVersion(g) + ": same build IDs, same code");
                k.key = Game.key(g.getPath(), k.id);   // read here, off the main thread: the add takes the keys from the cache
                List<Game> list = Game.load(a);
                for (int i : GameList.others(list, k.id, g.getPath(), k.key, Game::key))
                    if (!list.get(i).nxOnly(a)) {
                        k.listed = true;
                        long theirs = GameList.version(Game.key(list.get(i))), mine = GameList.version(k.key);
                        if (theirs < 0 || mine < 0 || theirs > mine) k.others.add(list.get(i));
                    }
                Logs.i("nxnative", "Add game: " + g + " (" + k.id + ", " + k.key + "): " + (k.pack == null ? "no usable pack" : "pack " + k.pack.dir + (k.pack.tier == PackFind.READY ? " (ready)" : " (shaders on demand)"))
                        + (k.others.isEmpty() ? "" : "; " + k.others.size() + " newer or unknown version(s) of it on the list"));
            }
            a.runOnUiThread(() -> { if (!a.isFinishing()) added(out, single); });
        }, "nx-add-game").start();
    }

    private void added(List<Pick> picks, boolean single) {
        if (single) {
            Pick k = picks.get(0);
            if (k.owner != null) { attached(k); tellOriginals(List.of(k.game)); return; }
            if (k.error != null) {
                if (Nsp.CONVERT.equals(k.plain)) {
                    nspImport = NspImport.start(a, k.game);
                } else if (Nsp.ENCRYPTED.equals(k.plain)) {
                    boolean hasKeys = NspImport.keyFile(a).isFile();
                    Ui.explain(a, k.game.getName(), Tx.s(hasKeys ? R.string.home_nsp_keys_there : R.string.home_nsp_keys_needed), k.error)
                            .setNegativeButton(android.R.string.cancel, null)
                            .setPositiveButton(hasKeys ? R.string.home_decrypt_nsp : R.string.home_import_nsp_keys, (d, w) -> {
                                if (hasKeys) nspImport = NspImport.start(a, k.game);
                                else pickNspKeys(k.game);
                            }).show();
                } else if (k.plain != null) Ui.explain(a, Tx.s(R.string.home_cannot_use_this_file), Nsp.say(k.plain), k.error).setPositiveButton(android.R.string.ok, null).show();
                else a.error(k.error);
                return;
            }
            if (k.noEdition) Toast.makeText(a, Tx.s(R.string.prepare_no_edition_inside), Toast.LENGTH_LONG).show();   // the game's page says it too (DumpLayout.contents)
            askReplace(k.name, k.game, k.others, replace -> {
                if (k.pack != null) { addWithPack(k.game, k.id, k.pack.dir, replace); tellOriginals(List.of(k.game)); return; }
                if (replace != null) removeEntries(replace);   // the user chose this dump: the other's card goes now (nothing is deleted), this one's comes with its pack
                else if (k.listed) cardFor(k.game, k.id);   // an update: the card stays playable and its page offers this file until it is prepared (Game.newer)
                if (k.found != null && k.found.error == null) {
                    if (k.found.build >= 0 && k.found.build != k.found.version)
                        Logs.i("nxnative", "Add game: " + k.game.getName() + " " + DumpLayout.name(k.found.version) + " is " + Profile.of(k.id).buildName(k.found.build) + " by its build IDs");
                    GroupsHome.coming(k.id);
                    Ondevice.prepare(a, k.game, false);
                    tellOriginals(List.of(k.game));
                    return;
                }   // a dump of a supported build: Prepare makes its pack
                if (k.found != null && k.found.otherBuild) { GroupsHome.coming(k.id); Ondevice.prepare(a, k.game, false); tellOriginals(List.of(k.game)); return; }   // a build this app does not list: Prepare says so and offers Try anyway
                pendingGame = k.game;
                pendingId = k.id;
                String what = Nup.isNup(k.game) ? ".nup" : "folder";
                // Why Prepare cannot start from it (another build than this app's, an incomplete dump), plainly; a pack made elsewhere can still be picked
                String why = k.found != null && k.found.error != null ? k.found.error
                        : Tx.s(R.string.home_no_pack_found_for_this, what);
                Ui.explain(a, Tx.s(R.string.home_no_pack_for_this_what, what), Tx.s(R.string.home_pick_a_pack_folder_hint, why, what),
                                k.found != null ? k.found.detail : "")
                        .setPositiveButton(android.R.string.ok, null)
                        .setNeutralButton(Tx.s(R.string.home_pick_a_pack_folder), (d, w) -> pickFolder(PICK_PACK, Tx.s(R.string.home_pick_the_pack_folder_android))).show();
            });
            return;
        }
        List<String> ok = new ArrayList<>(), unsupported = new ArrayList<>(), prepare = new ArrayList<>(), noPack = new ArrayList<>(), failed = new ArrayList<>(), older = new ArrayList<>(), parts = new ArrayList<>();
        List<File> convert = new ArrayList<>(), kept = new ArrayList<>();
        for (Pick k : picks) if (k.imports) convert.add(k.game);
        if (!convert.isEmpty()) nspImport = NspImport.start(a, convert, null);
        if (convert.size() == picks.size()) return;   // the import's end says what was added
        java.util.Set<String> started = new java.util.HashSet<>();   // two updates of one game are one preparation
        for (Pick k : picks) {
            if (k.imports) continue;
            if (k.owner != null && k.start && started.add(k.owner.gameDir)) startUpdate(k.owner);
            if (k.owner != null) { kept.add(k.game); if (!parts.contains(k.said)) parts.add(k.said); continue; }   // an update or DLC beside its game: the game finds it there (Nup.companions)
            if (k.unsupported) { unsupported.add(k.game.getName() + " (" + k.id + ")"); continue; }
            if (k.error != null) { failed.add(k.plain != null ? k.game.getName() + ": " + Nsp.say(k.plain) : k.error); continue; }
            if (k.pack != null) {
                String err = add(k.game, k.id, k.pack.dir, null);
                if (err == null && !hasCard(k.game)) older.add(k.game.getName());
                else if (err == null) { kept.add(k.game); ok.add(Profile.shownName(k.id, k.pack.pack.name.isEmpty() ? k.name : k.pack.pack.name)); }
                else failed.add(k.game.getName() + ": " + err);
            } else if (k.dump) {
                cardFor(k.game, k.id);
                if (hasCard(k.game) || k.game.equals(Game.newer(a, k.id))) { kept.add(k.game); prepare.add(k.name); }
                else older.add(k.game.getName());
            } else noPack.add(k.game.getName());
        }
        a.refresh();
        StringBuilder m = new StringBuilder();
        if (!ok.isEmpty()) m.append(Tx.s(R.string.home_added_list, TextUtils.join(", ", ok)));
        if (!prepare.isEmpty()) m.append(m.length() > 0 ? "\n\n" : "").append(Tx.s(R.string.home_needs_prepare_list, TextUtils.join(", ", prepare)));
        if (!unsupported.isEmpty()) m.append(m.length() > 0 ? "\n\n" : "").append(Tx.s(R.string.home_not_in_version_list, TextUtils.join(", ", unsupported)));
        if (!noPack.isEmpty()) m.append(m.length() > 0 ? "\n\n" : "").append(Tx.s(R.string.home_no_pack_found_list, TextUtils.join(", ", noPack)));
        if (!failed.isEmpty()) m.append(m.length() > 0 ? "\n\n" : "").append(Tx.s(R.string.home_not_added_list, TextUtils.join(" ", failed)));
        if (!older.isEmpty()) m.append(m.length() > 0 ? "\n\n" : "").append(Tx.s(R.string.home_older_not_added, TextUtils.join(", ", older)));
        if (!parts.isEmpty()) m.append(m.length() > 0 ? "\n\n" : "").append(TextUtils.join("\n\n", parts));
        Logs.i("nxnative", "Add game: " + m.toString().replace("\n\n", " | "));
        new PadFocus.Builder(a).setTitle(ok.isEmpty() && prepare.isEmpty() && parts.isEmpty() ? Tx.s(R.string.home_no_game_added) : Tx.s(R.string.home_games_added)).setMessage(m).setPositiveButton(android.R.string.ok, null).show();
        tellOriginals(kept);
    }

    /** Says that the originals of games the app made its own file of may go from the device, and what speaks against it */
    private void tellOriginals(List<File> games) {
        new Thread(() -> {
            String m = Originals.notice(a, games);
            if (m != null) a.runOnUiThread(() -> {
                if (!a.isFinishing() && !a.isDestroyed())
                    new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_original_not_needed_title)).setMessage(m).setPositiveButton(android.R.string.ok, null).show();
            });
        }, "nx-originals").start();
    }

    /**
     * The listed game whose .nup a .nup with no base package (an update or DLC, as Import makes from an update or DLC NSP) is beside (Nup.companions), null when
     * none. Such a file stays a file of its own, as an emulator installs an update or DLC beside the game, instead of a card that would replace the game's
     */
    private Game ownerOf(File f) {
        try { if (!Nup.isNup(f) || Nup.open(f).base() != null) return null; } catch (IOException | RuntimeException e) { return null; }
        File me = f.getAbsoluteFile(), dir = me.getParentFile();
        for (Game g : Game.load(a)) {
            File gf = new File(g.gameDir).getAbsoluteFile();
            if (gf.equals(me) || !gf.getParentFile().equals(dir) && !dir.equals(Nup.imports)) continue;
            for (Nup c : Nup.companions(gf)) if (c.file.getAbsoluteFile().equals(me)) return g;
        }
        return null;
    }

    /** Whether a file holds DLC and no game */
    private static boolean dlcOnly(File f) {
        try { return Nup.isNup(f) && Nup.open(f).newest() == null && !Nup.open(f).of(Nup.ADDON).isEmpty(); } catch (IOException | RuntimeException e) { return false; }
    }

    /** The listed game a file with nothing but DLC is for, wherever that game's file is; null when none */
    private Game dlcOf(File f) {
        if (!dlcOnly(f)) return null;
        for (Game g : Game.load(a)) try {
            long app = Long.parseUnsignedLong(g.titleId, 16) & ~0xffL;   // an Edition's card has the program in its last byte
            for (Nup.Pkg p : Nup.open(f).of(Nup.ADDON)) if (p.titleId - app > 0x1000 && p.titleId - app <= 0x1000 + 2000) return g;
        } catch (IOException | RuntimeException e) { /* not this one */ }
        return null;
    }

    /** What an update or DLC file added beside its game (ownerOf) means for it: k.said, and k.offer when its update can be prepared now. Reads files: off the main thread */
    private void attach(Pick k) {
        File game = new File(k.owner.gameDir);
        Profile prof = Profile.of(k.owner.titleId);
        long update = -1, needs = NspImport.NEEDS.getOrDefault(k.game.getPath(), 0L), played = -1;
        try {
            Nup n = Nup.open(k.game);
            for (Nup.Pkg p : n.packages) if (p.kind == Nup.UPDATE) update = Math.max(update, p.version); else needs = Math.max(needs, p.needs);
        } catch (IOException | RuntimeException e) { /* ownerOf read it */ }
        try { played = BuildCheck.played(Pack.read(new File(k.owner.packDir)), game); } catch (IOException e) { /* not prepared yet */ }
        k.said = PartText.added(k.owner.name, update < 0 ? null : DumpLayout.updateName(k.game, prof, update), update, needs, played, DumpLayout.newest(game));
        k.offer = PartText.offers(update, needs, played, DumpLayout.newest(game));
        k.start = k.offer && update >= 0 && played >= 0;
        Logs.i("nxnative", "Add game: update or DLC kept beside its game " + k.owner.gameDir + ": " + k.game + " (update " + update + ", asks for " + needs + ", played " + played + ")");
    }

    /** An update or DLC file was added beside its game: what it means, with the update's Prepare when there is one to do. The game plays the version it has until then */
    private void attached(Pick k) {
        Game g = k.owner;
        a.refresh();
        PadFocus.Builder b = new PadFocus.Builder(a);
        b.setTitle(Tx.s(R.string.home_added_to_name, g.name)).setMessage(k.said);
        if (k.start) startUpdate(g);
        if (k.offer && !k.start) b.setPositiveButton(Tx.s(R.string.home_prepare_newer), (d, w) -> startUpdate(g))
                .setNegativeButton(Tx.s(R.string.common_cancel), null);
        else b.setPositiveButton(android.R.string.ok, null);
        b.show();
    }

    private void startUpdate(Game g) { GroupsHome.coming(g.titleId); Ondevice.prepareNow(a, new File(g.gameDir), true); }

    /**
     * An older version of a game than its card's, or one that cannot be told: asks whether this one takes the card (the list entry only; nothing is deleted).
     * then gets the entries' game paths to replace; nothing to ask: null at once
     */
    private void askReplace(String name, File game, List<Game> others, java.util.function.Consumer<List<String>> then) {
        if (others.isEmpty()) { then.accept(null); return; }
        List<String> dirs = new ArrayList<>();
        StringBuilder s = new StringBuilder();
        for (Game o : others) { dirs.add(o.gameDir); s.append("\n• ").append(o.gameDir); }
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_replace_name, name))
                .setMessage(Tx.s(R.string.home_another_dump_message, name, s, game.getName()))
                .setPositiveButton(Tx.s(R.string.home_replace), (d, w) -> then.accept(dirs))
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** These game paths' list entries go (exact paths, as the list keeps them); nothing on the storage changes */
    private void removeEntries(List<String> gameDirs) {
        synchronized (Game.class) {
            List<Game> list = Game.load(a);
            list.removeIf(x -> gameDirs.contains(x.gameDir) && !x.nxOnly(a));
            Game.save(a, list);
        }
        a.refresh();
    }

    private boolean hasCard(File game) { return Game.load(a).stream().anyMatch(x -> GameList.samePath(x.gameDir, game.getPath())); }

    /** The games whose file (or one beside it) holds a newer version than the one they play, told by check */
    static final java.util.Set<String> updates = java.util.concurrent.ConcurrentHashMap.newKeySet();

    /** The file whose Prepare makes the game's newer version: a file of its own (Game.newer), else the game's own when the update is in it or beside it; null: none waits */
    File updateOf(Game g) {
        File own = Game.newer(a, g.titleId);
        return own != null ? own : updates.contains(g.gameDir) ? new File(g.gameDir) : null;
    }

    /** The newer version of the game that waits (updateOf): Prepare asks first; its pack then takes the card */
    void prepareNewer(Game g) {
        File f = updateOf(g);
        if (f == null || needAccess(f)) return;
        a.page(false);
        Ondevice.prepare(a, f, false);
    }

    /**
     * The list entry of a game, made when it has none: a game that still needs its pack gets a card whose pack folder is the app's packs/&lt;id&gt;, where Prepare
     * and Import pack… put it (the card says "Needs preparing" and its button prepares). An existing entry of the same file, or the same title and build
     * (GameList.matches), is kept as it is; one of another version that can be played keeps the card too (Game.put)
     */
    public Game cardFor(File game, String id) {
        List<Game> list = Game.load(a);
        List<Integer> same = GameList.matches(list, id, game.getPath(), Game.key(game.getPath(), id), Game::key);
        if (!same.isEmpty()) return list.get(same.get(0));
        Profile p = Profile.of(id);
        Game g = Game.put(a, new Game(id, p == null ? id : p.name, game.getPath(), AppStorage.pack(a, game, id).getPath()));
        a.refresh();
        return g;
    }

    /** Prepare's "Use an existing pack…": the picked pack folder becomes the game's (addWithPack; remembered for this title like a pack picked in Folders) */
    public void pickPackFor(File game, String id) {
        pendingGame = game;
        pendingId = id;
        pickFolder(PICK_PACK, Tx.s(R.string.common_pick_the_pack_folder_the));
    }

    private boolean addWithPack(File game, String id, File packDir) { return addWithPack(game, id, packDir, null); }

    private boolean addWithPack(File game, String id, File packDir, List<String> replace) {
        String err = add(game, id, packDir, replace);
        if (err != null) { a.error(err); return false; }
        a.refresh();
        if (packDir.equals(pendingPackPick)) Folders.pickedPack(a, id, packDir.getPath());   // a pack folder the user picked is remembered for this game's next pick and updates
        String note = "";
        String lp = Pack.libraryProblem(packDir, id);
        if (lp != null) note += Pack.shadersOnDemand(packDir, id, Prefs.layerEnv(a, id)) ? " " + ShaderState.onDemandNote(Pack.isDump(game)) : " " + lp;
        String name;
        try { name = Pack.read(packDir).name; } catch (IOException e) { name = id; }
        Toast.makeText(a, Tx.s(R.string.home_added_name, Profile.shownName(id, name.isEmpty() ? id : name)) + note, Toast.LENGTH_LONG).show();
        return true;
    }

    /**
     * The game into the list with this pack folder (Game.put: replacing the entries of the same file or the same title and build, and those in replace, which
     * the user chose to replace); null when added, else why not in a sentence
     */
    private String add(File game, String id, File packDir, List<String> replace) {
        Pack pack;
        try { pack = Pack.read(packDir); } catch (IOException e) { return e.getMessage(); }
        if (!pack.titleId.equals(id)) return "The pack is for " + pack.titleId + ", the game " + (Nup.isNup(game) ? ".nup" : "folder") + " holds " + id + ".";
        String why = Profile.missing(id, pack.name.isEmpty() ? null : pack.name);
        if (why != null) return why;
        Profile profile = Profile.of(id);
        if (profile != null && profile.generated) {
            String mismatch = PackCheck.blocking(a, pack, game);
            if (mismatch != null) return mismatch;
        }
        if (NxPlayback.only(a, id, game)) {
            String mismatch = PackCheck.blocking(a, pack, game);
            if (mismatch != null) return mismatch;
        } else if (Nup.isNup(game)) {
            String romfs;
            try { romfs = pack.romfsPath(game); } catch (IOException e) { return Tx.s(R.string.err_game_cannot_be_used, game.getName(), e.getMessage()); }
            if (romfs == null) return Tx.s(R.string.err_game_has_no_romfs, game.getName(), pack.romfsSelector(), pack.version);
        } else if (pack.romfs(game) == null) return Tx.s(R.string.err_no_romfs_in, game.toString(), pack.romfsRel);
        Game.put(a, new Game(id, pack.name.isEmpty() ? id : pack.name, game.getPath(), packDir.getPath()), replace);
        return null;
    }

    /** Remove from the list (the Manage sheet): says exactly what goes (the list entry) and what stays (the folders and the saves) */
    void confirmRemove(Game g) {
        if (NxPlayback.only(a, g.titleId, new File(g.gameDir))) { GameDelete.ask(a, g); return; }
        File save = Folders.save(a, g);
        if (CopyPlan.isCopy(AppStorage.root(a), g.gameDir)) { confirmRemoveCopy(g, save); return; }
        Ui.confirmDanger(a, Tx.s(R.string.home_remove_name, g.name),
                save != null ? Tx.s(R.string.home_remove_entry_message_save, save.getPath()) : Tx.s(R.string.home_remove_entry_message),
                Tx.s(R.string.common_remove), () -> {
                    if (!NxPlayback.forget(a, g)) { a.error(Tx.s(R.string.nx_only_unavailable)); return; }
                    List<Game> list = Game.load(a);
                    list.removeIf(x -> x.gameDir.equals(g.gameDir));
                    Game.save(a, list);
                    PickedNup.forget(a, new File(g.gameDir));   // a .nup used where it is: its read permission goes back (another entry of it keeps it)
                    a.refresh();
                });
    }

    /** A game copied into the app: Remove can take the copy too (it is the app's own, and only Remove can free its space short of uninstalling) */
    private void confirmRemoveCopy(Game g, File save) {
        java.util.function.BooleanSupplier drop = () -> {
            if (!NxPlayback.forget(a, g)) { a.error(Tx.s(R.string.nx_only_unavailable)); return false; }
            List<Game> list = Game.load(a);
            list.removeIf(x -> x.gameDir.equals(g.gameDir));
            Game.save(a, list);
            a.refresh();
            return true;
        };
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_remove_name, g.name))
                .setMessage(save != null ? Tx.s(R.string.home_remove_copy_message_save, g.gameDir, save.getPath()) : Tx.s(R.string.home_remove_copy_message, g.gameDir))
                .setPositiveButton(Tx.s(R.string.home_remove_only), (d, w) -> drop.getAsBoolean())
                .setNeutralButton(Tx.s(R.string.home_delete_the_copy), (d, w) -> Ui.confirmDanger(a, Tx.s(R.string.home_delete_the_copy_2), Tx.s(R.string.home_delete_copy_confirm, g.gameDir), Tx.s(R.string.home_delete), () -> {
                    String why = StorageScan.refuse(AppStorage.roots(a, Game.load(a)), new File(g.gameDir));
                    if (why != null) { a.error(why); return; }
                    if (!drop.getAsBoolean()) return;
                    if (!GameCopy.deleteCopy(a, new File(g.gameDir))) a.error(Tx.s(R.string.err_not_all_deleted, g.gameDir));
                }))
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }
}
