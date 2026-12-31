package dev.nxnative.android;

import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.Frontend;
import dev.nxnative.android.formats.PathUtil;
import dev.nxnative.android.home.StartGame;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.library.Playable;
import dev.nxnative.android.library.SaveWork;
import dev.nxnative.android.play.GameReturn;
import dev.nxnative.android.play.ProgramLaunch;
import dev.nxnative.android.play.Shortcuts;
import dev.nxnative.android.prepare.PackUi;
import dev.nxnative.android.ui.PadFocus;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.List;

/**
 * The entry point for emulator frontends (FRONTENDS.md), reached by the exported alias <application ID>.Launch: an ACTION_VIEW of a game (a .nup, or a game
 * folder) by a file:// or content:// URI, or the extras {@code game} (a path) or {@code title_id} (a game already on Home). Draws nothing of its own.
 * <p>
 * A game whose card and pack are ready to play starts at once (its card is added first when the frontend's file is new and its pack is found and fits), and when
 * it stops Home shows unless the frontend asked to return (GameActivity.backToHome). Anything that needs the user (no pack, Prepare, shaders to make or update, a pack that does
 * not fit, All files access) goes to Home with the game, which asks as it does for a picked game. A frontend never chooses the pack or the save folder: those
 * extras stay adb's (MainActivity.fromIntent).
 */
public final class FrontendLaunch extends Activity {
    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (saved != null) { finish(); return; }   // recreated after it handed the game on
        Intent i = getIntent();
        String tid = Frontend.titleId(i.getStringExtra("title_id"));
        if (i.getComponent() != null && Shortcuts.recentActivity(this).equals(i.getComponent().getClassName())) {
            if (tid == null) home(null);
            else byTitleId(tid, true);
            return;
        }
        Game pg = tid == null ? pickedGame(i) : null;   // a .nup used where it is, named by its document or by a path the app cannot open
        if (pg != null) { byGame(pg, false); return; }
        if (!Environment.isExternalStorageManager() && !copiedGame(tid)) {   // a game copied into the app (GameCopy) needs no All files access
            Toast.makeText(this, Tx.s(R.string.err_turn_on_all_files_access, getString(R.string.app_name)), Toast.LENGTH_LONG).show();
            home(null);
            return;
        }
        if (tid != null) { byTitleId(tid, false); return; }
        String path = pathOf(i);
        if (path == null) {
            fail(i.getData() != null
                    ? Tx.s(R.string.err_the_frontend_sent) + i.getData() + Tx.s(R.string.err_which_is_not_a_file)
                    : Tx.s(R.string.err_the_frontend_sent_no_game));
            return;
        }
        File file = new File(Frontend.normal(path));
        if (!file.exists()) { fail(file + Tx.s(R.string.err_is_not_there_the_frontend) + path + ")."); return; }
        if (!file.canRead()) { fail(file + Tx.s(R.string.err_cannot_be_read_check_that)); return; }
        File fit;
        try { fit = PickedNup.fit(this, file); } catch (IOException e) { fit = file; }
        File game = fit;
        new Thread(() -> {
            String id = null, err = null;
            try { id = Pack.playableIdOf(game); } catch (IOException e) { err = e.getMessage(); }   // a .nup's TOC is hashed: off the main thread
            String fid = id, ferr = err;
            Game g = ferr == null ? ready(this, game, fid, true) : null;
            dispatch(g, game, ferr);
        }, "nx-frontend").start();
    }

    /**
     * The card of a .nup used where it is (PickedNup) that the intent names: its document URI as the picker gave it, or a path or URI ending in its file name that
     * the app cannot open itself (no All files access); null when none, or when two picked games have that name
     */
    private Game pickedGame(Intent i) {
        Uri u = i.getData();
        if (u != null && "content".equalsIgnoreCase(u.getScheme()))
            for (Game g : Game.load(this)) if (u.toString().equals(PickedNup.uriOf(this, new File(g.gameDir)))) return g;
        String p = pathOf(i);
        if (p == null && u != null) p = u.getLastPathSegment();
        if (p == null) return null;
        File f = new File(Frontend.normal(p));
        for (Game g : Game.load(this))
            if (GameList.samePath(g.gameDir, f.getPath()) && g.nxOnly(this)) return g;
        if (Environment.isExternalStorageManager() && f.canRead()) return null;   // a path the app reads: as any game
        return PickedNup.byName(this, f.getName());
    }

    /** Whether the game of this title ID on the list lies in app storage (Copy into the app) */
    private boolean copiedGame(String tid) {
        if (tid == null) return false;
        for (Game g : Game.load(this)) if (g.titleId.equals(tid) && NxPlayback.appLocal(this, g)) return true;
        return false;
    }

    /** The game's path: the intent's data (file://, a storage document, or a provider URI that carries a /storage path), else the extra "game" */
    private String pathOf(Intent i) {
        Uri u = i.getData();
        if (u != null) {
            if ("file".equalsIgnoreCase(u.getScheme())) return Frontend.fileUri(u.toString());
            if ("content".equalsIgnoreCase(u.getScheme())) {
                String p = PathUtil.documentToPath(u);   // ES-DE's %ROMSAF%: a document of a picked tree
                if (p != null) return p;
                p = Frontend.embeddedPath(u.getPath());
                if (p == null) return null;
                File target = new File(Frontend.normal(p));
                if (target.exists()) return p;
                for (Game g : Game.load(this))
                    if (GameList.samePath(g.gameDir, target.getPath()) && g.nxOnly(this)) return p;
                return null;
            }
            return null;
        }
        String p = i.getStringExtra("game");
        return p != null && p.startsWith("/") ? p : null;
    }

    /**
     * The game's card when it can start now: its card (or a new one, saved, when its pack is found), a game this APK has, no save backup or restore working, a pack
     * that reads, is of this title and of this game build (PackCheck.blocking), has a RomFS for it and this version's shader library. null: Home asks (launch)
     */
    public static Game ready(Context c, File game, String id, boolean add) {
        if (Profile.missing(id, "This game") != null) return null;
        List<Game> list = Game.load(c);
        Game sibling = null;
        for (int i : GameList.matches(list, id, game.getPath(), Game.key(game.getPath(), id), Game::key)) {
            Game g = list.get(i);
            if (GameList.samePath(g.gameDir, game.getPath()))
                return Playable.pack(c, game, id, new File(g.packDir)) != null ? g : null;
            if (sibling == null) sibling = g;
        }
        // Equal builds can have different extra programs. Reuse a fitting pack, never the other copy's path.
        File packDir = Folders.packFor(c, game, id);
        Pack p = packDir == null ? null : Playable.pack(c, game, id, packDir);
        if (p == null && sibling != null) {
            packDir = new File(sibling.packDir);
            p = Playable.pack(c, game, id, packDir);
        }
        if (p == null) return null;
        Game g = new Game(id, p.name.isEmpty() ? id : p.name, game.getPath(), packDir.getPath());
        return add && sibling == null ? Game.put(c, g) : g;
    }

    private void byTitleId(String tid, boolean recent) {
        Game game = null;
        for (Game g : Game.load(this)) {
            if (g.titleId.equalsIgnoreCase(tid) && (game == null || recent && g.used > game.used)) game = g;
        }
        if (game != null) { byGame(game, recent); return; }
        new Thread(() -> {   // a Switch 2 Edition's own ID: its game's card, whose Play starts the version chosen there (program1 reads the files: off the main thread)
            Game card = null;
            for (Game g : Game.load(this)) if (Edition.offered(g) && tid.equalsIgnoreCase(Edition.program1(new File(g.gameDir)))) { card = g; break; }
            Game found = card;
            runOnUiThread(() -> {
                if (isFinishing()) return;
                if (found != null) byGame(found, recent);
                else if (recent) home(null);
                else fail(Tx.s(R.string.err_no_game_with_title_id) + tid + Tx.s(R.string.err_is_on_home_add_it) + getString(R.string.app_name) + " first, or send the game's file instead.");
            });
        }, "nx-frontend").start();
    }

    /** A card on the list: played when it can start now, else Home shows it (its Play says what is missing: a lost .nup offers to pick it again) */
    private void byGame(Game g, boolean recent) {
        File game = new File(g.gameDir);
        new Thread(() -> {
            boolean picked = PickedNup.is(this, g.gameDir);
            boolean missing = !NxPlayback.only(this, g.titleId, game) && (picked ? PickedNup.problem(this, game) != null : recent && !game.canRead());
            Game r = missing ? null : ready(this, game, g.titleId, true);
            // A prepared edition may be the only installed program. Its base pack is optional.
            boolean show = !recent || !missing && r == null && Edition.offered(g);
            dispatch(r, show ? game : null, null);
        }, "nx-frontend").start();
    }

    /** Use Home's Play flow for edition choice, missing folders and unfinished work, including from shortcuts. */
    private void dispatch(Game card, File game, String error) {
        boolean ask = card != null && (Edition.offered(card) || Folders.goneSave(this, card) != null || StartGame.buildsFirst(this, card));
        runOnUiThread(() -> {
            if (isFinishing()) return;
            if (error != null) fail(error);
            else if (card == null) home(game);
            else if (ask || PackUi.busy(card.titleId) || SaveWork.busy(card.saveId())) home(new File(card.gameDir));
            else {
                Game.touch(this, card);
                play(card);
            }
        });
    }

    private void play(Game g) {
        Intent from = getIntent();
        Intent play = new Intent(this, GameActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                .putExtra("title_id", g.titleId).putExtra("name", g.name).putExtra("game", g.gameDir).putExtra("pack", g.packDir);
        if (from.getComponent() != null && (getPackageName() + ".Launch").equals(from.getComponent().getClassName())) {
            Bundle extras = from.getExtras();
            // Frontends send either a string or a boolean. A typed getter warns on the other form.
            @SuppressWarnings("deprecation")
            Object request = extras == null ? null : extras.get(ProgramLaunch.RETURN_TO_FRONTEND);
            if ("true".equals(request) || Boolean.TRUE.equals(request)) play.putExtra(ProgramLaunch.RETURN_TO_FRONTEND, true);
        }
        startActivity(play);
        GameReturn.remember(this, g.titleId, g.name, g.gameDir, g.packDir);   // the app's icon goes back to this game while it runs
        finish();
    }

    /** Home, with the game when there is one (StartGame.fromFrontend: its card's Play, or the steps a picked game takes) */
    private void home(File game) {
        Intent h = new Intent(this, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        if (game != null) h.putExtra("frontend_game", game.getPath());
        startActivity(h);
        finish();
    }

    private void fail(String why) {
        new PadFocus.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert).setTitle(Tx.s(R.string.err_cannot_start_the_game)).setMessage(why)
                .setPositiveButton(android.R.string.ok, null).setOnDismissListener(d -> finish()).show();
    }
}
