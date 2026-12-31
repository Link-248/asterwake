package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.Covers;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameMeta;
import dev.nxnative.android.options.CheatsUi;
import dev.nxnative.android.options.ModsUi;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.Look;
import dev.nxnative.android.ui.Ui;

import android.graphics.Bitmap;
import android.graphics.drawable.BitmapDrawable;
import android.view.KeyEvent;
import android.view.ViewGroup;
import android.widget.LinearLayout;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.function.IntConsumer;

/** A game's page in the Groups look: which sections it has and what its buttons do. The rows themselves are GameSettings.build's, the same as in the other looks. */
final class GroupsGame {
    static final String SPEED = "speed", ADVANCED = "advanced";
    private GroupsGame() {}

    static String[] keys(boolean all) {
        return all ? new String[] {GameSettings.PERFORMANCE, SPEED, GameSettings.GAME, GameSettings.SAVES, GameSettings.STORAGE, ADVANCED}
                : new String[] {GameSettings.SAVES, GameSettings.STORAGE};
    }

    private static GroupsPage.Part part(String key) {
        return switch (key) {
            case GameSettings.PERFORMANCE -> part(R.string.game_picture, R.string.groups_about_picture);
            case SPEED -> part(R.string.game_speed, R.string.groups_about_speed);
            case GameSettings.GAME -> part(R.string.groups_controls_sound, R.string.groups_about_controls_sound);
            case GameSettings.SAVES -> part(R.string.game_saves, R.string.groups_about_saves);
            case GameSettings.STORAGE -> part(R.string.groups_files_mods, R.string.groups_about_files);
            default -> part(R.string.settings_advanced, R.string.groups_about_advanced);
        };
    }

    private static GroupsPage.Part part(int name, int about) { return new GroupsPage.Part(Tx.s(name), Tx.s(about), null); }

    /** The page, on the screen and with an empty pane for the open section's rows. `reset` puts the game's settings back, null while there is nothing to put back. */
    static GroupsPage page(MainActivity a, LinearLayout outer, Game g, String[] keys, int open, IntConsumer pick, String play, int resetText, Runnable reset, Runnable close) {
        List<GroupsPage.Part> parts = new ArrayList<>();
        for (String k : keys) parts.add(part(k));
        GroupsPage page = new GroupsPage(a, parts, open, pick, g.name, () -> {
            long played = Prefs.playedMs(a, g.titleId);
            return played > 0 ? Tx.s(R.string.groups_played, GameSettings.playedTime(a, played)) : "";
        }, close);
        boolean ready = !GroupsHome.needsPreparing(g);
        if (!ready && Ondevice.shows(g)) page.act(() -> Ondevice.working(g) ? GroupsWork.brief(false) : null, "X", KeyEvent.KEYCODE_BUTTON_X, v -> GameSettings.work(a));
        if (play != null) page.act(() -> ready || !Ondevice.working(g) ? play : null, "X", KeyEvent.KEYCODE_BUTTON_X, v -> a.launch(g.listed(a)));
        if (ready && !Ondevice.shows(g) && a.addGames.updateOf(g) != null) page.act(() -> Tx.s(R.string.home_prepare_newer), "", KeyEvent.KEYCODE_UNKNOWN, v -> a.addGames.prepareNewer(g));
        if (reset != null) page.act(() -> Tx.s(resetText), "Y", KeyEvent.KEYCODE_BUTTON_Y, v -> reset.run());
        if (ready && Ondevice.shows(g)) page.act(() -> Ondevice.working(g) ? GroupsWork.brief(true) : null, "", KeyEvent.KEYCODE_UNKNOWN, v -> GameSettings.work(a));
        show(a, outer, g, page);
        return page;
    }

    /** Puts a page of the game on the screen, with the game's picture */
    static void show(MainActivity a, LinearLayout outer, Game g, GroupsPage page) {
        Bitmap own = Covers.bitmap(a, g);
        Look.set(Look.of(g.orderId(), null), true);
        if (own != null) page.cover(g.orderId(), new BitmapDrawable(a.getResources(), own));
        else GameMeta.loadControl(new File(g.gameDir), Edition.control(a, g), g.titleId, null, m -> { if (m.icon != null) page.cover(g.orderId(), new BitmapDrawable(a.getResources(), m.icon)); });
        outer.addView(page, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        a.groupsPage = page;
    }

    /**
     * Mods and cheats, for every game: replacement files over the RomFS, code mods (exefs/, exefs_patches/) built with Build with mods, and the cheats switch (off by default)
     * with its files; a profile's own file (game.tsv cheats) is listed with them. Then the game's picture and, in Groups, its name: the other looks have that in Home's menu.
     * Mods and cheats are those of the version Play starts (played: Edition.settings).
     */
    static void looks(MainActivity a, LinearLayout pane, Game g, Game played, Runnable again) {
        LinearLayout card = Ui.add(pane, Ui.listCard(a), Ui.groups() && pane.getChildCount() > 0 ? 2 : 0);
        ModsUi.row(a, played, s -> card.addView(s.view), again);
        CheatsUi.rows(a, played, s -> card.addView(s.view), again);
        card.addView(CoverUi.row(a, g, again).view);
        if (!Ui.groups()) return;
        card.addView(new Ui.Setting(a, "✏️", Tx.s(R.string.game_name_row), R.string.help_name, v -> a.grid.renameGame(g, again)).value(g.name).chevron(a).view);
        if (Game.renamed(a, g)) card.addView(new Ui.Setting(a, "↩️", Tx.s(R.string.home_reset_name), v -> { Game.rename(a, g, ""); a.refresh(); again.run(); }).view);
    }
}
