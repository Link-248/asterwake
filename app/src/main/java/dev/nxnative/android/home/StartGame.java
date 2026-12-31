package dev.nxnative.android.home;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.FrontendLaunch;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.MainActivity;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.library.PackCheck;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.ComputeProgress;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameFile;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.PrepareText;
import dev.nxnative.android.library.SaveWork;
import dev.nxnative.android.library.ShaderState;
import dev.nxnative.android.play.GameReturn;
import dev.nxnative.android.play.ThorLowerScreen;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.prepare.PackUi;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;
import android.content.Intent;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;

/** Play from a game card, including any choices, warnings and work needed before the game starts. */
public final class StartGame {
    private final MainActivity a;

    public StartGame(MainActivity a) { this.a = a; }

    /** A game a frontend sent that needs the user (FrontendLaunch.ready): its card's Play says what is missing and offers the fix; a new game takes the steps of a picked one */
    public void fromFrontend(File game, int program) {
        if (!a.onHome()) a.page(false);
        a.refresh();   // FrontendLaunch may have added its card
        if (program > 0) {   // a running game asked for another of its programs, which is not ready (ProgramLaunch)
            if (a.needAccess(game)) return;
            Toast.makeText(a, Tx.s(R.string.home_program_needs_prepare), Toast.LENGTH_LONG).show();
            Ondevice.prepareProgram(a, game, program);
            return;
        }
        for (Game g : a.grid.games) if (GameList.samePath(g.gameDir, game.getPath())) { launch(g); return; }
        if (a.needAccess(game)) return;
        // Home keeps one card per game. A second ready copy can still be played without replacing that card.
        new Thread(() -> {
            Game ready = null;
            try { ready = FrontendLaunch.ready(a, game, Pack.playableIdOf(game), false); }
            catch (IOException e) { /* Add game explains what is missing. */ }
            Game card = ready;
            a.runOnUiThread(() -> {
                if (a.isFinishing() || a.isDestroyed()) return;
                if (card != null) launch(card);
                else a.addGames.gamePicked(game);
            });
        }, "nx-frontend").start();
    }

    void launchEarly(Game g) { startEarly.add(g.gameDir); launch(g); }

    public void launch(Game card) {
        launch(card, card);
    }

    private void launch(Game card, Game artCard) {
        if (!NxPlayback.appLocal(a, card) && a.addGames.needAccess()) return;
        if (Edition.offered(card) && !Edition.chosen(a, card.titleId)) {   // a set with a Switch 2 Edition: which program Play starts, asked once (the game page's switch changes it)
            Game c = card;
            String message = Tx.s(R.string.home_edition_choose);
            if (Nup.isNup(new File(card.gameDir))) message = Tx.s(R.string.game_experimental) + "\n\n" + message;
            new PadFocus.Builder(a).setTitle(card.name).setMessage(message)
                    .setPositiveButton(Tx.s(R.string.home_edition_choose_edition), (d, w) -> { Edition.set(a, c.titleId, true); launch(c, artCard); })
                    .setNegativeButton(Tx.s(R.string.home_edition_choose_switch), (d, w) -> { Edition.set(a, c.titleId, false); launch(c, artCard); }).show();
            return;
        }
        int program = 0;
        if (Edition.on(a, card.titleId) && Edition.offered(card)) {   // the card's edition switch: program 1 of its set, as a game of its own (Edition.forPlay)
            Game e = Edition.forPlay(a, card);
            if (e == null && Profile.curated(Edition.program1(new File(card.gameDir))) == null) {   // no pack and no profile of its own: the phone prepares it for the generic host
                Ondevice.prepareProgram(a, new File(card.gameDir), 1);
                return;
            }
            if (e == null) {
                Ui.explain(a, Tx.s(R.string.home_no_pack_for_the_switch), Tx.s(R.string.home_edition_needs_pack, Edition.name(card), Edition.program1(new File(card.gameDir))),
                        "Game: " + card.gameDir).setPositiveButton(android.R.string.ok, null).show();
                return;
            }
            card = e;
            program = 1;
        }
        Game g = Folders.repack(a, card);   // a remembered pack folder that is gone: the usual search instead
        File saveGone = Folders.goneSave(a, g);
        if (saveGone != null) { Folders.saveGoneDialog(a, g, saveGone); return; }
        String gone = a.gameChecks.gone(g);
        if (gone != null) {
            Ui.explain(a, Tx.s(R.string.home_game_file_gone), GameFile.goneText(new File(g.gameDir).getName()), gone)
                    .setPositiveButton(Tx.s(R.string.home_pick_it_again), (d, w) -> a.addGames.relink(g)).setNeutralButton(Tx.s(R.string.home_remove), (d, w) -> a.addGames.confirmRemove(g)).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            return;
        }
        String why = Profile.missing(g.titleId, g.name);
        if (why != null) { a.error(why); return; }
        if (SaveWork.busy(g.saveId())) { a.error(Tx.s(R.string.err_save_busy, g.name)); return; }
        if (PackUi.busy(g.titleId)) { a.error(Tx.s(R.string.err_pack_busy, g.name)); return; }
        File gd = new File(g.gameDir);
        boolean dump = NxPlayback.canPrepare(a, g.titleId, gd);
        Runnable pickPack = () -> a.pickPackFor(gd, g.titleId);
        Pack p;
        try {
            p = Pack.read(new File(g.packDir));
        } catch (IOException e) {
            if (dump) packProblem(g, Tx.s(R.string.home_this_game_has_no_pack_2), e.getMessage(), pickPack);
            else Ui.explain(a, Tx.s(R.string.home_no_pack_for_this_game), Tx.s(R.string.home_this_game_has_no_pack), e.getMessage() + "\nPack: " + g.packDir)
                    .setPositiveButton(android.R.string.ok, null).show();
            return;
        }
        if (startWhenUpdated(g, artCard, p.dir, gd)) return;
        // The pack's code must be of the game build in the folder (else the game crashes at once): a plain message, and Prepare again from the dump, instead of a
        // start that cannot work. A build this app has not been tested with (a pack made with Try anyway, or elsewhere) or another version's RomFS can still start:
        // Play anyway, after a warning
        String bad = PackCheck.blocking(a, p, gd);
        if (bad != null) {
            BuildCheck.Result b = NxPlayback.build(a, p, gd);
            boolean untested = p.unfinishedModule() == null && PackCheck.rewriting(a, p.dir, gd, p.titleId) == null
                    && (b.kind == BuildCheck.Kind.UNSUPPORTED || b.kind == BuildCheck.Kind.ROMFS);
            if (!untested) {
                int cut = bad.indexOf("\n\n");   // BuildCheck: the build IDs that differ follow the sentence
                packProblem(g, cut > 0 ? bad.substring(0, cut) : bad, cut > 0 ? bad.substring(cut + 2) : "", pickPack);
                return;
            }
            if (!playAnyway.contains(g.gameDir)) {
                Ui.explain(a, Tx.s(R.string.home_unsupported_game_version), b.message + "\n\n" + (b.kind == BuildCheck.Kind.UNSUPPORTED ? PrepareText.UNSUPPORTED_WARNING() : PrepareText.ANYWAY_WARNING()), b.detail + "\nPack: " + g.packDir)
                        .setPositiveButton(Tx.s(R.string.home_play_anyway), (d, w) -> { playAnyway.add(g.gameDir); launch(g, artCard); })
                        .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
                return;
            }
            android.util.Log.w("nxnative", g.titleId + ": Play anyway: " + b.kind + ": " + b.detail);
        }
        // The host loads <pack>/shaders/v-<its DMSH_VK_CHAIN>/dmsh_vk.lib: without it the game runs but draws nothing. Say so, and offer to prepare the shaders
        // (a dump) or another pack folder
        String lp = Pack.libraryProblem(new File(g.packDir), g.titleId);
        if (buildsFirst(a, g)) { askBuildFirst(g, artCard, program); return; }
        if (lp != null && Pack.shadersOnDemand(new File(g.packDir), g.titleId, Prefs.layerEnv(a, g.titleId))) {   // no library to play on, the shader layer builds what the game asks for as it runs: no question
            if (!Prefs.layerExplained(a, g.titleId)) {   // the first start of this game on demand: once, what to expect (Prefs.layerExplained)
                Prefs.markLayerExplained(a, g.titleId);
                new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_shaders_build_as_you_play)).setMessage(PrepareText.LAYER_FIRST_RUN())
                        .setPositiveButton(Tx.s(R.string.common_play), (d, w) -> start(g, artCard)).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
                return;
            }
            start(g, artCard);
            return;
        }
        if (lp != null && Pack.playableLibrary(new File(g.packDir), g.titleId) != null) {   // the older library plays while the update makes this version's (vka_shader.c lib_load)
            if (dump) Ondevice.autoCheck(a, gd, new File(g.packDir), g.titleId);
            start(g, artCard);
            return;
        }
        if (lp != null && GameSettings.layerOff(a, new File(g.packDir), g.titleId) == ShaderState.Off.SWITCH
                && Pack.libraryOf(new File(g.packDir)) == null) {   // only the player's switch keeps it from playing now: say so, and offer to turn it on
            AlertDialog.Builder b = new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_shaders_missing))
                    .setMessage(GameSettings.neededText(new File(g.packDir), g.titleId, ShaderState.Off.SWITCH, dump))
                    .setPositiveButton(Tx.s(R.string.home_turn_on_and_play), (d, w) -> { Setting.SHADERS_WHILE_PLAYING.set(a, g.titleId, true); a.refresh(); launch(g, artCard); })
                    .setNegativeButton(Tx.s(R.string.common_cancel), null);
            if (dump) b.setNeutralButton(Tx.s(R.string.common_prepare), (d, w) -> Ondevice.prepareNow(a, gd, false));
            else b.setNeutralButton(Tx.s(R.string.home_pick_pack_folder), (d, w) -> pickPack.run());
            b.show();
            return;
        }
        if (lp != null) {
            AlertDialog.Builder b = new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_shaders_missing))
                    .setMessage((dump ? Ondevice.shadersText(new File(g.packDir), g.titleId) : Tx.s(R.string.home_without_them_the_game_draws))
                            + "\n\n" + lp)
                    .setNeutralButton(Tx.s(R.string.home_pick_pack_folder), (d, w) -> pickPack.run()).setNegativeButton(Tx.s(R.string.common_cancel), null);
            if (dump) b.setPositiveButton(Tx.s(R.string.common_prepare), (d, w) -> Ondevice.prepareNow(a, gd, false));
            else b.setPositiveButton(Tx.s(R.string.home_start_anyway), (d, w) -> start(g, artCard));
            b.show();
            return;
        }
        start(g, artCard);
    }

    /**
     * After an app update the service brings each game's code up to date by itself. The old code plays until the new one goes in, a moment in which the pack cannot start.
     * Play in that moment says so and starts the game when the code is there. false: this pack's code is not being replaced
     */
    private boolean startWhenUpdated(Game g, Game artCard, File pack, File gd) {
        Job job = PackCheck.updating(a, pack, gd, g.titleId);
        if (job == null) return false;
        AlertDialog d = new PadFocus.Builder(a).setTitle(g.name).setMessage(Tx.s(R.string.home_update_then_start) + "\n\n" + job.summary(false))
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        a.grid.workUi.postDelayed(new Runnable() {
            @Override public void run() {
                if (!d.isShowing() || a.isFinishing()) return;
                Job now = PackCheck.updating(a, pack, gd, g.titleId);
                if (now != null) {
                    d.setMessage(Tx.s(R.string.home_update_then_start) + "\n\n" + now.summary(false));
                    a.grid.workUi.postDelayed(this, 1000);
                    return;
                }
                d.dismiss();
                if (a.resumed()) launch(g, artCard);   // (done, or it stopped: then launch says why); never over another app
            }
        }, 1000);
        return true;
    }

    /** The games Start anyway was chosen for in this process (buildsFirst): asked once per launcher start, not at every Play */
    private static final java.util.Set<String> startEarly = java.util.concurrent.ConcurrentHashMap.newKeySet();

    /**
     * Whether Play asks before it starts this game: it could start, but not everything it draws with was built once (ComputeProgress.builtOnce), and this phone can build it. Every
     * game builds all of it before its first play; an earlier start is the player's choice, after a warning. Reads files
     */
    public static boolean buildsFirst(android.content.Context c, Game g) {
        File pack = new File(g.packDir);
        if ("fake".equals(BuildConfig.NX_PACK_ENGINE) || startEarly.contains(g.gameDir) || ComputeProgress.builtOnce(c, pack, g.titleId)) return false;
        if (PackCheck.olderWhileBuilding(c, pack, new File(g.gameDir), g.titleId) != null) return false;   // an update builds the new shaders: the old ones play
        boolean plays = Pack.libraryBlock(pack, g.titleId, Prefs.layerEnv(c, g.titleId)) == null || Pack.playableLibrary(pack, g.titleId) != null;
        return plays && (NxPlayback.canPrepare(c, g.titleId, new File(g.gameDir)) || Ondevice.gpuRecheck(c, g) != null);   // (also from an NX copy, turned back first)
    }

    /** What is not built yet and what an early start costs: Build shaders (the preparation, or its progress when it runs already), Start anyway, or Cancel */
    private void askBuildFirst(Game g, Game artCard, int program) {
        File pack = new File(g.packDir);
        Profile profile = Pack.profileFor(pack, g.titleId);
        ComputeProgress made = Pack.libraryProblem(pack, g.titleId) != null ? null : ComputeProgress.forBuild(a, g.titleId, profile == null ? null : profile.buildKey);
        String left = made != null && made.measures() && made.share() >= 0 ? Tx.s(R.string.home_built_so_far, made.percent()) : "";
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_not_all_built)).setMessage(Tx.s(R.string.home_build_first) + (left.isEmpty() ? "" : "\n\n" + left))
                .setPositiveButton(Tx.s(R.string.prepare_build_shaders), (d, w) -> Ondevice.buildFirst(a, g, program))
                .setNeutralButton(Tx.s(R.string.home_start_anyway), (d, w) -> {
                    startEarly.add(g.gameDir);
                    Prefs.markLayerExplained(a, g.titleId);   // (this question said it)
                    launch(g, artCard);
                }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** The games Play anyway was chosen for in this process (an untested game version): asked once per launcher start, not at every Play */
    private static final java.util.Set<String> playAnyway = new java.util.HashSet<>();

    /** A pack that cannot run with this game folder: why (its technical part in Details), then Prepare again from the dump (the default), or another pack folder */
    private void packProblem(Game g, String why, String detail, Runnable pickPack) {
        File gd = new File(g.gameDir);
        boolean dump = NxPlayback.canPrepare(a, g.titleId, gd);
        AlertDialog.Builder b = Ui.explain(a, g.name, why,
                        (detail.isEmpty() ? "" : detail + "\n") + "Pack: " + g.packDir)
                .setNegativeButton(Tx.s(R.string.common_cancel), null).setNeutralButton(Tx.s(R.string.home_pick_pack_folder), (d, w) -> pickPack.run());
        if (dump) b.setPositiveButton(Tx.s(R.string.common_prepare_again), (d, w) -> Ondevice.prepareNow(a, gd, false));
        b.show();
    }

    private void start(Game g, Game artCard) {
        a.leavingForPlay();
        Ondevice.playTakesLead(a);   // a running shader check stops and waits at the front of the line; the game does not wait for it
        Game.touch(a, g.titleId.equals(artCard.titleId) ? g : artCard);   // a paired edition starts its own pack from the application's card
        Intent intent = new Intent(a, GameActivity.class).putExtra("title_id", g.titleId).putExtra("name", g.name).putExtra("game", g.gameDir).putExtra("pack", g.packDir);
        if (ThorLowerScreen.presentationDisplay(a) != null && Setting.LOWER_SCREEN.get(a) == Prefs.LOWER_COVER) {
            intent.putExtra(ThorLowerScreen.COVER_TITLE, artCard.titleId).putExtra(ThorLowerScreen.COVER_PACK, artCard.packDir);
        }
        if (a.getIntent().getBooleanExtra("no_pause", false)) intent.putExtra("no_pause", true);
        GameReturn.remember(a, g.titleId, g.name, g.gameDir, g.packDir);   // the app's icon goes back to this game while it runs
        a.startActivity(intent);
    }
}
