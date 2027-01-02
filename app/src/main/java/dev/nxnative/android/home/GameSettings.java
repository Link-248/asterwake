package dev.nxnative.android.home;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.MainActivity;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.controllers.PadMapUi;
import dev.nxnative.android.devices.GpuGl;
import dev.nxnative.android.devices.NpuSettings;
import dev.nxnative.android.library.Covers;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameMeta;
import dev.nxnative.android.library.LayerDir;
import dev.nxnative.android.library.LayerGuard;
import dev.nxnative.android.library.LayerPending;
import dev.nxnative.android.library.LayerStatus;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.library.PrepareText;
import dev.nxnative.android.library.ShaderLibs;
import dev.nxnative.android.library.ShaderState;
import dev.nxnative.android.options.AdvancedPage;
import dev.nxnative.android.options.LinkPlay;
import dev.nxnative.android.options.StickUi;
import dev.nxnative.android.play.ThorLowerScreen;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.prepare.PackUi;
import dev.nxnative.android.settings.AdvancedSettings;
import dev.nxnative.android.settings.DlssTune;
import dev.nxnative.android.settings.DrsSlider;
import dev.nxnative.android.settings.GameLanguage;
import dev.nxnative.android.settings.GameUpscaler;
import dev.nxnative.android.settings.GpuDriver;
import dev.nxnative.android.settings.Languages;
import dev.nxnative.android.settings.FrameLimit;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.settings.Readiness;
import dev.nxnative.android.settings.Recommend;
import dev.nxnative.android.settings.RenderLabels;
import dev.nxnative.android.settings.ResPresets;
import dev.nxnative.android.settings.SceneRes;
import dev.nxnative.android.settings.ScreenShape;
import dev.nxnative.android.settings.SettingLabels;
import dev.nxnative.android.settings.TimeOfDay;
import dev.nxnative.android.ui.AppVolume;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.StepSlider;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;
import android.icu.text.MeasureFormat;
import android.icu.util.Measure;
import android.icu.util.MeasureUnit;
import android.text.InputType;
import android.view.View;
import android.view.ViewGroup;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * A game's page (MainActivity.gameSettings: ⋯ on its card, or a long press; Back returns to Home): the game's name with Play, then tabs. **Performance** is the game's
 * settings for speed and picture: resolution, upscaler, frame rate cap, GPU driver and the testers' settings; **Game** the profile's options, Game language and
 * controls. All are stored per title ID (Prefs.gameKey,
 * GpuDriver.choice). Each starts as "Default", which follows the main screen's Settings (global), or this phone's recommendation (Recommend); a value set here wins
 * for this game only. The in-game panel's frame rate cap is this game's too. GameActivity reads them at start. **Saves** and **Storage** are the game's
 * actions (GameFilesPage.gameTab).
 * <p>
 * Performance: a chip with the GPU and the driver the game starts with, Recommended / Custom where the profile recommends settings for this phone, then the
 * sections Picture, Speed and Advanced; Game has Game options and Controls. A phone shows them one under the other, Advanced folded; a wide window (an unfolded foldable, a
 * tablet, landscape) shows a rail of the sections at the left and the one picked at the right. A row is one line of title over a line that says its value (a
 * switch's line says what its state does: Ui.Setting.says).
 */
public final class GameSettings {
    private GameSettings() {}

    static final String PERFORMANCE = "performance", GAME = "game", SAVES = "saves", STORAGE = "storage";

    /** The tab, the section the rail shows on a wide window, and whether Advanced is open on a narrow one: kept while the app runs, so the page built again after a choice keeps its place */
    private static final String WORK = "work";   // the page of a game that is getting ready (GroupsWork)
    private static String tab = PERFORMANCE;
    private static boolean fromWork;   // Home opened that page: the way back leads over it
    private static String shown = "picture";
    private static boolean advancedOpen;
    private static boolean custom;   // the player picked Custom while nothing was changed yet (else the choice follows the changed count)
    private static String customFor;

    /** Opens a game's page (a tap on its tile) at its first tab */
    public static void open(MainActivity a, Game g) {
        Profile.pack(g.titleId, g.packDir);
        fromWork = false;
        tab = Profile.missing(g.titleId, g.name) == null ? PERFORMANCE : SAVES;   // a game this app has no profile for has no settings
        a.gameSettings(g);
    }

    /** The large page of a game that is getting ready, from Home */
    public static void openWork(MainActivity a, Game g) {
        Profile.pack(g.titleId, g.packDir);
        fromWork = true;
        tab = WORK;
        a.gameSettings(g);
    }

    /** The same from the game's own page */
    static void work(MainActivity a) {
        tab = WORK;
        a.gameSettingsTop();
    }

    /**
     * An optional shader update (Pack.shaderUpdateAvailable): this app version makes its games' shaders in a newer way; the game plays with the ones it has until the player
     * updates them. Shown on every tab of the game's page, under the tabs. When the older library is one the shader layer covers (Pack.shaderUpdateOptional) it is a small
     * row the player can dismiss (kept per game and shader library version, Prefs.shaderUpdateDismissed): the game plays now and what the library lacks is built while it
     * runs. Otherwise (an older ABI's library, other shader tables, a game the layer does not serve, the layer switched off) the card as before, with no way to hide it
     */
    private static void shaderUpdateCard(MainActivity a, LinearLayout content, Game g, Runnable again) {
        // (a .nup picked in place has a stand-in path with nothing at it: PickedNup; a game file that is gone shows as such on its card)
        if (Profile.of(g.titleId) == null || !PickedNup.is(a, g.gameDir) && !new File(g.gameDir).exists()
                && !NxPlayback.only(a, g.titleId, new File(g.gameDir))) return;
        if (Ondevice.sampling(new File(g.packDir))) { shaderCheckCard(a, content, g, again); return; }   // the quick check runs or waits: its card (progress, Skip) is the page's shader state
        if (Pack.shadersOnDemand(new File(g.packDir), g.titleId, Prefs.layerEnv(a, g.titleId))) { shadersOnDemandRow(a, content, g, again); return; }
        if (shadersNeeded(new File(g.packDir), g.titleId)) { shadersNeededRow(a, content, g, again); return; }
        // an older library the layer fills: nothing is "old" to the player, the game plays and builds what it lacks; the same row as a game with no library (Build all, the switch)
        // (not when this version's sample declined that library and a dump can rebuild it: then the update card below if no automatic delta starts)
        boolean canPrepare = NxPlayback.canPrepare(a, g.titleId, new File(g.gameDir));
        boolean stale = canPrepare && Pack.shadersKnownStale(new File(g.packDir), g.titleId);
        // A candidate normally plays through the layer. Offer Check again before that row ends the card.
        if (canPrepare && !stale && Ondevice.sampleSkipHolds(new File(g.packDir))
                && Pack.sampledKeepCandidate(new File(g.packDir), g.titleId, Prefs.layerEnv(a, g.titleId)) != null) shaderCheckSkippedRow(a, content, g, again);
        if (!stale && Pack.shaderLayerFills(new File(g.packDir), g.titleId, Prefs.layerEnv(a, g.titleId))) { shadersOnDemandRow(a, content, g, again); return; }
        if (Ondevice.verifyText(new File(g.packDir)) != null) { keptVerifyRow(a, content, g, again); return; }   // a kept library whose played shaders the launcher verifies, or verified
        if (!canPrepare) { olderShadersRow(a, content, g, again); return; }   // the update is made on the phone from a dump only
        if (!Pack.shaderUpdateAvailable(new File(g.packDir), g.titleId)) return;
        boolean optional = Pack.shaderUpdateOptional(new File(g.packDir), g.titleId, Prefs.layerEnv(a, g.titleId));
        // one small row for every older library the game plays on (same ABI and inputs, or another ABI or tables the host still plays): never a big card that stays on top.
        // Not now hides the offer on the page and tile for this shader library version. Storage › Prepare again can still build it.
        if (Prefs.shaderUpdateDismissed(a, g.titleId, BuildConfig.NX_DMSH_VK_CHAIN)) return;
        LinearLayout card = Ui.add(content, Ui.card(a), 12);
        card.setPadding(Ui.dp(a, 14), Ui.dp(a, 12), Ui.dp(a, 14), Ui.dp(a, 12));
        boolean fills = Pack.shaderLayerFills(new File(g.packDir), g.titleId, Prefs.layerEnv(a, g.titleId));   // the layer builds what the older library lacks: a small row, Play never held
        card.addView(Ui.text(a, fills ? PrepareText.OLDER_LAYER_TITLE() : Tx.s(R.string.game_shaders_can_be_updated), 14, R.color.bn_text, 700));
        TextView t = Ui.add(card, Ui.small(a, fills ? PrepareText.olderLayerText(optional, true)
                : Tx.s(R.string.game_older_shaders_update_text)), 4);
        t.setTextSize(12);
        // the buttons sit one under the other: side by side "Update shaders" was cut to "Update sh"
        LinearLayout b = Ui.add(card, new LinearLayout(a), 8);
        b.setOrientation(LinearLayout.VERTICAL);
        b.addView(Ui.action(a, 0, Tx.s(R.string.game_update_shaders), Ui.Kind.TONAL, v -> Ui.explain(a, Tx.s(R.string.game_update_shaders_2),
                Tx.s(R.string.game_this_makes_the_whole_shader), null)
                .setPositiveButton(Tx.s(R.string.game_update_shaders), (d, w) -> a.updateShaders(g)).setNegativeButton(Tx.s(R.string.common_cancel), null).show()),
                new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = Ui.dp(a, 6);
        b.addView(Ui.action(a, 0, Tx.s(R.string.game_not_now), Ui.Kind.QUIET, v -> { Prefs.dismissShaderUpdate(a, g.titleId, BuildConfig.NX_DMSH_VK_CHAIN); again.run(); }), lp);
    }

    /**
     * The quick shader check of this game (Ondevice.sampledKeep) runs or waits in the line: a card under the tabs with its state line (the same words as the tile's ring),
     * a bar, and Skip. The game is playable meanwhile. The card follows the check every 2 s while the page shows and builds the page again when the check ends or moves
     */
    private static void shaderCheckCard(MainActivity a, LinearLayout content, Game g, Runnable again) {
        File pack = new File(g.packDir);
        LinearLayout card = Ui.add(content, Ui.card(a), 12);
        card.setPadding(Ui.dp(a, 14), Ui.dp(a, 12), Ui.dp(a, 14), Ui.dp(a, 12));
        card.addView(Ui.text(a, Tx.s(R.string.game_check_title), 14, R.color.bn_text, 700));
        Ondevice.SampleView first = Ondevice.sampleView(pack);
        TextView line = Ui.add(card, Ui.small(a, first == null ? "" : first.text), 4);
        line.setTextSize(12);
        TextView detail = Ui.add(card, Ui.small(a, first == null ? "" : first.detail), 2);
        detail.setTextSize(12);
        detail.setVisibility(detail.getText().length() == 0 ? View.GONE : View.VISIBLE);
        ProgressBar bar = Ui.progress(a);
        bar.setMax(1000);
        Ui.add(card, bar, 8, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Ui.dp(a, 8)));
        Ui.add(card, Ui.small(a, Tx.s(R.string.game_check_text)), 8).setTextSize(12);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = Ui.dp(a, 8);
        card.addView(Ui.action(a, 0, Tx.s(R.string.game_check_skip), Ui.Kind.QUIET, v -> { Ondevice.sampleSkip(a, pack); again.run(); }), lp);
        final String sig = Ondevice.sampleSignature();
        final boolean[] on = {true};
        Runnable tick = new Runnable() {
            @Override public void run() {
                if (!on[0] || !card.isAttachedToWindow()) return;
                if (!Ondevice.sampleSignature().equals(sig) || !Ondevice.sampling(pack)) { again.run(); return; }   // it ended, was skipped or moved in the line
                Ondevice.SampleView v = Ondevice.sampleView(pack);
                if (v != null) {
                    line.setText(v.text);
                    detail.setText(v.detail);
                    detail.setVisibility(v.detail.isEmpty() ? View.GONE : View.VISIBLE);
                    bar.setIndeterminate(v.running && v.bar == 0);
                    bar.setProgress(v.bar);
                }
                card.postDelayed(this, 2000);
            }
        };
        card.addOnAttachStateChangeListener(new View.OnAttachStateChangeListener() {
            @Override public void onViewAttachedToWindow(View v) { on[0] = true; card.postDelayed(tick, 2000); }
            @Override public void onViewDetachedFromWindow(View v) { on[0] = false; card.removeCallbacks(tick); }
        });
        if (first != null) { bar.setIndeterminate(first.running && first.bar == 0); bar.setProgress(first.bar); }
    }

    /**
     * The library the game plays is one kept for this version and the launcher verifies its played shaders while no game runs (Ondevice.verifyPump): one small row, "Shaders"
     * with "Checking shaders in the background: N left" while it runs, "Shaders checked" once none are left (Ondevice.verifyText). It follows the verify every 2 s while the page
     * shows and builds the page again when the verify ends
     */
    private static void keptVerifyRow(MainActivity a, LinearLayout content, Game g, Runnable again) {
        File pack = new File(g.packDir);
        LinearLayout one = Ui.add(content, Ui.listCard(a), 8);
        Ui.Setting row = new Ui.Setting(a, "🔎", Tx.s(R.string.game_shaders), null).value(Ondevice.verifyText(pack));
        one.addView(row.view);
        if (!Ondevice.verifying(pack)) return;   // a completed check needs no progress timer
        Runnable tick = new Runnable() {
            @Override public void run() {
                if (!one.isAttachedToWindow()) return;
                if (!Ondevice.verifying(pack)) { again.run(); return; }
                row.value(Ondevice.verifyText(pack));
                one.postDelayed(this, 2000);
            }
        };
        one.addOnAttachStateChangeListener(new View.OnAttachStateChangeListener() {
            @Override public void onViewAttachedToWindow(View v) { one.postDelayed(tick, 2000); }
            @Override public void onViewDetachedFromWindow(View v) { one.removeCallbacks(tick); }
        });
    }

    /** A skipped check (Ondevice.sampleSkipHolds): one small row says so and offers Check again; the 7 days' memory is the check's own (SampleQueue.skipped) */
    private static void shaderCheckSkippedRow(MainActivity a, LinearLayout content, Game g, Runnable again) {
        LinearLayout one = Ui.add(content, Ui.listCard(a), 8);
        one.addView(new Ui.Setting(a, "🔎", Tx.s(R.string.game_check_skipped_title), v -> { Ondevice.sampleAgain(a, new File(g.gameDir), new File(g.packDir), g.titleId); again.run(); })
                .value(Tx.s(R.string.game_check_skipped_text)).chevron(a).view);
    }

    /**
     * The game starts with no shader library to play on and builds its shaders while it runs (Pack.shadersOnDemand): a small dismissible row, like the optional update's,
     * "Shaders: built while playing (N built)" (N: the layer's built.tsv ok rows, LayerPending.built), with the switch Shaders while playing, Build all (Prepare
     * shaders for the whole set, with its time; only for a game the app can prepare, a dump or .nup with its code) and Import a library (a dmsh_vk.lib built on a
     * computer, PackUi.importLibraryPick). Not now folds it into one line until the shader library version changes (Prefs.shaderUpdateDismissed): the state stays in view,
     * and a tap opens it again. Play is never held back
     */
    private static void shadersOnDemandRow(MainActivity a, LinearLayout content, Game g, Runnable again) {
        File layer = new File(new File(g.packDir, "shaders"), LayerDir.NAME);
        int built = LayerPending.built(layer, BuildConfig.NX_DMSH_VK_CHAIN);
        boolean dump = NxPlayback.canPrepare(a, g.titleId, new File(g.gameDir));
        // the layer past its quota at the last run (LayerWatch's note, checked against the free space now): no more shaders are built until there is room; never folded away
        long[] full = LayerGuard.full(layer, BuildConfig.NX_DMSH_VK_CHAIN, -1);
        // The layer builds what a game lacks while it plays, so this is one small row (not a card on top of the page): its value says how many are built, a tap opens the
        // switch, Build all and Import a library
        LinearLayout one = Ui.add(content, Ui.listCard(a), 8);
        Ui.Setting row = new Ui.Setting(a, "🔨", Tx.s(R.string.game_shaders), v -> shadersDialog(a, g, dump, again)).chevron(a);
        row.value(full != null ? LayerStatus.storageText(full[0], full[1], false, dump) : Tx.n(R.plurals.game_n_built_while_you_play, (int) Math.min(built, Integer.MAX_VALUE), built));
        one.addView(row.view);
    }

    /** The shader row's choices: the Shaders while playing switch, Build all (a dump or .nup the phone can prepare) and Import a library */
    private static void shadersDialog(MainActivity a, Game g, boolean dump, Runnable again) {
        boolean on = Setting.SHADERS_WHILE_PLAYING.get(a, g.titleId);
        Profile prof = Pack.profileFor(new File(g.packDir), g.titleId);
        java.util.List<String> items = new java.util.ArrayList<>();
        // (what the switch does is part of its row: Android shows no list in a dialog that has a message)
        items.add(on ? Tx.s(R.string.game_shaders_while_playing_on_turn) + "\n" + Tx.s(R.string.game_shaders_the_game_lacks_are)
                : Tx.s(R.string.game_shaders_while_playing_off_turn) + "\n" + Tx.s(R.string.game_off_a_game_without_a));
        if (dump) items.add(PrepareText.buildAllLabel(ShaderLibs.minutesText(prof != null ? prof.shaderTotal : 0)));
        items.add(Tx.s(R.string.game_import_a_library));
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_shaders))
                .setItems(items.toArray(new String[0]), (d, w) -> {
                    if (w == 0) { Setting.SHADERS_WHILE_PLAYING.set(a, g.titleId, !on); again.run(); }
                    else if (dump && w == 1) a.prepareShaders(g);
                    else PackUi.importLibraryPick(a, g, again);
                }).setNegativeButton(Tx.s(R.string.common_close), null).show();
    }

    /**
     * A game the phone cannot prepare (not a dump or .nup with its code) that plays on an older shader library (ShaderLibs.playable): the
     * update cannot be made here, so the row says where it comes from (a computer) and offers Import a library; dismissible as the optional update's row
     */
    private static void olderShadersRow(MainActivity a, LinearLayout content, Game g, Runnable again) {
        File pd = new File(g.packDir);
        if (Pack.libraryProblem(pd, g.titleId) == null || Pack.playableLibrary(pd, g.titleId) == null) return;
        if (Prefs.shaderUpdateDismissed(a, g.titleId, BuildConfig.NX_DMSH_VK_CHAIN)) return;
        LinearLayout card = Ui.add(content, Ui.card(a), 12);
        card.setPadding(Ui.dp(a, 14), Ui.dp(a, 12), Ui.dp(a, 14), Ui.dp(a, 12));
        boolean fills = Pack.shaderLayerFills(pd, g.titleId, Prefs.layerEnv(a, g.titleId));
        card.addView(Ui.text(a, fills ? PrepareText.OLDER_LAYER_TITLE() : Tx.s(R.string.game_shaders_of_an_older_version), 14, R.color.bn_text, 700));
        TextView t = Ui.add(card, Ui.small(a, fills ? PrepareText.olderLayerText(Pack.shaderUpdateOptional(pd, g.titleId, Prefs.layerEnv(a, g.titleId)), false) : PrepareText.OLDER_NO_DUMP()), 4);
        t.setTextSize(12);
        LinearLayout b = Ui.add(card, Ui.row(a), 8);
        b.addView(Ui.action(a, 0, Tx.s(R.string.game_import_a_library), Ui.Kind.TONAL, v -> PackUi.importLibraryPick(a, g, again)), Ui.weight());
        LinearLayout.LayoutParams lp = Ui.weight();
        lp.setMarginStart(Ui.dp(a, 8));
        b.addView(Ui.action(a, 0, Tx.s(R.string.game_not_now), Ui.Kind.QUIET, v -> { Prefs.dismissShaderUpdate(a, g.titleId, BuildConfig.NX_DMSH_VK_CHAIN); again.run(); }), lp);
    }

    /**
     * Whether the game's pack is complete but lacks this APK's shader library and has none the host plays (no older one of a playable ABI, none from before the ABI
     * field), and the shader layer does not build them as it plays: Play then waits for shaders (MainActivity's "Shaders needed")
     */
    private static boolean shadersNeeded(File pd, String titleId) {
        try {
            if (Pack.read(pd).unfinishedModule() != null) return false;   // the card says the pack needs preparing: that comes first
        } catch (java.io.IOException e) {
            return false;
        }
        File own = Pack.libraryOf(pd), plays = Pack.playableLibrary(pd, titleId);
        return Pack.libraryProblem(pd, titleId) != null && (own != null && !own.equals(plays) || plays == null);
    }

    /**
     * "Shaders needed" on the game's page (not dismissible: Play waits for it): why (ShaderState.neededText, the same words as the card's Why?), the switch Shaders while
     * playing when it is what keeps the game from playing now, Prepare shaders for a game the app can prepare, and Import a library
     */
    private static void shadersNeededRow(MainActivity a, LinearLayout content, Game g, Runnable again) {
        File pd = new File(g.packDir);
        boolean dump = NxPlayback.canPrepare(a, g.titleId, new File(g.gameDir));
        ShaderState.Off off = layerOff(a, pd, g.titleId);
        LinearLayout card = Ui.add(content, Ui.card(a), 12);
        card.setPadding(Ui.dp(a, 14), Ui.dp(a, 12), Ui.dp(a, 14), Ui.dp(a, 12));
        card.addView(Ui.text(a, Tx.s(R.string.game_shaders_needed), 14, R.color.bn_text, 700));
        TextView t = Ui.add(card, Ui.small(a, neededText(pd, g.titleId, off, dump)), 4);
        t.setTextSize(12);
        if (off == ShaderState.Off.SWITCH && Pack.libraryOf(pd) == null) {
            LinearLayout sw = Ui.add(card, Ui.listCard(a), 8);
            sw.addView(layerSwitch(a, g, again).view);
        }
        LinearLayout b = Ui.add(card, Ui.row(a), 8);
        if (dump) b.addView(Ui.action(a, 0, Tx.s(R.string.common_prepare_shaders), Ui.Kind.TONAL, v -> a.prepareShaders(g)), Ui.weight());
        LinearLayout.LayoutParams lp = Ui.weight();
        if (b.getChildCount() > 0) lp.setMarginStart(Ui.dp(a, 8));
        b.addView(Ui.action(a, 0, Tx.s(R.string.game_import_a_library), dump ? Ui.Kind.QUIET : Ui.Kind.TONAL, v -> PackUi.importLibraryPick(a, g, again)), lp);
    }

    /** Game settings › Shaders while playing (Setting.SHADERS_WHILE_PLAYING), for a title the layer covers: the page is built again, Play's state changes with it */
    private static Ui.Setting layerSwitch(MainActivity a, Game g, Runnable again) {
        return new Ui.Setting(a, "🔨", Tx.s(R.string.game_shaders_while_playing), null).toggle(a, Setting.SHADERS_WHILE_PLAYING.get(a, g.titleId), (x, on) -> { Setting.SHADERS_WHILE_PLAYING.set(a, g.titleId, on); again.run(); })
                .says(Tx.s(R.string.game_shaders_the_game_lacks_are_2), Tx.s(R.string.game_off_a_game_without_a_2));
    }

    /**
     * Why the shader layer does not let this game play with no library (ShaderState.layerOff): its title, the player's switch (Setting.SHADERS_WHILE_PLAYING), a line of its own
     * (Prefs.gameEnv), or no folder to build in (ShaderLibs.layerWritable)
     */
    public static ShaderState.Off layerOff(android.content.Context c, File dir, String titleId) {
        return ShaderState.layerOff(titleId, Setting.SHADERS_WHILE_PLAYING.get(c, titleId), Setting.EXTRA_LINES.get(c, titleId), ShaderLibs.layerWritable(dir, ShaderLibs.tempOf(titleId)));
    }

    /** The "Shaders needed" text of a pack with no library the game plays (ShaderState.neededText; the card's Why? and the page's row): dump: Prepare can start from the game's file */
    public static String neededText(File dir, String titleId, ShaderState.Off off, boolean dump) {
        Profile p = Profile.of(titleId);
        return ShaderState.neededText(off, Pack.libraryOf(dir) != null, dump, ShaderLibs.minutesText(p == null ? 0 : p.shaderTotal));
    }

    /** A controller's L1 / R1: the next (+1) or previous (-1) tab of the game's page; false at the ends */
    public static boolean stepTab(Game g, int delta) {
        String[] keys = keys(Profile.missing(g.titleId, g.name) == null);
        int cur = Math.max(0, Arrays.asList(keys).indexOf(tab));
        int next = cur + delta;
        if (next < 0 || next >= keys.length) return false;
        tab = keys[next];
        return true;
    }

    /** One section of the page: its rail entry and label, its card of rows, and a small line under the card */
    private static final class Section {
        final String key, emoji, label;
        final LinearLayout rows;
        final List<String> titles = new ArrayList<>();
        String info;

        Section(MainActivity a, String key, String emoji, String label) { this.key = key; this.emoji = emoji; this.label = label; rows = Ui.listCard(a); }

        boolean empty() { return rows.getChildCount() == 0; }

        Ui.Setting add(Ui.Setting s) { rows.addView(s.view); titles.add(s.title.getText().toString()); return s; }
    }

    /** How long a game was played, in the words of the phone's language */
    static String playedTime(android.content.Context c, long played) {
        long minutes = played / 60_000;
        MeasureFormat time = MeasureFormat.getInstance(c.getResources().getConfiguration().getLocales().get(0), MeasureFormat.FormatWidth.SHORT);
        return minutes >= 60
                ? time.formatMeasures(new Measure(minutes / 60, MeasureUnit.HOUR), new Measure(minutes % 60, MeasureUnit.MINUTE))
                : time.formatMeasures(minutes > 0 ? new Measure(minutes, MeasureUnit.MINUTE) : new Measure(played / 1_000, MeasureUnit.SECOND));
    }

    /** Builds the page into content (Ui.page's column); again builds it once more after a choice (keeping the place), close returns to Home */
    private static String[] keys(boolean all) {
        return Ui.groups() ? GroupsGame.keys(all) : all ? new String[] {PERFORMANCE, GAME, SAVES, STORAGE} : new String[] {SAVES, STORAGE};
    }

    public static void build(MainActivity a, LinearLayout outer, Game card, Runnable again, Runnable close) {
        Game g = Edition.settings(a, card);   // the version Play starts: its settings, its shaders. The card keeps the name, the files and the saves
        String id = g.titleId;
        if (!id.equals(customFor)) { customFor = id; custom = Prefs.customPicked(a, id); }
        boolean wide = a.getResources().getConfiguration().screenWidthDp >= 600;
        String missing = Profile.missing(id, g.name);
        String[] keys = keys(missing == null);
        boolean grouped = Ui.groups();
        String[] labels = missing == null ? new String[] {Tx.s(R.string.game_performance), Tx.s(R.string.game_game), Tx.s(R.string.game_saves), Tx.s(R.string.game_storage)} : new String[] {Tx.s(R.string.game_saves), Tx.s(R.string.game_storage)};
        NxPlayback.Source nxSource = NxPlayback.source(a, card);
        boolean convertible = NxPlayback.canConvert(a, card);
        if (convertible || nxSource != NxPlayback.Source.ORIGINAL) labels[labels.length - 1] += " · NX";
        boolean playNx = nxSource == NxPlayback.Source.NX;
        if (grouped && tab.equals(WORK) && Ondevice.working(card)) {
            Runnable sections = () -> { tab = keys[0]; a.gameSettingsTop(); };
            GroupsGame.show(a, outer, card, new GroupsWork(a, card, !GroupsHome.needsPreparing(card), sections, fromWork ? close : sections));
            return;
        }
        int t = Math.max(0, Arrays.asList(keys).indexOf(tab));
        tab = keys[t];
        final LinearLayout content;
        boolean hasRecommendations = Recommend.hasRecommendations(Prefs.recStates(a, id));
        if (grouped) {
            boolean back = missing == null && hasRecommendations && Recommend.changedCount(Prefs.recStates(a, id)) > 0;
            content = GroupsGame.page(a, outer, card, keys, t, k -> { tab = keys[k]; a.gameSettingsTop(); }, missing != null ? null : nxSource == NxPlayback.Source.ORIGINAL ? Tx.s(R.string.common_play) : playLabel(playNx),
                    R.string.game_use_recommended, back ? () -> recommended(a, g, again) : null, () -> { if (fromWork && Ondevice.working(card)) work(a); else close.run(); }).pane;
        }
        else if (wide) content = split(a, outer, card, missing == null, keys, labels, t, close, playNx);
        else {
            topBar(a, outer, card, missing == null, close, playNx);
            Ui.add(outer, Ui.tabs(a, labels, t, k -> { tab = keys[k]; a.gameSettingsTop(); }), 4);
            content = outer;
        }
        if (missing != null) Ui.add(content, Ui.small(a, missing), 12);
        if (tab.equals(STORAGE)) a.nx.nxPlaybackCard(content, card, nxSource, convertible);
        if (tab.equals(PERFORMANCE) && grouped) GroupsNx.offer(a, content, card);
        else if (tab.equals(PERFORMANCE) && convertible)
            a.nx.nxAdvice(content, card, () -> { tab = STORAGE; a.gameSettingsTop(); });
        long played = grouped ? 0 : Prefs.playedMs(a, card.titleId);   // Groups says it at the foot
        if (played > 0) {
            LinearLayout stats = Ui.add(content, Ui.listCard(a), 12);
            Ui.Setting row = new Ui.Setting(a, "🕒", Tx.s(R.string.game_played), null).value(playedTime(a, played));
            row.view.setClickable(false);
            stats.addView(row.view);
        }
        if (!grouped || t == 0) EditionRow.add(a, content, card, again);
        if (!grouped || t == 0) shaderUpdateCard(a, content, g, again);
        if (tab.equals(STORAGE)) GroupsGame.looks(a, content, card, g, again);
        if (tab.equals(SAVES) || tab.equals(STORAGE)) { GameFilesPage.gameTab(a, content, card, tab.equals(SAVES)); return; }
        boolean perf = !tab.equals(GAME);
        if (perf) {
            if (!grouped) Ui.add(content, Ui.statusChip(a, chipText(a, id)), 12, Ui.wrap());
            if (NpuSettings.AVAILABLE && (!grouped || tab.equals(GroupsGame.SPEED)))
                Ui.add(content, Ui.listCard(a), 12).addView(NpuSettings.toggle(a, id, again).view);
        }
        TextView hint = Ui.add(grouped ? new LinearLayout(a) : content, Ui.small(a, Tx.s(R.string.game_for_this_game_only_default)), 6);
        hint.setPadding(Ui.dp(a, 4), 0, Ui.dp(a, 4), 0);

        // Keep the summary short. Each setting shows its own recommendation.
        java.util.Map<String, Ui.Setting> recRows = new java.util.HashMap<>();
        Runnable[] refresh = {() -> {}};
        if (hasRecommendations) {
            // the card shows on Performance; on Game it is built off the page, so the rows it tags (Full vegetation) keep their Recommended / Changed tags
            LinearLayout box = Ui.add(perf && !grouped ? content : new LinearLayout(a), Ui.card(a), 12);
            box.setPadding(Ui.dp(a, 14), Ui.dp(a, 12), Ui.dp(a, 14), Ui.dp(a, 12));
            box.addView(Ui.text(a, Tx.s(R.string.game_recommended_for_this_phone), 15, R.color.bn_text, 700));
            Ui.Segmented[] seg = new Ui.Segmented[1];
            seg[0] = Ui.add(box, new Ui.Segmented(a, new String[] {Tx.s(R.string.game_recommended), Tx.s(R.string.game_custom)}, 0, k -> {
                if (k == 1) { custom = true; Prefs.customPicked(a, id, true); refresh[0].run(); return; }   // Custom keeps the player's values: nothing to change
                if (Recommend.changedCount(Prefs.recStates(a, id)) == 0) { custom = false; Prefs.customPicked(a, id, false); refresh[0].run(); return; }
                new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.game_use_recommended), g.name))
                        .setMessage(Tx.s(R.string.game_the_settings_you_changed_for))
                        .setPositiveButton(Tx.s(R.string.game_use_recommended), (x, w) -> { Prefs.backToRecommended(a, id); custom = false; again.run(); })
                        .setNegativeButton(Tx.s(R.string.common_cancel), (x, w) -> seg[0].select(1)).setOnCancelListener(x -> seg[0].select(1)).show();
            }), 10);
            TextView summary = Ui.add(box, Ui.small(a, ""), 8);
            refresh[0] = () -> {
                List<Recommend.State> now = Prefs.recStates(a, id);
                for (Recommend.State st : now) { Ui.Setting r = recRows.get(st.setting); if (r != null) decorate(a, id, r, st); }
                int n = Recommend.changedCount(now);
                if (n > 0 && !custom) { custom = true; Prefs.customPicked(a, id, true); }   // a changed recommended setting is a Custom choice too, kept
                boolean useCustom = Recommend.showsCustom(custom, n);
                seg[0].select(useCustom ? 1 : 0);
                summary.setText(Tx.s(useCustom ? R.string.game_custom_summary : R.string.game_recommended_summary));
            };
        }

        Section picture = new Section(a, "picture", "🖼️", Tx.s(R.string.game_picture)), speed = new Section(a, "speed", "⏱️", Tx.s(R.string.game_speed)),
                options = new Section(a, "options", "🌿", Tx.s(R.string.game_game_options)), controls = new Section(a, "controls", "🕹️", Tx.s(R.string.common_controls)),
                advanced = new Section(a, "advanced", "🧪", Tx.s(R.string.settings_advanced));
        picture.info = Tx.s(R.string.game_the_in_game_panel_changes_2);
        speed.info = Tx.s(R.string.game_the_in_game_panel_changes);
        Profile prof = Profile.of(id);
        if (prof == null || prof.options.stream().noneMatch(o -> o.live)) options.info = Tx.s(R.string.game_these_apply_at_the_next);
        advanced.info = Tx.s(R.string.game_for_testing_and_troubleshooting);

        // ---- Picture ----
        boolean sized = Prefs.sized(a, prof, id);   // Resolution's own pick sets the mode too
        if (!sized && (prof == null || prof.modes() == null))   // Console mode; a game whose Resolution is the two choices Docked and Handheld (Profile.modes) has them there
            picture.add(Profile.autoMode(prof) ? new Ui.Setting(a, "📺", Tx.s(R.string.game_fast_or_sharp), R.string.game_size_note, v -> pictureSize(a, g, again)).value(pictureSizeName(a, id)).note(SettingLabels.pictureSizeNote(a, id)).chevron(a)
                                               : Setting.CONSOLE_MODE.row(a, v -> consoleMode(a, g, again)).value(Profile.modeName(modeIndex(a, prof, id))).chevron(a));
        int sceneHold = Setting.SCENE_HOLD.get(a, id);
        picture.add(Setting.SCENE_HOLD.row(a, v -> holdResolution(a, g, again)).value(Tx.s(sceneHold < 0 ? R.string.game_automatic : sceneHold == 1 ? R.string.game_on : R.string.game_off)).note(Tx.s(R.string.game_hold_resolution_note)).chevron(a));
        List<ResPresets.Preset> rps = ResPresets.presets(prof);
        boolean simple = Prefs.simpleRes(a, id);   // a game with Resolution presets and the tester rows off (Settings › Help): Resolution's choices alone, no Advanced, and Dynamic resolution only where the profile recommends it (the Upscaler is there for every game)
        if (!rps.isEmpty()) {   // a profile with res_preset rows: one Resolution (window and 3D scene together, ResPresets); Advanced shows the two settings apart
            String rc = Prefs.resolutionChoice(a, id);
            picture.add(track(recRows, Recommend.RES_PRESET, prepared(Setting.WINDOW.row(a, v -> presets(a, g, again)), presetValue(a, g, rps, rc, simple)).note(ResPresets.NOTE).chevron(a)));
            if (ResPresets.ADVANCED.equals(rc) && !simple) {
                if (prof.hasResolution()) picture.add(new Ui.Setting(a, "🪟", Tx.s(R.string.game_window), v -> resolution(a, g, again)).value(windowLabel(a, id)).chevron(a).sub());
                if (!SceneRes.presets(prof).isEmpty())
                    picture.add(prepared(Setting.SCENE_RES.row(a, v -> scene(a, g, again)), sceneValue(a, g, SceneRes.presets(prof))).chevron(a).sub());
            }
        } else {
            if (prof != null && prof.hasResolution())   // only where it does something: a profile with window_fn or graphics_scale rows
                picture.add(Setting.WINDOW.row(a, v -> resolution(a, g, again)).value(windowLabel(a, id)).chevron(a));
            if (!SceneRes.presets(prof).isEmpty())   // a profile with scene_scale rows but no presets: the 3D scene below the window by the game's own palette (SceneRes)
                picture.add(prepared(Setting.SCENE_RES.row(a, v -> scene(a, g, again)), sceneValue(a, g, SceneRes.presets(prof))).chevron(a));
        }
        if (prof != null && prof.renderCfg()) renderRows(a, g, prof, picture, again);   // Resolution, Upscaling quality, Graphics quality instead of Resolution (a render_cfg row)
        if (Prefs.dlssGame(id)) {   // a game on the DLSS stand-in (game.tsv dlss_standin): its Upscaler is the stand-in (GSR2's sliders under GSR 2, the sharpness under FSR 1)
            int dm = GameUpscaler.dlssMode(a, id);
            picture.add(track(recRows, Recommend.UPSCALER, Setting.DLSS_MODE.row(a, v -> dlssMode(a, g, again)).value(shortName(Tx.arr(R.array.arr_dlss_modes)[dm])).chevron(a)));
            if (DlssTune.showsClarity(dm))
                picture.add(Setting.MOTION_CLARITY.row(a, v -> clarity(a, g, again)).value(dflt(Setting.MOTION_CLARITY.own(a, id), DlssTune.clarityName(Setting.MOTION_CLARITY.get(a, id)))).chevron(a).sub());
            if (DlssTune.showsSharp(dm))
                picture.add(new Ui.Setting(a, "✨", DlssTune.sharpTitle(dm), v -> dlssSharp(a, g, again)).value(dflt(Setting.DLSS_SHARPNESS.own(a, id), DlssTune.sharpName(Setting.DLSS_SHARPNESS.get(a, id)))).chevron(a).sub());
        } else {
            picture.add(track(recRows, Recommend.UPSCALER, Setting.UPSCALER.row(a, v -> upscaler(a, g, again)).value(shortName(Tx.arr(R.array.arr_upscaler_modes)[GameUpscaler.mode(a, id)])).chevron(a)));
            if (GameUpscaler.mode(a, id) == GameUpscaler.MODE_FSR)   // only with FSR 1 chosen
                picture.add(Setting.SHARPNESS.row(a, v -> sharpness(a, g, again)).value(dflt(Setting.SHARPNESS.own(a, id), GameUpscaler.sharpName(a, id))).chevron(a).sub());
        }
        // Every game can scale the finished window. Both FSR 1 stages use the same sharpness preference.
        int sc = GameUpscaler.screen(a, id);
        picture.add(Setting.SCREEN_SCALING.row(a, v -> screenScale(a, g, again)).value(DlssTune.screenValid(Setting.SCREEN_SCALING.chosen(a, id)) ? shortName(Tx.arr(R.array.arr_screen_scale)[sc]) : GameUpscaler.screenDefaultLabel(a, id)).wrapValue().chevron(a));
        if (DlssTune.showsScreenSharp(sc) && (Prefs.dlssGame(id) || GameUpscaler.mode(a, id) != GameUpscaler.MODE_FSR))
            picture.add(new Ui.Setting(a, "✨", Tx.s(R.string.common_screen_sharpness), v -> screenSharp(a, g, again)).value(dflt(Setting.SHARPNESS.own(a, id), GameUpscaler.sharpName(a, id))).chevron(a).sub());
        if (perf && NpuSettings.enabled(a, id)) {
            NpuSettings.rows(a, id, picture::add, again);
        }
        picture.add(Setting.STRETCH.row(a, v -> display(a, g, again)).value(Tx.arr(R.array.arr_display)[Setting.STRETCH.get(a, id) ? 1 : 0]).wrapValue().chevron(a));
        if (!aspects(prof).isEmpty())   // a profile with a native aspect mod (game.tsv variant rows labelled w:h)
            picture.add(Setting.ASPECT.row(a, v -> aspect(a, g, again)).value(aspectLabel(a, id)).chevron(a));
        picture.add(new Ui.Setting(a, "🧶", Tx.s(R.string.game_texture_detail), R.string.help_texture_detail, v -> texDetail(a, g, again))
                .value(Prefs.texDetailChoices()[Prefs.texDetailChoice(a, id)]).note(Tx.s(R.string.game_texture_detail_note)).chevron(a));

        // ---- Speed ----
        {   // a game the host found no limiter for (Prefs.ownRateCaps) gets the host's own frame limit, experimental, as a present-only limit
            Ui.Setting cap = speed.add(track(recRows, Recommend.FPS_CAP, Setting.FPS_CAP.row(a, v -> cap(a, g, again)).value(capLabel(a, id)).chevron(a)));
            if (Prefs.wants60(a, id) && !Profile.of(id).fps60Ready()) cap.status(Tx.s(R.string.game_needs_prepare_again_patches_the));   // prepared before this version had its 60 fps
            else if (Prefs.fixed60(id)) cap.status(Tx.s(R.string.game_applies_at_the_next_start_3));
            if (Prefs.limited(id) && Prefs.presentOnly(id) || Prefs.ownRateCaps(a, id)) {
                if (Prefs.rec(a, id, Recommend.FPS_CAP) == null) cap.badge(Tx.s(R.string.game_experimental));
                speed.info += " " + Prefs.PRESENT_ONLY_NOTE();
            }
        }
        if (Prefs.hasFpsLocker(id))
            speed.add(Setting.FPS_LOCKER.row(a, null)
                    .toggle(a, Prefs.fpsLocker(a, id), (b, on) -> Setting.FPS_LOCKER.set(a, id, on)));
        if (Prefs.steps(id)) {   // a framework of whole steps a frame (fps_steps): Hold 60 fps keeps one step at the cap of 60. The in-game panel changes it live
            Ui.Setting hold = Setting.HOLD_60.toggle(a, id, () -> refresh[0].run());
            hold.says(Tx.s(R.string.game_never_drops_to_30_less), Tx.s(R.string.game_drops_to_30_when_60));
            speed.add(track(recRows, Recommend.HOLD60, hold));
        }
        if (Prefs.fullSpeed(id)) {   // the game's speed follows its measured frame rate (fps_decouple sead), or late frames are skipped (fps_decouple skip); off: as on the console. The in-game panel changes it live
            Ui.Setting full = Setting.FULL_SPEED.toggle(a, id);
            full.says(Tx.s(R.string.game_normal_speed_when_the_frame), Tx.s(R.string.game_slows_down_with_the_frame));
            speed.add(full);
        }
        if (Prefs.drsGame(id) && (!simple || Prefs.rec(a, id, Recommend.DRS) != null))   // the host's dynamic resolution slider: testers only for a game with Resolution presets (Quality is the game's own dynamic resolution), unless the profile recommends a value on this phone
            speed.add(track(recRows, Recommend.DRS, Setting.DRS.row(a, v -> drs(a, g, again)).value(drsValue(Setting.DRS.get(a, id))).chevron(a)));
        // The ADPF reports against the game's shortest period with any GPU clock floor (DM_VK_ADPF_SPAN_ANY): fixes a game stuck at a low frame rate after a menu on a phone whose
        // system caps the GPU from those reports, at the cost of a higher GPU clock in menus (heat)
        speed.add(track(recRows, Recommend.KEEP_GPU_UP, Setting.KEEP_GPU_UP.toggle(a, id, () -> refresh[0].run())));
        speed.add(track(recRows, Recommend.DRIVER, Setting.GPU_DRIVER.row(a, v -> driver(a, g, again)).value(driverShort(a, id)).chevron(a)));

        // Waits affect counted queries only. Keep the two choices visible together.
        GpuDriver.Info selectedDriver = GpuDriver.selected(a, id);
        boolean turnip8xx = GpuDriver.turnip8xx(a, selectedDriver);
        Ui.Setting queryWait = GpuDriver.queryWaitSupported(a, selectedDriver)
                ? track(recRows, Recommend.SKIP_QUERY_WAITS, Setting.SKIP_QUERY_WAITS.toggle(a, id, () -> refresh[0].run())
                    .badge(Tx.s(R.string.game_experimental)).notice(Tx.s(R.string.game_skip_query_waits_note)))
                : null;

        // ---- Game options: the profile's own switches ----
        if (prof != null && prof.vegetationDetail) {
            Ui.Setting vegetation = Setting.VEGETATION.toggle(a, id, () -> refresh[0].run());
            vegetation.says(Tx.s(R.string.game_all_grass_and_foliage), Tx.s(R.string.game_less_grass_and_foliage_less));
            options.add(track(recRows, Recommend.VEGETATION, vegetation));
        }
        if (Prefs.skipLayersGame(id)) {   // a game whose profile names layers the picture covers anyway (game.tsv skip_layers)
            Ui.Setting hid = Setting.SKIP_LAYERS.toggle(a, id, () -> refresh[0].run());
            hid.badge(Tx.s(R.string.game_experimental));
            hid.says(Tx.s(R.string.game_skips_layers_drawn_over_later), Tx.s(R.string.game_draws_every_layer));
            options.add(track(recRows, Recommend.SKIP_LAYERS, hid));
        }
        if (prof != null && !prof.options.isEmpty()) {
            File packDir = g.packDir != null ? new File(g.packDir) : null;
            java.util.Map<String, Ui.Setting> rowSettings = new java.util.LinkedHashMap<>();
            boolean[] updating = new boolean[1];

            Runnable updateRows = () -> {
                updating[0] = true;
                try {
                    for (Profile.Option opt : prof.options) {
                        Ui.Setting s = rowSettings.get(opt.env);
                        if (s == null) continue;
                        Profile.Option source = Profile.findImpliedBy(prof.options, opt, env -> Prefs.gameOption(a, id, env));
                        boolean supported = opt.isSupported(packDir);
                        if (queryWait != null && opt.env.equals("DM_VK_OCCLUSION") && opt.value.equals("0")) {
                            boolean skipCounts = source != null || Prefs.gameOption(a, id, opt.env);
                            queryWait.toggle.setEnabled(!skipCounts);
                            queryWait.status(skipCounts ? Tx.s(R.string.game_query_waits_need_counts, opt.label) : null);
                        }
                        s.value(opt.description);   // always what it does; what it needs, or what turned it on, on a line of its own
                        // needs=<marker>: the rewriter's patch of the game's code that Prepare makes (main.fixups.tsv), not the shaders
                        s.status(!supported ? Tx.s(R.string.game_needs_prepare_again_patches_the) : source != null ? Tx.s(R.string.game_turned_on_by, source.label) : null);
                        if (source != null) {
                            s.toggle.setChecked(true);
                            s.toggle.setEnabled(false);
                            s.view.setAlpha(0.6f);
                        } else {
                            s.toggle.setChecked(Prefs.gameOption(a, id, opt.env));
                            s.toggle.setEnabled(true);
                            s.view.setAlpha(1.0f);
                        }
                    }
                } finally {
                    updating[0] = false;
                }
            };

            for (Profile.Option opt : prof.options) {
                if (turnip8xx && opt.env.equals("DM_VK_OCCLUSION") && opt.value.equals("0")) continue;
                Ui.Setting setting = new Ui.Setting(a, optionIcon(opt.env), opt.label, null)
                        .toggle(a, Prefs.gameOption(a, id, opt.env), (button, checked) -> {
                            if (updating[0]) return;
                            Prefs.gameOption(a, id, opt.env, checked);
                            updateRows.run();
                            refresh[0].run();
                        });
                rowSettings.put(opt.env, setting);
                options.add(track(recRows, Recommend.OPTION + opt.env, setting));
                if (queryWait != null && opt.env.equals("DM_VK_OCCLUSION")) options.add(queryWait);
            }
            updateRows.run();
        }

        if (queryWait != null && queryWait.view.getParent() == null) options.add(queryWait);
        if (LinkPlay.has(id))
            options.add(new Ui.Setting(a, "🔗", Tx.s(R.string.game_link_play), v -> LinkPlay.dialog(a, g, again)).value(LinkPlay.label(a, id)).chevron(a));
        options.add(Setting.LANGUAGE.row(a, v -> language(a, g, again)).value(GameLanguage.label(Setting.LANGUAGE.get(a, id), Languages.phoneTag())).chevron(a));   // not a tester's knob: with the game's options, never folded
        options.add(Setting.VOLUME.row(a, v -> volume(a, g, again))
                .value(SettingLabels.ownLabel(Setting.VOLUME.own(a, id), AppVolume.label(Setting.VOLUME.get(a, id)))).note(Ui.groups() ? Tx.s(R.string.help_volume_game) : null).chevron(a));
        if (!Prefs.memoryNotice(a, id).isEmpty())   // the player hid the start's memory notice (GameActivity): the way back
            options.add(new Ui.Setting(a, "🧠", Tx.s(R.string.game_memory_notice), v -> { Prefs.memoryNotice(a, id, null); again.run(); })
                    .value(Tx.s(R.string.game_memory_notice_hidden)).note(Tx.s(R.string.game_memory_notice_show)).chevron(a));
        if (prof != null && prof.timeOfDay)   // the one global setting (Setting.TIME_OF_DAY → DM_TIME), here for a game whose day/night cycle follows the user clock
            options.add(Setting.TIME_OF_DAY.row(a, v -> TimeOfDay.dialog(a, again)).value(TimeOfDay.label(a)).chevron(a));

        // ---- Controls ----
        controls.add(Setting.TOUCH_CONTROLS.row(a, v -> ownChoice(a, g, Tx.s(R.string.common_on_screen_controls), Tx.arr(R.array.arr_touch_mode), Setting.TOUCH_CONTROLS.own(a, id) ? Setting.TOUCH_CONTROLS.get(a, id) : -1,
                Tx.arr(R.array.arr_touch_mode)[Setting.TOUCH_CONTROLS.get(a)], w -> Setting.TOUCH_CONTROLS.set(a, id, w < 0 ? null : w), again))
                .value(SettingLabels.ownLabel(Setting.TOUCH_CONTROLS.own(a, id), Tx.arr(R.array.arr_touch_mode)[Setting.TOUCH_CONTROLS.get(a, id)])).chevron(a));
        controls.add(Setting.BUTTON_MAP.row(a, v -> PadMapUi.forGame(a, g, again)).value(PadMapUi.label(a, id)).chevron(a));
        controls.add(Setting.RUMBLE.row(a, v -> ownChoice(a, g, Tx.s(R.string.common_rumble), new String[] {Tx.s(R.string.game_on), Tx.s(R.string.game_off)}, Setting.RUMBLE.own(a, id) ? (Setting.RUMBLE.get(a, id) ? 0 : 1) : -1,
                Setting.RUMBLE.get(a) ? Tx.s(R.string.game_on) : Tx.s(R.string.game_off), w -> Setting.RUMBLE.set(a, id, w < 0 ? null : w == 0), again))
                .value(SettingLabels.ownLabel(Setting.RUMBLE.own(a, id), Setting.RUMBLE.get(a, id) ? Tx.s(R.string.game_on) : Tx.s(R.string.game_off))).chevron(a));
        controls.add(StickUi.deadzone(a, g, again));
        controls.add(StickUi.sensitivity(a, g, again));
        controls.add(Setting.STICK_DPAD.row(a, v -> ownChoice(a, g, Setting.STICK_DPAD.title(), new String[] {Tx.s(R.string.game_on), Tx.s(R.string.game_off)}, Setting.STICK_DPAD.own(a, id) ? (Setting.STICK_DPAD.get(a, id) ? 0 : 1) : -1,
                Setting.STICK_DPAD.get(a) ? Tx.s(R.string.game_on) : Tx.s(R.string.game_off), w -> Setting.STICK_DPAD.set(a, id, w < 0 ? null : w == 0), again))
                .value(SettingLabels.ownLabel(Setting.STICK_DPAD.own(a, id), Setting.STICK_DPAD.get(a, id) ? Tx.s(R.string.game_on) : Tx.s(R.string.game_off))).note(Tx.s(R.string.help_stick_dpad)).chevron(a));
        controls.add(Setting.MOTION_SENSITIVITY.row(a, v -> motionSens(a, g, again)).value(Prefs.MOTION_NAMES[Prefs.motionSens(a, id)]).note(Tx.s(R.string.game_how_far_the_phone_s)).chevron(a));
        controls.add(Setting.XBOX_LABELS.row(a, v -> xbox(a, g, again)).value(Prefs.xboxLabel(Setting.XBOX_LABELS.get(a, id))).chevron(a));
        controls.add(Setting.PANEL_BUTTON.row(a, v -> ownChoice(a, g, Tx.s(R.string.common_open_the_in_game_panel), Tx.arr(R.array.arr_pad_open), Setting.PANEL_BUTTON.own(a, id) ? Setting.PANEL_BUTTON.get(a, id) : -1,
                Tx.arr(R.array.arr_pad_open)[Setting.PANEL_BUTTON.get(a)], w -> Setting.PANEL_BUTTON.set(a, id, w < 0 ? null : w), again))
                .value(SettingLabels.ownLabel(Setting.PANEL_BUTTON.own(a, id), Tx.arr(R.array.arr_pad_open)[Setting.PANEL_BUTTON.get(a, id)])).chevron(a));
        controls.add(Setting.ROTATION.row(a, v -> ownChoice(a, g, Tx.s(R.string.common_screen_rotation), Tx.arr(R.array.arr_rotation), Setting.ROTATION.own(a, id) ? (Setting.ROTATION.get(a, id) ? 1 : 0) : -1,
                Tx.arr(R.array.arr_rotation)[Setting.ROTATION.get(a) ? 1 : 0], w -> Setting.ROTATION.set(a, id, w < 0 ? null : w == 1), again))
                .value(SettingLabels.ownLabel(Setting.ROTATION.own(a, id), Tx.arr(R.array.arr_rotation)[Setting.ROTATION.get(a, id) ? 1 : 0])).chevron(a));

        // ---- Advanced: for testers ----
        advanced.add(Setting.GPU_DIAGNOSTICS.toggle(a, id)
                .says(Tx.s(R.string.game_gpu_diagnostics_on, Tx.s(R.string.game_storage), Tx.s(R.string.common_share_log)),
                      Tx.s(R.string.game_gpu_diagnostics_off)));
        advanced.add(Setting.GPU_TIMING.row(a, v -> gpuTiming(a, g, again)).value(gpuTsLabel(a, id)).note(Tx.s(R.string.game_what_the_game_s_gpu)).chevron(a));
        // Speed-ups that pay off most on Qualcomm's driver (fewer draws for the GPU, less CPU a render pass); off by default (with either on, a tester lost the GPU on Adreno 830
        // with Turnip in 1-2 of 5 starts: open), each one can be turned on alone
        advanced.add(Setting.INSTANCED_DRAWS.toggle(a, id));
        advanced.add(Setting.CLASSIC_PASSES.toggle(a, id));
        advanced.add(Setting.FP16.toggle(a, id));
        advanced.add(Setting.DRIVER_FEATURES.row(a, v -> driverFeatures(a, g, again))
                .value(driverFeaturesLabel(a, id)).note(Tx.s(R.string.game_driver_features_note)).chevron(a));
        advanced.add(track(recRows, Recommend.PSO_ASYNC, Setting.BACKGROUND_PIPELINES.toggle(a, id, () -> refresh[0].run())));
        if (ShaderLibs.layerCovers(id, null)) advanced.add(layerSwitch(a, g, again));
        advanced.add(track(recRows, Recommend.RAM_SAVER, Setting.RAM_SAVER.row(a, v -> ramSaver(a, g, again))   // Off / On / Strong; GameActivity passes DM_VK_RAM_SAVER=1 or 2
                .value(dflt(Prefs.ownRamSaver(a, id), Prefs.ramSaverNames()[Prefs.ramSaverLevel(a, id)])).note(Tx.s(R.string.game_ram_saver_note)).chevron(a)));
        advanced.add(Setting.FAST_CORES.toggle(a, id));
        advanced.add(Setting.PAUSE_ON_RETURN.toggle(a, id));
        if (ThorLowerScreen.supported()) {
            advanced.add(Setting.QUIET_LOWER_SCREEN.toggle(a, id));
        }
        Ui.Setting advRow = new Ui.Setting(a, "🛠️", Tx.s(R.string.game_advanced_switches), null).chevron(a);   // every switch for this game, by area, with search (AdvancedPage.java)
        advRow.view.setOnClickListener(v -> AdvancedPage.show(a, id, g.name, again));
        advRow.value(AdvancedSettings.count(a, id) == 0 ? Tx.s(R.string.common_search_every_switch_each_starts) : Tx.n(R.plurals.common_n_set, AdvancedSettings.count(a, id), AdvancedSettings.count(a, id)));
        advanced.add(advRow);
        String env = Setting.EXTRA_LINES.get(a, id);
        int envLines = env.isEmpty() ? 0 : env.split("\n").length;
        advanced.add(Setting.EXTRA_LINES.row(a, v -> env(a, g, again))
                .value(envLines == 0 ? Tx.s(R.string.game_none) : Tx.n(R.plurals.game_n_lines, envLines, envLines, env.replace('\n', ' '))).chevron(a));

        Section[] all = perf ? new Section[] {picture, speed, advanced} : new Section[] {options, controls};   // Performance: what changes speed and picture; Game: the game's own options, language and controls
        View reset = hasRecommendations ? null : Ui.button(a, Tx.s(R.string.game_reset_to_defaults), Ui.Kind.SOFT, v -> new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.game_reset_to_defaults), g.name))
                .setMessage(Tx.s(R.string.game_the_game_will_follow_global))
                .setPositiveButton(Tx.s(R.string.game_reset), (x, w) -> { Prefs.resetGame(a, id); again.run(); }).setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        if (grouped) {
            Section[] open = tab.equals(PERFORMANCE) ? new Section[] {picture} : tab.equals(GroupsGame.SPEED) ? new Section[] {speed} : perf ? new Section[] {advanced} : new Section[] {controls, options};
            for (Section s : open) if (!s.empty()) Ui.add(content, s.rows, content.getChildCount() == 0 ? 0 : 6);
            if (reset != null && tab.equals(GroupsGame.ADVANCED)) Ui.add(content, reset, 20, Ui.wrap());
        }
        else column(a, content, all, reset);
        refresh[0].run();   // the tags, the Recommended: lines and the card summary
    }

    /** The time of the version Play starts: it grows with each game, whose in-game panel may have changed what the page shows (MainActivity.onResume builds it again) */
    public static long playedMs(MainActivity a, Game card) { return Prefs.playedMs(a, Edition.settings(a, card).titleId); }

    /** The phone's own question about the NPU was answered with yes (MainActivity.onActivityResult) */
    public static void npuOn(MainActivity a, Game card) { NpuSettings.turnOn(a, Edition.settings(a, card).titleId, a::gameSettingsAgain); }

    /** Asks, then gives the settings the player changed back to what is recommended for this phone */
    private static void recommended(MainActivity a, Game g, Runnable again) {
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.game_use_recommended), g.name))
                .setMessage(Tx.s(R.string.game_the_settings_you_changed_for))
                .setPositiveButton(Tx.s(R.string.game_use_recommended), (x, w) -> { Prefs.backToRecommended(a, g.titleId); custom = false; again.run(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** A phone: the sections one under the other, each a label over its card and its line; Advanced folded under its label until opened (Show / Hide) */
    private static void column(MainActivity a, LinearLayout content, Section[] all, View reset) {
        for (Section s : all) {
            if (s.empty()) continue;
            if (!s.key.equals("advanced")) {
                Ui.add(content, Ui.section(a, s.label), 20);
                Ui.add(content, s.rows, 6);
                if (s.info != null) info(a, content, s.info);
                continue;
            }
            LinearLayout head = Ui.row(a);   // its label and Show / Hide: the whole line is the touch target
            head.setMinimumHeight(Ui.dp(a, 44));
            head.setBackground(Ui.ripple(a, Ui.round(android.graphics.Color.TRANSPARENT, Ui.dp(a, 12), 0, 0)));
            head.addView(Ui.section(a, s.label), Ui.weight());
            TextView act = Ui.text(a, "", 13, R.color.bn_accent, 700);
            act.setPadding(Ui.dp(a, 8), 0, Ui.dp(a, 4), 0);
            head.addView(act);
            ImageView ch = new ImageView(a);
            ch.setImageDrawable(Ui.icon(a, R.drawable.ic_chevron, R.color.bn_accent));
            ch.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            head.addView(ch, new LinearLayout.LayoutParams(Ui.dp(a, 20), Ui.dp(a, 20)));
            head.setClickable(true);
            head.setFocusable(true);
            Ui.add(content, head, 12);
            TextView sum = info(a, content, s.info + " " + String.join(", ", s.titles) + ".");
            Ui.add(content, s.rows, 6);
            Runnable show = () -> {
                s.rows.setVisibility(advancedOpen ? View.VISIBLE : View.GONE);
                sum.setText(advancedOpen ? s.info : s.info + " " + String.join(", ", s.titles) + ".");
                act.setText(advancedOpen ? Tx.s(R.string.common_hide) : Tx.s(R.string.game_show_n, s.titles.size()));
                ch.setRotation(advancedOpen ? -90 : 90);
                head.setContentDescription(advancedOpen ? Tx.s(R.string.game_hide_advanced) : Tx.n(R.plurals.game_show_advanced_n_settings, s.titles.size(), s.titles.size()));
            };
            head.setOnClickListener(v -> { advancedOpen = !advancedOpen; show.run(); });
            show.run();
        }
        if (reset != null) Ui.add(content, reset, 20, Ui.wrap());
    }

    /**
     * The top bar of a game's page, wide or narrow: Back, the game's picture and its name (with its version and publisher once read) in 48 dp; on a narrow window
     * Play ends the bar (a wide window has it in the left column)
     */
    private static void topBar(MainActivity a, LinearLayout outer, Game g, boolean play, Runnable close, boolean playNx) {
        LinearLayout bar = Ui.row(a);
        bar.addView(Ui.back(a, v -> close.run()), new LinearLayout.LayoutParams(Ui.dp(a, 44), Ui.dp(a, 44)));
        TextView tile = Ui.tile(a, g.name, 40);
        tile.setTextSize(18);
        ((LinearLayout.LayoutParams) tile.getLayoutParams()).setMarginStart(Ui.dp(a, 12));
        bar.addView(tile);
        LinearLayout names = new LinearLayout(a);
        names.setOrientation(LinearLayout.VERTICAL);
        names.setPadding(Ui.dp(a, 10), 0, 0, 0);
        TextView name = Ui.text(a, g.name, play ? 16 : 17, R.color.bn_text, 800);
        name.setMaxLines(play ? 2 : 1);   // Play ends a narrow bar: the name may take two lines
        name.setEllipsize(android.text.TextUtils.TruncateAt.END);
        name.setAccessibilityHeading(true);
        names.addView(name);
        String format = !play ? "" : playNx ? "NX" : Tx.s(R.string.nx_original);
        TextView meta = Ui.small(a, format);
        meta.setTextSize(11);
        meta.setSingleLine(true);
        meta.setVisibility(format.isEmpty() ? View.GONE : View.VISIBLE);
        names.addView(meta);
        bar.addView(names, Ui.weight());
        if (play) {   // Play: a round banana button, so the name keeps the room
            ImageView b = new ImageView(a);
            b.setImageDrawable(Ui.icon(a, R.drawable.ic_play, R.color.bn_on_banana));
            b.setPadding(Ui.dp(a, 10), Ui.dp(a, 10), Ui.dp(a, 6), Ui.dp(a, 10));   // the triangle looks centred a little right of its box
            b.setBackground(Ui.round(Ui.col(a, R.color.bn_banana), Ui.dp(a, 999), 0, 0));
            b.setContentDescription(playLabel(playNx));
            b.setTooltipText(playLabel(playNx));
            b.setClickable(true);
            b.setFocusable(true);
            b.setOnClickListener(Ui.clickFeedback(v -> a.launch(g)));
            LinearLayout.LayoutParams pl = new LinearLayout.LayoutParams(Ui.dp(a, 44), Ui.dp(a, 44));
            pl.setMarginStart(Ui.dp(a, 8));
            bar.addView(b, pl);
        }
        outer.addView(bar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Ui.dp(a, 48)));
        boolean ownCover = Covers.show(tile, g);   // the player's own cover wins over the game's icon
        GameMeta.loadControl(new File(g.gameDir), Edition.control(a, g), ownCover ? null : g.titleId, null, m -> {   // no icon of its own: one from the internet (NetIcons)
            if (m.icon != null && !ownCover) Ui.tileIcon(tile, m.icon);
            String l = m.line();
            if (l != null) { meta.setText(format.isEmpty() ? l : format + " · " + l); meta.setVisibility(View.VISIBLE); }
        });
    }

    private static String playLabel(boolean playNx) {
        return Tx.s(playNx ? R.string.nx_play_archive : R.string.nx_play_original);
    }

    /**
     * A wide window: a left column with Back and Play, the game's picture, name and version, and the tabs as a list; the right pane (MainActivity.newPane, which
     * scrolls on its own) is returned for the tab's page
     */
    private static LinearLayout split(MainActivity a, LinearLayout outer, Game g, boolean play, String[] keys, String[] labels, int sel, Runnable close, boolean playNx) {
        topBar(a, outer, g, false, close, playNx);   // The wide layout shows the format on Play.
        LinearLayout body = new LinearLayout(a);
        body.setOrientation(LinearLayout.HORIZONTAL);
        Ui.add(outer, body, 8, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        LinearLayout left = new LinearLayout(a);
        left.setOrientation(LinearLayout.VERTICAL);
        android.widget.ScrollView ls = new android.widget.ScrollView(a);
        ls.setVerticalScrollBarEnabled(false);
        ls.addView(left);
        body.addView(ls, new LinearLayout.LayoutParams(Ui.dp(a, 180), ViewGroup.LayoutParams.MATCH_PARENT));
        if (play) {
            android.widget.Button b = Ui.button(a, playLabel(playNx), Ui.Kind.PRIMARY, v -> a.launch(g));
            b.setTextSize(14);
            b.setMaxLines(2);
            b.setPadding(Ui.dp(a, 9), Ui.dp(a, 5), Ui.dp(a, 9), Ui.dp(a, 5));
            b.setMinHeight(Ui.dp(a, 44));
            b.setMinimumHeight(Ui.dp(a, 44));
            b.setCompoundDrawablesRelativeWithIntrinsicBounds(Ui.icon(a, R.drawable.ic_play, R.color.bn_on_banana), null, null, null);
            b.setCompoundDrawablePadding(Ui.dp(a, 4));
            left.addView(b, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }
        for (int k = 0; k < keys.length; k++) {
            int i2 = k;
            String e = keys[k].equals(PERFORMANCE) ? "\u26A1" : keys[k].equals(GAME) ? "\uD83C\uDFAE" : keys[k].equals(SAVES) ? "\uD83D\uDCBE" : "\uD83D\uDCE6";
            TextView n = Ui.navItem(a, e, labels[k], k == sel, v -> { tab = keys[i2]; a.gameSettingsTop(); });
            n.setMinHeight(Ui.dp(a, 38));
            Ui.add(left, n, k == 0 ? 10 : 0);
        }
        return a.newPane(body);
    }

    /** The small line under a section's card */
    private static TextView info(MainActivity a, LinearLayout parent, String s) {
        TextView t = Ui.add(parent, Ui.small(a, s), 6);
        t.setTextSize(12);
        t.setPadding(Ui.dp(a, 4), 0, Ui.dp(a, 4), 0);
        return t;
    }

    /** A profile option's tile, by what its switch's name says it touches (RES: the picture's size, POOL / MEM: memory, FPS / RATE: the frame rate); a plain slider otherwise */
    static String optionIcon(String env) {
        String e = env.toUpperCase(java.util.Locale.ROOT);
        return e.contains("RES") ? "🔭" : e.contains("POOL") || e.contains("MEM") ? "🧠" : e.contains("FPS") || e.contains("RATE") ? "⏩" : "🎚️";
    }

    /** A row whose value may end in "· needs Prepare again" (presetValue, sceneValue): the value alone, and why on a line of its own: the 3D scene sizes are made from the game's files at Prepare */
    private static Ui.Setting prepared(Ui.Setting s, String v) {
        String tail = Tx.s(R.string.game_needs_prepare_again_tail);
        boolean need = v.endsWith(tail);
        s.value(need ? v.substring(0, v.length() - tail.length()) : v);
        return s.status(need ? Tx.s(R.string.game_needs_prepare_again_makes_this) : null);
    }

    /** Dynamic resolution's value: Off, or the range the render size moves in (Prefs.DRS_NAMES: the lowest size, as % of the window; always up to 100 %) */
    static String drsValue(int i) { return i <= 0 ? Tx.s(R.string.game_off) : Tx.s(R.string.game_drs_between, Prefs.DRS_NAMES[i]); }

    /** A list's choice without its explanation in brackets, as a row's value ("FSR 1 (sharp, fast)" reads "FSR 1"); the list shows it whole */
    static String shortName(String s) { int i = s.indexOf(" ("); return i > 0 ? s.substring(0, i) : s; }

    /** The GPU driver row's value: System, or the installed driver's name and version */
    static String driverShort(MainActivity a, String id) { GpuDriver.Info i = GpuDriver.selected(a, id); return i == null ? Tx.s(R.string.common_system) : i.label(); }

    /** The Performance tab's chip: the GPU (GLES's renderer, GpuGl) and the driver this game starts with (an installed one's name, else the system driver's from the kept facts) */
    static String chipText(MainActivity a, String id) {
        GpuDriver.Info i = GpuDriver.selected(a, id);
        String d = i != null ? i.label() : Readiness.driverWord(Prefs.facts(a, Recommend.SYSTEM));
        if (d == null) d = Tx.s(R.string.game_system_driver_2);
        String n = GpuGl.name();
        return n != null ? n + " · " + d : d;
    }

    /** The title ID whose last pick here needs another render target pool than the setting before it (Profile.renderRestartNote): the next drawing of its sheet shows the line once */
    private static String renderNoteFor;

    /**
     * Resolution, Upscaling quality and Graphics quality of a game whose profile has a render_cfg row: three rows, each opening its radio choices as Display does, labels from the
     * string resources (RenderLabels), in the Picture section. A pick stores all three (Prefs.render) for the next start. One line, "This change will apply on game restart.", leads the
     * section's line under its card only right after a pick that needs another render target pool size than the stored setting did
     */
    private static void renderRows(MainActivity a, Game g, Profile p, Section s, Runnable again) {
        String id = g.titleId;
        Profile.Render cur = Prefs.render(a, p, id);
        RenderLabels l = new RenderLabels(a);
        String[] outs = p.renderOutputs(), outLabels = new String[outs.length], pctLabels = new String[Profile.RENDER_PCTS.length];
        for (int i = 0; i < outs.length; i++) outLabels[i] = l.out(p, outs[i]);
        for (int i = 0; i < pctLabels.length; i++) pctLabels[i] = l.pct(Profile.RENDER_PCTS[i]);
        java.util.function.Consumer<Profile.Render> pick = r -> {
            renderNoteFor = p.renderRestartNote(r, null, cur, Prefs.lowRam(a)) ? id : null;
            Prefs.render(a, id, r);
            again.run();
        };
        // a game without a profile: each list starts with the game's own, which it keeps until the player picks one of the three
        boolean picked = Prefs.picked(a, p, id);
        String own = p.generated ? Tx.s(R.string.game_the_game_s_own) : null;
        Runnable back = () -> { Prefs.renderOwn(a, id); again.run(); };
        s.add(new Ui.Setting(a, "🖼️", l.resTitle, v -> radio(a, l.resTitle + " · " + g.name, own, back, picked, outLabels, Arrays.asList(outs).indexOf(cur.out),
                w -> pick.accept(new Profile.Render(outs[w], cur.pct, cur.quality)))).value(picked ? l.out(p, cur.out) : own).chevron(a));
        int pi = Math.max(0, SettingLabels.indexOfPct(cur.pct));
        s.add(new Ui.Setting(a, "🔍", l.upscaleTitle, v -> radio(a, l.upscaleTitle + " · " + g.name, own, back, picked, pctLabels, pi,
                w -> pick.accept(new Profile.Render(cur.out, Profile.RENDER_PCTS[w], cur.quality)))).value(picked ? pctLabels[pi] : own).chevron(a));
        s.add(new Ui.Setting(a, "✨", l.gfxTitle, v -> radio(a, l.gfxTitle + " · " + g.name, own, back, picked, l.gfx, cur.quality ? 0 : 1,
                w -> pick.accept(new Profile.Render(cur.out, cur.pct, w == 0)))).value(picked ? l.gfx[cur.quality ? 0 : 1] : own).chevron(a));
        if (id.equals(renderNoteFor)) { s.info = s.info == null ? l.restartNote : l.restartNote + " " + s.info; renderNoteFor = null; }   // first in the line under the card
    }

    /** A choice list whose first entry is Default (Settings: x), which removes the game's own value (picked gets -1); checked -1: no own value */
    private static void ownChoice(MainActivity a, Game g, String title, String[] names, int checked, String settingsValue, java.util.function.IntConsumer picked, Runnable done) {
        String[] labels = new String[names.length + 1];
        labels[0] = Tx.s(R.string.game_default_settings_value, settingsValue);
        System.arraycopy(names, 0, labels, 1, names.length);
        new PadFocus.Builder(a).setTitle(title + " · " + g.name).setSingleChoiceItems(labels, checked + 1, (x, w) -> { picked.accept(w - 1); x.dismiss(); done.run(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** radio with a first choice, own (none when null), that takes the player's pick back */
    private static void radio(MainActivity a, String title, String own, Runnable back, boolean picked, String[] labels, int checked, java.util.function.IntConsumer pick) {
        if (own == null) { radio(a, title, labels, checked, pick); return; }
        String[] all = new String[labels.length + 1];
        all[0] = own;
        System.arraycopy(labels, 0, all, 1, labels.length);
        radio(a, title, all, picked ? checked + 1 : 0, w -> { if (w == 0) back.run(); else pick.accept(w - 1); });
    }

    private static void radio(MainActivity a, String title, String[] labels, int checked, java.util.function.IntConsumer picked) {
        new PadFocus.Builder(a).setTitle(title).setSingleChoiceItems(labels, checked, (x, w) -> { x.dismiss(); picked.accept(w); }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** The first choice of a size that a game without a profile has of its own: Fast or Sharp's */
    private static String autoSize() { return Tx.s(R.string.game_default_value, Tx.s(R.string.game_fast_or_sharp)); }

    static String windowLabel(MainActivity a, String id) {
        String w = Prefs.gameWindow(a, id);
        Profile p = Profile.of(id);
        if (!Prefs.picked(a, p, id)) return autoSize();
        if (p != null && p.modeOf(w) >= 0) return p.modeLabel(p.modeOf(w));   // the two-choice form (Profile.modes): Docked or Handheld
        String l = Prefs.windowName(w, false);
        return l;
    }

    static String capLabel(MainActivity a, String id) {
        String l = Prefs.wants60(a, id) ? SettingsPage.capLabel(60) : Prefs.ownRateCaps(a, id) ? (Setting.FPS_CAP.own(a, id) ? Prefs.paceLabel(id, Prefs.paceCap(a, id)) : Tx.s(R.string.game_this_game_picks_its_own))
                : Prefs.limited(id) ? Prefs.paceLabel(id, Prefs.paceCap(a, id)) : SettingsPage.capLabel(Prefs.fpsCap(a, id));
        return l;
    }

    /** Registers a row of a recommended setting: refresh gives it its tag and its "Recommended: …" line */
    private static Ui.Setting track(java.util.Map<String, Ui.Setting> rows, String setting, Ui.Setting s) { rows.put(setting, s); return s; }

    /** A recommended setting's row: the tag before its value (Recommend.tag: Recommended, or Changed in the warning tint) and, when changed, a muted "Recommended: <short name>" line */
    static void decorate(MainActivity a, String id, Ui.Setting row, Recommend.State st) {
        String t = Recommend.tag(st);
        row.tag(a, t, st.changed());
        String note = st.changed() ? Tx.s(R.string.game_recommended_colon, Prefs.recName(a, id, st.setting, st.recommended)) : null;
        if (st.setting.equals(Recommend.RAM_SAVER)) note = (note == null ? "" : note + "\n") + Tx.s(R.string.game_ram_saver_note);
        row.note(note);
    }

    static final String[] GPU_TS = {"segment", "submission"};

    private static String gpuTsName(String mode) { return mode.equals("segment") ? "Per segment" : "Per submission"; }

    static String gpuTsLabel(MainActivity a, String id) {
        String m = Setting.GPU_TIMING.get(a, id);
        Profile p = Profile.of(id);
        return m != null ? gpuTsName(m) : Tx.s(R.string.game_game_default_dot, gpuTsName(p == null ? "segment" : p.gpuTs));
    }

    /**
     * GPU timing: what the game's GPU timestamps measure (DM_NVN_GPU_TS; game.tsv gpu_timestamps is the default). Per segment: each timestamp gets the GPU time of
     * its place in the submission, so a game's dynamic resolution and frame pacing see the real GPU time; per submission: every timestamp of a submission gets
     * its completion time (the older behaviour)
     */
    private static void gpuTiming(MainActivity a, Game g, Runnable done) {
        Profile p = Profile.of(g.titleId);
        String[] labels = {Tx.s(R.string.game_game_default_name, gpuTsName(p == null ? "segment" : p.gpuTs)), Tx.s(R.string.game_per_segment), Tx.s(R.string.game_per_submission)};
        String m = Setting.GPU_TIMING.get(a, g.titleId);
        int checked = m == null ? 0 : 1 + Math.max(0, Arrays.asList(GPU_TS).indexOf(m));
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        AlertDialog[] d = new AlertDialog[1];
        box.addView(Ui.small(a, Tx.s(R.string.game_gpu_timing_explain)));
        android.widget.RadioGroup rg = new android.widget.RadioGroup(a);
        for (int k = 0; k < labels.length; k++) {
            android.widget.RadioButton rb = new android.widget.RadioButton(a);
            rb.setText(labels[k]);
            rb.setId(k + 1);
            rg.addView(rb);
        }
        rg.check(checked + 1);
        rg.setOnCheckedChangeListener((x, w) -> {
            Setting.GPU_TIMING.set(a, g.titleId, w <= 1 ? null : GPU_TS[w - 2]);
            d[0].dismiss();
            done.run();
        });
        Ui.add(box, rg, 8);
        d[0] = Ui.sheet(a, Tx.s(R.string.game_title_for, Tx.s(R.string.game_gpu_timing), g.name), box).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** The pack's scene_res rows (Pack.scenes), empty without a pack or from one that cannot be read */
    private static java.util.Map<String, String> packScenes(Game g) {
        File pd = g.packDir != null ? new File(g.packDir) : null;
        try { return pd != null ? Pack.read(pd).scenes : java.util.Map.of(); } catch (java.io.IOException | RuntimeException e) { return java.util.Map.of(); }
    }

    /** Resolution's value for Custom: "Custom · window 1920x1080 · 3D 1440x810" when the window and scene are ones Custom offers */
    private static String customValue(MainActivity a, Game g, List<ResPresets.Preset> ps) {
        Profile prof = Profile.of(g.titleId);
        String win = prof.windowRow(Prefs.startWindow(a, g.titleId)), scene = Prefs.startScene(a, g.titleId), head = Tx.s(R.string.game_res_custom).split("\n")[0];
        ResPresets.Preset w = ResPresets.windows(ps).stream().filter(p -> p.window.equals(win)).findFirst().orElse(null);
        ResPresets.Scene s = ResPresets.scenes(ps, SceneRes.presets(prof), n -> true).stream().filter(x -> x.name.equals(scene)).findFirst().orElse(null);
        return w != null && s != null ? head + " \u00b7 " + ResPresets.customDetail(w, s) : head;
    }

    /** Game settings' value of Resolution: the preset in force with its window and 3D scene, Advanced with its two values; and Prepare again when the pack lacks the overlay */
    private static String presetValue(MainActivity a, Game g, List<ResPresets.Preset> ps, String rc, boolean simple) {
        if (ResPresets.ADVANCED.equals(rc)) return simple ? customValue(a, g, ps) : Tx.s(R.string.game_advanced_window_and_3d_scene);
        ResPresets.Preset p = ResPresets.of(ps, rc);
        if (p == null) return "";
        String l = ResPresets.label(ps, rc);
        File pd = g.packDir != null ? new File(g.packDir) : null;
        return !p.overlay() || SceneRes.overlay(packScenes(g), pd, p.id) != null ? l : l + Tx.s(R.string.game_needs_prepare_again_tail);
    }

    /**
     * Resolution: the profile's presets (ResPresets), each setting the window and the 3D scene together and labelled by what the player gets (its second line: the window and
     * the scene's size, "about" until measured), and Advanced, which keeps Window and 3D scene apart for testers (Game settings then shows both). From the next start; the
     * in-game panel changes the window at once
     */
    private static void presets(MainActivity a, Game g, Runnable done) {
        List<ResPresets.Preset> ps = ResPresets.presets(Profile.of(g.titleId));
        if (ps.isEmpty()) return;
        java.util.Map<String, String> rows = packScenes(g);
        File pd = g.packDir != null ? new File(g.packDir) : null;
        String recPreset = Prefs.rec(a, g.titleId, Recommend.RES_PRESET);   // this phone's recommended preset (Prefs.recommended), named in its line
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        AlertDialog[] d = new AlertDialog[1];
        boolean simple = Prefs.simpleRes(a, g.titleId);
        box.addView(Ui.small(a, ResPresets.NOTE + " " + Tx.s(R.string.game_window_note_tail)));
        android.widget.RadioGroup rg = new android.widget.RadioGroup(a);
        for (int k = 0; k <= (simple ? ps.size() : ps.size() + 1); k++) {   // Custom after the presets; the tester rows add Advanced after it
            android.widget.RadioButton rb = new android.widget.RadioButton(a);
            if (k == ps.size()) {   // a click, not a check: Custom may already be the checked row, and it opens its sliders again
                rb.setText(Tx.s(R.string.game_res_custom)); rb.setId(CUSTOM_ID);
                rb.setOnClickListener(v -> { d[0].dismiss(); custom(a, g, done); });
                rg.addView(rb); continue;
            }
            if (k > ps.size()) { rb.setText(Tx.s(R.string.game_advanced_for_testers_nwindow_and)); rb.setId(ps.size() + 1); rg.addView(rb); continue; }
            ResPresets.Preset p = ps.get(k);
            boolean missing = p.overlay() && SceneRes.overlay(rows, pd, p.id) == null;
            rb.setText(ResPresets.itemText(p, k == 0, p.id.equals(recPreset)) + (missing ? Tx.s(R.string.game_needs_prepare_again) : ""));
            rb.setId(k + 1);
            rg.addView(rb);
        }
        String rc = Prefs.resolutionChoice(a, g.titleId);
        ResPresets.Preset cur = ResPresets.of(ps, rc);
        if (cur != null) rg.check(ps.indexOf(cur) + 1);
        else rg.check(simple ? CUSTOM_ID : ps.size() + 1);   // Advanced and Custom store the same (window and 3D scene apart): testers see Advanced
        rg.setOnCheckedChangeListener((x, w) -> {
            if (w == CUSTOM_ID) return;   // its click opens the sliders
            d[0].dismiss();
            Setting.RES_PRESET.set(a, g.titleId, w <= ps.size() ? ps.get(w - 1).id : ResPresets.ADVANCED);
            done.run();
        });
        Ui.add(box, rg, 8);
        d[0] = Ui.sheet(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_resolution), g.name), box).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private static final int CUSTOM_ID = 1000;   // the Resolution list's Custom row (presets are 1..n, Advanced n+1)

    /**
     * Resolution › Custom: the window (the windows the presets use) and the 3D scene (every overlay the pack has, then the game's own palette) on two sliders, with the
     * result written under them; OK stores both apart as Advanced does. Nothing new is made at Prepare: the pack's overlays are palette scales that fit any window
     */
    private static void custom(MainActivity a, Game g, Runnable done) {
        Profile prof = Profile.of(g.titleId);
        List<ResPresets.Preset> wins = ResPresets.windows(ResPresets.presets(prof));
        if (wins.isEmpty()) return;
        java.util.Map<String, String> rows = packScenes(g);
        File pd = g.packDir != null ? new File(g.packDir) : null;
        List<ResPresets.Scene> scenes = ResPresets.scenes(ResPresets.presets(prof), SceneRes.presets(prof), n -> SceneRes.overlay(rows, pd, n) != null);
        String startWin = prof.windowRow(Prefs.startWindow(a, g.titleId)), startScene = Prefs.startScene(a, g.titleId);
        int[] pos = {0, scenes.size() - 1};
        for (int k = 0; k < wins.size(); k++) if (wins.get(k).window.equals(startWin)) pos[0] = k;
        for (int k = 0; k < scenes.size(); k++) if (scenes.get(k).name.equals(startScene)) pos[1] = k;
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        int pad = Ui.dp(a, 20); box.setPadding(pad, pad / 2, pad, 0);
        android.widget.TextView result = Ui.small(a, "");
        Runnable show = () -> result.setText(ResPresets.customDetail(wins.get(pos[0]), scenes.get(pos[1])));
        box.addView(Ui.small(a, Tx.s(R.string.game_window)));
        box.addView(slider(a, wins.size(), pos[0], v -> { pos[0] = v; show.run(); }));
        box.addView(Ui.small(a, Tx.s(R.string.game_3d_scene)));
        box.addView(slider(a, scenes.size(), pos[1], v -> { pos[1] = v; show.run(); }));
        box.addView(result);
        show.run();
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.game_res_custom_title), g.name)).setView(box)
                .setPositiveButton(android.R.string.ok, (x, w) -> {
                    Setting.WINDOW.set(a, g.titleId, wins.get(pos[0]).window);
                    ResPresets.Scene sc = scenes.get(pos[1]);
                    Prefs.sceneRes(a, g.titleId, sc.name.isEmpty() ? null : sc.name);
                    Setting.RES_PRESET.set(a, g.titleId, ResPresets.ADVANCED);
                    done.run();
                }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private static android.widget.SeekBar slider(MainActivity a, int stops, int at, java.util.function.IntConsumer moved) {
        android.widget.SeekBar sb = new android.widget.SeekBar(a);
        sb.setMax(Math.max(0, stops - 1));
        sb.setProgress(at);
        sb.setEnabled(stops > 1);
        sb.setOnSeekBarChangeListener(new android.widget.SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(android.widget.SeekBar b, int v, boolean user) { moved.accept(v); }
            @Override public void onStartTrackingTouch(android.widget.SeekBar b) {}
            @Override public void onStopTrackingTouch(android.widget.SeekBar b) {}
        });
        return sb;
    }

    /** Game settings' value of Advanced › 3D scene: the choice's label, and when the pack has no overlay for it (made before the option, or the pack step refused the palette), what to do */
    private static String sceneValue(MainActivity a, Game g, List<SceneRes.Preset> ps) {
        String choice = Setting.SCENE_RES.get(a, g.titleId), label = SceneRes.label(ps, choice);
        SceneRes.Preset p = SceneRes.of(ps, choice);
        if (p == null || p.arg()) return label;   // game arguments (scene_arg) need nothing from Prepare
        File pd = g.packDir != null ? new File(g.packDir) : null;
        return SceneRes.overlay(ps, packScenes(g), pd, choice) != null ? label : label + Tx.s(R.string.game_needs_prepare_again_tail);
    }

    /**
     * Advanced › 3D scene (or 3D scene, for a game with scene_scale rows and no presets): the 3D scene drawn at a scale of the window crop, by the game's own dynamic resolution palette rewritten when the game was prepared (prepare/survey/scene_res.py,
     * DM_ROMFS_OVERLAY); the crop, the menus and the upscaler stay as they are. Game default: the game's own palette. From the next start. For a game with scene_arg rows, the
     * scale the game's engine takes as arguments (DM_GAME_ARGS_ADD), nothing made at Prepare
     */
    private static void scene(MainActivity a, Game g, Runnable done) {
        List<SceneRes.Preset> ps = SceneRes.presets(Profile.of(g.titleId));
        if (ps.isEmpty()) return;
        String[] labels = new String[ps.size() + 1];
        labels[0] = Tx.s(R.string.game_game_default_its_own_dynamic);
        for (int k = 0; k < ps.size(); k++) labels[k + 1] = ps.get(k).label;
        SceneRes.Preset cur = SceneRes.of(ps, Setting.SCENE_RES.get(a, g.titleId));
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        AlertDialog[] d = new AlertDialog[1];
        boolean args = ps.stream().allMatch(SceneRes.Preset::arg);
        box.addView(Ui.small(a, args
                ? Tx.s(R.string.game_scene_args_explain)
                : Tx.s(R.string.game_scene_overlay_explain)));
        android.widget.RadioGroup rg = new android.widget.RadioGroup(a);
        for (int k = 0; k < labels.length; k++) {
            android.widget.RadioButton rb = new android.widget.RadioButton(a);
            rb.setText(labels[k]);
            rb.setId(k + 1);
            rg.addView(rb);
        }
        rg.check(cur == null ? 1 : ps.indexOf(cur) + 2);
        rg.setOnCheckedChangeListener((x, w) -> {
            Prefs.sceneRes(a, g.titleId, w <= 1 ? null : ps.get(w - 2).name);
            keepAdvanced(a, g);
            d[0].dismiss();
            done.run();
        });
        Ui.add(box, rg, 8);
        d[0] = Ui.sheet(a, Tx.s(R.string.game_title_for, Tx.s(R.string.game_3d_scene), g.name), box).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** Game language (DM_LANG, GameLanguage): the phone's language first (the default), then the console's languages; a game without the one picked uses one it has */
    static void language(android.app.Activity a, Game g, Runnable done) {   // the in-game panel's shortcut too
        String[] labels = GameLanguage.labels(Languages.phoneTag());
        String m = Setting.LANGUAGE.get(a, g.titleId);
        int checked = m == null ? 0 : 1 + Math.max(0, Arrays.asList(GameLanguage.CODES).indexOf(m));
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.game_game_language), g.name)).setSingleChoiceItems(labels, checked, (x, w) -> {
            Setting.LANGUAGE.set(a, g.titleId, w == 0 ? null : GameLanguage.CODES[w - 1]);
            x.dismiss();
            done.run();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** A choice made under Advanced (a game with presets) stores Advanced, so the choices are not taken for a preset they happen to match (ResPresets.current) */
    private static void keepAdvanced(MainActivity a, Game g) {
        if (!ResPresets.presets(Profile.of(g.titleId)).isEmpty()) Setting.RES_PRESET.set(a, g.titleId, ResPresets.ADVANCED);
    }

    /** The window list's title: Window under a game's Advanced (it has presets), Resolution otherwise */
    private static String windowTitle(Game g) { return ResPresets.presets(Profile.of(g.titleId)).isEmpty() ? Tx.s(R.string.render_res_title) : Tx.s(R.string.game_window); }

    private static void resolution(MainActivity a, Game g, Runnable done) {
        Profile mp = Profile.of(g.titleId);
        String[] modes = mp != null ? mp.modes() : null;
        if (modes != null) {   // a game with one docked and one handheld row (Profile.modes): those two choices only, as Display shows its two
            new PadFocus.Builder(a).setTitle(windowTitle(g) + " · " + g.name).setSingleChoiceItems(new String[] {mp.modeLabel(0), mp.modeLabel(1)},
                    mp.modeOf(Prefs.gameWindow(a, g.titleId)), (x, w) -> {
                Setting.WINDOW.set(a, g.titleId, modes[w]);
                keepAdvanced(a, g);
                x.dismiss();
                done.run();
            }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            return;
        }
        String[] labels = new String[Prefs.WINDOWS.length + 1];
        labels[0] = Profile.autoMode(mp) && (mp == null || mp.extras == null || mp.extras.window.isEmpty()) ? autoSize() : Tx.s(R.string.game_default_value, Prefs.windowName(Prefs.defaultWindow(a, g.titleId), false));
        { Profile lp = Profile.of(g.titleId); for (int li = 0; li < Prefs.WINDOWS.length; li++) labels[li + 1] = lp != null ? lp.windowLabel(Prefs.WINDOWS[li], Prefs.WINDOW_NAMES[li]) : Prefs.WINDOW_NAMES[li]; }   // a choice the game draws at another size says so (Profile.windowLabel)
        int checked = Setting.WINDOW.own(a, g.titleId) ? 1 + Math.max(0, Arrays.asList(Prefs.WINDOWS).indexOf(Prefs.gameWindow(a, g.titleId))) : 0;
        new PadFocus.Builder(a).setTitle(windowTitle(g) + " · " + g.name).setSingleChoiceItems(labels, checked, (x, w) -> {
            Setting.WINDOW.set(a, g.titleId, w == 0 ? null : Prefs.WINDOWS[w - 1]);
            keepAdvanced(a, g);
            x.dismiss();
            done.run();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** Display: Fit keeps the game's 16:9 picture with bars on a screen of another shape; Stretch fills the screen (DM_VK_STRETCH), the touch mapping with it */
    private static void display(MainActivity a, Game g, Runnable done) {
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.game_fit_to_screen), g.name)).setSingleChoiceItems(Tx.arr(R.array.arr_display), Setting.STRETCH.get(a, g.titleId) ? 1 : 0, (x, w) -> {
            Setting.STRETCH.set(a, g.titleId, w == 1);
            x.dismiss();
            done.run();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private static void xbox(MainActivity a, Game g, Runnable done) {   // Default first: the game follows Settings again
        String[] labels = new String[Tx.arr(R.array.arr_xbox).length + 1];
        labels[0] = Tx.s(R.string.game_default_settings_value, Prefs.xboxLabel(Setting.XBOX_LABELS.get(a)));
        System.arraycopy(Tx.arr(R.array.arr_xbox), 0, labels, 1, Tx.arr(R.array.arr_xbox).length);
        int checked = Setting.XBOX_LABELS.own(a, g.titleId) ? Setting.XBOX_LABELS.get(a, g.titleId) + 1 : 0;
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.game_xbox_button_labels), g.name)).setSingleChoiceItems(labels, checked, (x, w) -> {
            Setting.XBOX_LABELS.set(a, g.titleId, w == 0 ? null : w - 1);
            x.dismiss();
            done.run();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private static void cap(MainActivity a, Game g, Runnable done) {
        boolean own60 = Prefs.has60(g.titleId) && Prefs.fpsCap(a) < 0;   // its default is 60 fps (VersionExtras.fps60)
        if (FrameLimit.usesLimit(a, g.titleId, false)) {   // a frame limit, no locking (Prefs.PACE_CAPS); default: the game's own rate for a game the host found no limiter for
            int[] list = Prefs.paceCaps(a, g.titleId);
            boolean timing = Prefs.fpsProfile(g.titleId);
            String[] labels = new String[list.length + (timing ? 2 : 1)];
            int pl = Prefs.profileLimit(g.titleId);   // the profile's own default (fps_limit), else the main screen's
            Integer rc = Prefs.recCap(a, g.titleId);
            if (timing) labels[0] = pl > 0 ? Tx.s(R.string.game_default_this_games, Prefs.paceLabel(g.titleId, pl)) : Tx.s(R.string.home_default);
            else labels[0] = own60 ? Tx.s(R.string.game_default_value, SettingsPage.capLabel(60)) : Prefs.ownRateCaps(a, g.titleId) ? Tx.s(R.string.game_this_game_picks_its_own) : rc != null ? Tx.s(R.string.game_recommended_value, Prefs.paceLabel(g.titleId, rc)) : pl > 0 ? Tx.s(R.string.game_default_this_games, Prefs.paceLabel(g.titleId, Prefs.paceOf(pl))) : Tx.s(R.string.game_default_settings_value, Prefs.paceLabel(g.titleId, Prefs.paceOf(Prefs.fpsCap(a))));
            int cur = Prefs.paceCap(a, g.titleId);
            int checked = timing && cur == 0 && Setting.FPS_CAP.own(a, g.titleId) ? labels.length - 1 : 0;
            if (timing) labels[labels.length - 1] = Tx.s(R.string.game_the_game_s_own);
            for (int k = 0; k < list.length; k++) { labels[k + 1] = Prefs.paceLabel(g.titleId, list[k]); if (Setting.FPS_CAP.own(a, g.titleId) && list[k] == cur) checked = k + 1; }
            new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.common_frame_rate_cap), g.name)).setSingleChoiceItems(labels, checked, (x, w) -> {
                Prefs.fpsCap(a, g.titleId, FrameLimit.choice(w, timing, list));
                x.dismiss(); done.run();
            }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            return;
        }
        int[] caps = Prefs.fpsCaps(g.titleId); int n = caps.length;
        String[] labels = new String[n + 2];
        Integer rc = Prefs.recCap(a, g.titleId);
        labels[0] = firstLabel(rc != null ? SettingsPage.capLabel(rc) : null, SettingsPage.capLabel(own60 ? 60 : Prefs.fpsCap(a)));
        labels[1] = SettingsPage.capLabel(-1);
        int checked = 0;
        boolean own = Setting.FPS_CAP.own(a, g.titleId);
        int cur = Prefs.fpsCap(a, g.titleId);
        if (own && cur < 0) checked = 1;
        for (int k = 0; k < n; k++) {
            labels[k + 2] = SettingsPage.capLabel(caps[k]);
            if (own && caps[k] == cur) checked = k + 2;
        }
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.common_frame_rate_cap), g.name)).setSingleChoiceItems(labels, checked, (x, w) -> {
            Prefs.fpsCap(a, g.titleId, w == 0 ? null : w == 1 ? -1 : caps[w - 2]);
            x.dismiss();
            done.run();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private static void driver(MainActivity a, Game g, Runnable done) {
        List<GpuDriver.Info> inst = GpuDriver.installed(a);
        GpuDriver.Info def = GpuDriver.selected(a);
        List<String> labels = new ArrayList<>();
        String rd = Prefs.recommendedDriver(a, g.titleId);   // the first choice is this phone's recommended driver when there is one (Prefs.recommendedDriver)
        labels.add(rd != null ? Tx.s(R.string.game_recommended_value, Prefs.recName(a, g.titleId, Recommend.DRIVER, Recommend.SYSTEM.equals(rd) ? "system" : rd)) : Tx.s(R.string.game_default_main_screens, def == null ? Tx.s(R.string.common_system) : def.label()));
        labels.add(Tx.s(R.string.game_system_the_phone_s_own));
        String c = GpuDriver.choice(a, g.titleId);
        int checked = c == null ? 0 : c.equals(GpuDriver.SYSTEM) ? 1 : 0;
        for (int k = 0; k < inst.size(); k++) {
            labels.add(inst.get(k).label());
            if (c != null && inst.get(k).dir.getName().equals(c)) checked = k + 2;
        }
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.common_gpu_driver), g.name)).setSingleChoiceItems(labels.toArray(new String[0]), checked, (x, w) -> {
            GpuDriver.choice(a, g.titleId, w == 0 ? null : w == 1 ? GpuDriver.SYSTEM : inst.get(w - 2).dir.getName());
            x.dismiss();
            done.run();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private static void env(MainActivity a, Game g, Runnable done) {
        EditText t = new EditText(a);
        t.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        t.setMinLines(4);
        t.setTypeface(android.graphics.Typeface.MONOSPACE);
        t.setTextSize(13);
        t.setHint("DM_WATCH_STALL=25");
        t.setText(Setting.EXTRA_LINES.get(a, g.titleId));
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(Ui.small(a, Tx.s(R.string.game_extra_env_explain, g.name)));
        Ui.add(box, t, 8);
        Ui.sheet(a, Tx.s(R.string.game_title_for, Tx.s(R.string.game_extra_environment), g.name), box).setPositiveButton(Tx.s(R.string.game_save), (x, w) -> { Prefs.gameEnv(a, g.titleId, t.getText().toString()); done.run(); })
                .setNeutralButton(Tx.s(R.string.game_clear), (x, w) -> { Prefs.gameEnv(a, g.titleId, null); done.run(); }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    static String dflt(boolean own, String v) { return v; }   // a row shows the value alone; the list's first choice says Default (Settings: …)

    /** The first choice of a list, which removes the game's own value: "Recommended (x)" where this phone has a recommendation (Prefs.recommended), else "Default (Settings: y)" */
    private static String firstLabel(String recName, String settingsValue) { return recName != null ? Tx.s(R.string.game_recommended_value, recName) : Tx.s(R.string.game_default_settings_value, settingsValue); }
    private static String recLabel(String[] names, String[] words, String recommended) { int i = Recommend.index(words, recommended); return i >= 0 && i < names.length ? names[i] : null; }

    /** A choice with firstLabel's choice first: picking it removes the game's own value (set(null)) */
    private static void choose(MainActivity a, String title, String[] items, String first, boolean own, int cur, java.util.function.Consumer<Integer> set, Runnable done) {
        String[] labels = new String[items.length + 1];
        labels[0] = first;
        System.arraycopy(items, 0, labels, 1, items.length);
        new PadFocus.Builder(a).setTitle(title).setSingleChoiceItems(labels, own ? cur + 1 : 0, (x, w) -> { set.accept(w == 0 ? null : w - 1); x.dismiss(); done.run(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** Console mode as a choice: 0 docked, 1 handheld (Profile.modeName); the game's own value, else the mode its Resolution starts it in (Profile.startMode) */
    private static int modeIndex(MainActivity a, Profile p, String id) { int m = Prefs.opMode(a, id); return m >= 0 ? 1 - m : defaultModeIndex(a, p, id); }
    private static int defaultModeIndex(MainActivity a, Profile p, String id) { return p == null ? 0 : 1 - p.startMode(Prefs.startWindow(a, id)); }

    private static String pictureSizeName(android.content.Context c, String id) { int k = Prefs.sizeChoice(c, id); return SettingLabels.pictureSizes(c, id)[k < 0 ? Prefs.sizeDefault(c, id) : k]; }

    private static void pictureSize(MainActivity a, Game g, Runnable done) {   // DM_AUTO_MODE at the next start (Prefs.sizeChoice)
        int own = Prefs.sizeChoice(a, g.titleId);
        choose(a, Tx.s(R.string.game_title_for, Tx.s(R.string.game_fast_or_sharp), g.name), SettingLabels.pictureSizes(a, g.titleId), SettingLabels.pictureSizeDefault(a, g.titleId), own >= 0, Math.max(own, 0),
               v -> Prefs.sizeChoice(a, g.titleId, v == null ? -1 : v), done);
    }

    private static void consoleMode(MainActivity a, Game g, Runnable done) {   // DM_OPMODE at the next start (Prefs.opMode); the first choice goes back to the profile's mode
        Profile p = Profile.of(g.titleId);
        int own = Prefs.opMode(a, g.titleId);
        choose(a, Tx.s(R.string.game_title_for, Tx.s(R.string.game_console_mode), g.name), new String[] {Profile.modeName(0), Profile.modeName(1)},
               Tx.s(R.string.game_default_value, Profile.modeName(defaultModeIndex(a, p, g.titleId))), own >= 0, own >= 0 ? 1 - own : 0,
               v -> Prefs.opMode(a, g.titleId, v == null ? -1 : 1 - v), done);
    }

    private static void holdResolution(MainActivity a, Game g, Runnable done) {   // DM_SCENE_HOLD at the next start (Prefs.sceneHold)
        int own = Setting.SCENE_HOLD.get(a, g.titleId);
        choose(a, Tx.s(R.string.game_title_for, Tx.s(R.string.game_hold_resolution), g.name), new String[] {Tx.s(R.string.game_on), Tx.s(R.string.game_off)},
               Tx.s(R.string.game_default_value, Tx.s(R.string.game_automatic)), own >= 0, own == 0 ? 1 : 0, v -> Prefs.sceneHold(a, g.titleId, v == null ? -1 : 1 - v), done);
    }

    private static void upscaler(MainActivity a, Game g, Runnable done) {   // the Upscaler (GameUpscaler: DM_VK_NDSR and the present's scaling); the in-game panel changes it live
        choose(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_upscaler), g.name), Tx.arr(R.array.arr_upscaler_modes), firstLabel(recLabel(Tx.arr(R.array.arr_upscaler_modes), Recommend.UPSCALERS, Prefs.rec(a, g.titleId, Recommend.UPSCALER)), Tx.arr(R.array.arr_upscaler_modes)[GameUpscaler.mode(a)]), Setting.UPSCALER.own(a, g.titleId), GameUpscaler.mode(a, g.titleId),
               v -> { GameUpscaler.mode(a, g.titleId, v); if (GameUpscaler.fsr4(a, g.titleId)) NpuSettings.offer(a, g.titleId); }, done);
    }

    private static void sharpness(MainActivity a, Game g, Runnable done) {   // FSR's RCAS sharpening (GameUpscaler, DM_VK_NDSR_SHARP)
        choose(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_fsr_sharpness), g.name), Tx.arr(R.array.arr_fsr_sharp), firstLabel(null, GameUpscaler.sharpName(Setting.SHARPNESS.get(a))), Setting.SHARPNESS.own(a, g.titleId),
               GameUpscaler.sharpIndex(Setting.SHARPNESS.get(a, g.titleId)), v -> GameUpscaler.sharp(a, g.titleId, v == null ? null : GameUpscaler.SHARPS[v]), done);
    }

    private static void screenScale(MainActivity a, Game g, Runnable done) {   // the present's scaling (GameUpscaler.screen, DM_VK_PRESENT_SCALE); the in-game panel changes it live
        choose(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_screen_scaling), g.name), Tx.arr(R.array.arr_screen_scale),
               GameUpscaler.screenDefaultLabel(a, g.titleId), DlssTune.screenValid(Setting.SCREEN_SCALING.chosen(a, g.titleId)),
               GameUpscaler.screen(a, g.titleId), v -> GameUpscaler.screen(a, g.titleId, v), done);
    }

    private static void screenSharp(MainActivity a, Game g, Runnable done) {   // the present's FSR 1 RCAS under Screen scaling (the same ndsr_sharp as FSR sharpness, DM_VK_FSR_SHARP)
        choose(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_screen_sharpness), g.name), Tx.arr(R.array.arr_fsr_sharp), firstLabel(null, GameUpscaler.sharpName(Setting.SHARPNESS.get(a))), Setting.SHARPNESS.own(a, g.titleId),
               GameUpscaler.sharpIndex(Setting.SHARPNESS.get(a, g.titleId)), v -> GameUpscaler.sharp(a, g.titleId, v == null ? null : GameUpscaler.SHARPS[v]), done);
    }

    private static void dlssMode(MainActivity a, Game g, Runnable done) {   // the DLSS stand-in's mode (GameUpscaler.dlssMode, DM_VK_DLSS); the in-game panel changes it live
        choose(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_game_upscaler), g.name), Tx.arr(R.array.arr_dlss_modes), firstLabel(recLabel(Tx.arr(R.array.arr_dlss_modes), Recommend.DLSS_MODES, Prefs.rec(a, g.titleId, Recommend.UPSCALER)), Tx.arr(R.array.arr_dlss_modes)[DlssTune.MODE_DEFAULT]), Setting.DLSS_MODE.own(a, g.titleId), GameUpscaler.dlssMode(a, g.titleId),
               v -> { GameUpscaler.dlssMode(a, g.titleId, v); if (GameUpscaler.fsr4(a, g.titleId)) NpuSettings.offer(a, g.titleId); }, done);
    }

    private static void clarity(MainActivity a, Game g, Runnable done) {   // the GSR2 stand-in's clarity step (DlssTune, DM_VK_GSR2_CLARITY); the in-game panel changes it live
        StepSlider.dialog(a, Tx.s(R.string.game_motion_clarity), " · " + g.name, DlssTune.clarityNames(), Setting.MOTION_CLARITY.get(a, g.titleId), DlssTune.CLARITY_LEFT, DlssTune.CLARITY_RIGHT,
                          DlssTune.clarityName(DlssTune.CLARITY_DEFAULT), Setting.MOTION_CLARITY.own(a, g.titleId), v -> GameUpscaler.clarity(a, g.titleId, v), done);
    }
    private static void dlssSharp(MainActivity a, Game g, Runnable done) {   // the DLSS stand-in's RCAS (DlssTune, DM_VK_DLSS_SHARP; GSR 2's and FSR 1's); the in-game panel changes it live
        StepSlider.dialog(a, DlssTune.sharpTitle(GameUpscaler.dlssMode(a, g.titleId)), " · " + g.name, DlssTune.sharpNames(), Setting.DLSS_SHARPNESS.get(a, g.titleId), Tx.s(R.string.game_softer), Tx.s(R.string.game_sharper),
                          DlssTune.sharpName(DlssTune.SHARP_DEFAULT), Setting.DLSS_SHARPNESS.own(a, g.titleId), v -> GameUpscaler.dlssSharp(a, g.titleId, v), done);
    }

    private static String driverFeaturesLabel(MainActivity a, String id) {   // Automatic, or how many differ from the driver's own choice
        String own = Setting.DRIVER_FEATURES.get(a, id);
        return own.isEmpty() ? Tx.s(R.string.game_automatic) : Tx.s(R.string.game_driver_features_changed, own.split(",").length);
    }
    private static void driverFeatures(MainActivity a, Game g, Runnable done) {   // Readiness.DRIVER_FEATURES (TU_DEBUG); read when the game starts
        List<String> own = Arrays.asList(Setting.DRIVER_FEATURES.get(a, g.titleId).split(","));
        String[] flags = Readiness.DRIVER_FEATURES;
        boolean[] on = new boolean[flags.length];
        for (int k = 0; k < on.length; k++) on[k] = own.contains(flags[k]) != Readiness.driverFeatureDefault(k);
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.game_driver_features_title), g.name))
                .setMultiChoiceItems(Tx.arr(R.array.game_driver_features), on, (x, k, v) -> on[k] = v)
                .setPositiveButton(Tx.s(R.string.game_save), (x, w) -> {
                    List<String> changed = new ArrayList<>();
                    for (int k = 0; k < on.length; k++) if (on[k] != Readiness.driverFeatureDefault(k)) changed.add(flags[k]);
                    Setting.DRIVER_FEATURES.set(a, g.titleId, String.join(",", changed));
                    done.run();
                })
                .setNeutralButton(Tx.s(R.string.game_automatic), (x, w) -> { Setting.DRIVER_FEATURES.set(a, g.titleId, ""); done.run(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }
    private static void ramSaver(MainActivity a, Game g, Runnable done) {   // Prefs.ramSaverLevel (DM_VK_RAM_SAVER); read when the game starts
        StepSlider.dialog(a, Tx.s(R.string.game_ram_saver), " · " + g.name, Prefs.ramSaverNames(), Prefs.ramSaverLevel(a, g.titleId), null, null, Prefs.ramSaverNames()[Prefs.ramSaverDefault(a, g.titleId)],
                          Prefs.ownRamSaver(a, g.titleId), v -> Prefs.ramSaverLevel(a, g.titleId, v), done);
    }
    private static void texDetail(MainActivity a, Game g, Runnable done) {   // soft textures (Prefs.texDetail: DM_VK_TEX_SOFT, DM_VK_TEX_SOFT_LEVELS); read when the game starts
        StepSlider.dialog(a, Tx.s(R.string.game_texture_detail), " · " + g.name, Prefs.texDetailChoices(), Prefs.texDetailChoice(a, g.titleId), null, null, null,
                          true, v -> Prefs.texDetail(a, g.titleId, v == null || v == 0 ? null : v - 1), done);
    }
    private static void motionSens(MainActivity a, Game g, Runnable done) {   // the phone's gyro scale (Prefs.MOTION_PCT, DM_MOTION_SENS); read when the game starts
        StepSlider.dialog(a, Tx.s(R.string.game_motion_sensitivity), " · " + g.name, Prefs.MOTION_NAMES, Prefs.motionSens(a, g.titleId), "Slower", "Faster",
                          Prefs.MOTION_NAMES[Prefs.MOTION_DEFAULT], Setting.MOTION_SENSITIVITY.own(a, g.titleId), v -> Prefs.motionSens(a, g.titleId, v), done);
    }
    private static void volume(MainActivity a, Game g, Runnable done) {   // the app's volume for this game (Setting.VOLUME, DM_AUDIO_VOLUME); the in-game panel changes it live
        StepSlider.dialog(a, Tx.s(R.string.common_volume), " · " + g.name, AppVolume.names(), AppVolume.stepOf(Setting.VOLUME.get(a, g.titleId)),
                AppVolume.label(AppVolume.MIN), AppVolume.label(AppVolume.MAX), AppVolume.label(Setting.VOLUME.get(a)),
                Setting.VOLUME.own(a, g.titleId), v -> Setting.VOLUME.set(a, g.titleId, v == null ? null : AppVolume.pctOfStep(v)), done);
    }
    private static void drs(MainActivity a, Game g, Runnable done) {   // the render size's range (Prefs.DRS), from the next start; the in-game panel changes it live
        DrsSlider.dialog(a, " · " + g.name, Setting.DRS.get(a, g.titleId), firstLabel(recLabel(Prefs.DRS_NAMES, Recommend.DRS_VALUES, Prefs.rec(a, g.titleId, Recommend.DRS)), Prefs.DRS_NAMES[Setting.DRS.get(a)]), Setting.DRS.own(a, g.titleId), v -> Setting.DRS.set(a, g.titleId, v), done);
    }

    /** The profile's aspect variants' labels ("4:3"): its variant rows labelled w:h */
    static List<String> aspects(Profile p) {
        List<String> out = new ArrayList<>();
        if (p == null) return out;
        for (String v : p.variants.split(",")) { int eq = v.indexOf('='); if (eq > 0 && v.substring(eq + 1).matches("[0-9]+:[0-9]+")) out.add(v.substring(eq + 1)); }
        for (String v : p.shapes().split(",")) if (v.matches("[0-9]+:[0-9]+") && !out.contains(v)) out.add(v);   // the host follows these with the game's 3D cameras (no module variant)
        if (!p.shapes().isEmpty() || p.aspectVariant(ScreenShape.CHOICE) != null) out.add(ScreenShape.CHOICE);   // last: the window's own shape, for a game that follows any shape (host cameras, or a variant labelled "screen")
        return out;
    }

    static String aspectLabel(android.content.Context a, String id) {
        String l = Setting.ASPECT.get(a, id);
        Profile p = Profile.of(id);
        if (ScreenShape.CHOICE.equals(l) && aspects(p).contains(l)) return "Screen shape";
        return l == null || !aspects(p).contains(l) ? "16:9 (as shipped)" : l + (p.aspectVariant(l) != null ? Tx.s(R.string.game_aspect_native) : Tx.s(R.string.game_aspect_3d_view));
    }

    /** Aspect ratio: as shipped, or a native aspect mod (the pack holds both, so it takes effect at the next start without Prepare); 4:3 shows the picture at 4:3, filling a
     *  4:3 screen and with side bars on a wider one (Display › Stretch still fills the screen). Screen shape (a game whose cameras follow any shape) is the game window's own
     *  shape, taken at the start (ScreenShape), so the picture fills the screen */
    private static void aspect(MainActivity a, Game g, Runnable done) {
        List<String> as = aspects(Profile.of(g.titleId));
        String[] labels = new String[as.size() + 1];
        labels[0] = Tx.s(R.string.game_16_9_as_shipped);
        for (int k = 0; k < as.size(); k++) labels[k + 1] = ScreenShape.CHOICE.equals(as.get(k)) ? "Screen shape (the picture fills the window; applies at the next start)"
                    : as.get(k) + (Profile.of(g.titleId).aspectVariant(as.get(k)) != null ? Tx.s(R.string.game_aspect_native_laid_out, as.get(k))
                    : Tx.s(R.string.game_aspect_3d_follows));
        String cur = Setting.ASPECT.get(a, g.titleId);
        int checked = cur == null ? 0 : Math.max(0, as.indexOf(cur) + 1);
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_title_for, Tx.s(R.string.game_aspect_ratio), g.name)).setSingleChoiceItems(labels, checked, (x, w) -> {
            Setting.ASPECT.set(a, g.titleId, w == 0 ? null : as.get(w - 1));
            x.dismiss();
            done.run();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }
}
