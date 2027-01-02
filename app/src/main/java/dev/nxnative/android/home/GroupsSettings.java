package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.ui.Look;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.updates.Updater;

import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;
import java.util.function.IntConsumer;

/** Asterwake's settings in the Groups look. The rows are the ones SettingsPage.buildSettingsInto makes for every look; here they are sorted into six sections
 *  by what a person looks for, the plain ones first. A row this list does not know still shows, in the section its card belongs to (HOME_OF) */
public final class GroupsSettings {
    private GroupsSettings() {}

    private static final int LOOK = 0, ALL = 1, CONTROLS = 2, SAVES = 3, HELP = 4, ADVANCED = 5;
    public static final int SECTIONS = 6;

    /** Where a card's rows go when ROWS does not name them, in the order buildSettingsInto adds its cards: updates, appearance, display, controls, system, defaults, help, about */
    private static final int[] HOME_OF = {HELP, LOOK, ALL, CONTROLS, SAVES, ALL, HELP, HELP};

    private static final int[][] ROWS = {
            {R.string.settings_language_title, R.string.settings_home_layout, R.string.settings_game_colours, R.string.settings_ui_sounds, R.string.settings_my_sound, R.string.settings_ui_haptics,
                    R.string.settings_lower_screen, R.string.companion_title},
            {R.string.common_resolution, R.string.common_frame_rate_cap, R.string.common_dynamic_resolution, R.string.common_upscaler, R.string.common_fsr_sharpness, R.string.common_vivid,
                    R.string.settings_frame_generation, R.string.settings_npu, R.string.common_volume, R.string.settings_play_with_other_apps_sound, R.string.settings_overlay,
                    R.string.common_gpu_driver, R.string.common_use_fast_cores, R.string.common_time_of_day, R.string.settings_building_shaders_label, R.string.prepare_only_charging},
            {R.string.common_on_screen_controls, R.string.settings_touch_roll, R.string.common_button_mapping, R.string.common_stick_dead_zone, R.string.common_stick_sensitivity, R.string.common_stick_dpad, R.string.common_rumble, R.string.settings_joy_pair, R.string.game_xbox_button_labels, R.string.common_screen_rotation,
                    R.string.settings_controller_in_game_panel, R.string.settings_show_hide_button},
            {R.string.common_users, R.string.settings_backup_before_update, R.string.common_folders, R.string.settings_storage, R.string.home_import_keys_file,
                    R.string.settings_online_details, R.string.settings_keep_the_screen_on_while},
            {R.string.common_check_for_updates, R.string.common_readiness_check, R.string.settings_graphics_self_test, R.string.report_problem, R.string.common_share_log, R.string.settings_project_page,
                    R.string.settings_discord, R.string.settings_update_channel},
            {R.string.game_advanced_switches, R.string.settings_shader_workers, R.string.settings_debug_logs, R.string.settings_startup_log, R.string.settings_tester_settings,
                    R.string.settings_adb_control_debug, R.string.settings_sample_games}
    };

    /** They change nothing in this look, which has its own colours and pictures: the choices are kept for the other looks */
    private static final int[] OTHER_LOOKS = {R.string.settings_theme, R.string.settings_background, R.string.settings_card_style};

    private static final class Item {
        final View view;
        final int section, place;
        Item(View view, int section, int place) { this.view = view; this.section = section; this.place = place; }
    }

    private static GroupsPage.Part part(int name, int about, int[] look) { return new GroupsPage.Part(Tx.s(name), Tx.s(about), look); }

    public static void show(MainActivity a, LinearLayout outer, int open, IntConsumer pick, Runnable back) {
        List<GroupsPage.Part> parts = List.of(
                part(R.string.groups_look, R.string.groups_about_look, Look.LOOK),
                part(R.string.groups_all, R.string.groups_about_all_games, Look.GAMES),
                part(R.string.common_controls, R.string.groups_about_controls, Look.CONTROLS),
                part(R.string.groups_saves_files, R.string.groups_about_saves_files, Look.FILES),
                part(R.string.common_help, R.string.groups_about_help, Look.HELP),
                part(R.string.settings_advanced, R.string.groups_about_advanced, Look.ADVANCED));
        GroupsPage page = new GroupsPage(a, parts, open, pick, Tx.s(R.string.groups_app_settings), () -> Updater.versionText(a), back);
        outer.addView(page, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        a.groupsPage = page;
        // The page has measured the window and knows whether it has a help panel.
        LinearLayout built = new LinearLayout(a);
        a.settings.buildSettingsInto(built);
        LinearLayout card = null;
        for (Item i : sorted(built)) {
            if (i.section >= 0 && i.section != open) continue;
            ((ViewGroup) i.view.getParent()).removeView(i.view);
            if (!(i.view instanceof Ui.Setting.Row)) { Ui.add(page.pane, i.view, page.pane.getChildCount() == 0 ? 0 : 8); continue; }
            if (card == null) card = Ui.add(page.pane, Ui.listCard(a), page.pane.getChildCount() == 0 ? 0 : 8);
            card.addView(i.view);
        }
    }

    /** Every row of the built page with its section, in the order they show. Section -1: above the rows of every section (the file access card) */
    private static List<Item> sorted(LinearLayout built) {
        List<Item> all = new ArrayList<>();
        int card = -1;
        for (int k = 1; k < built.getChildCount(); k++) {   // child 0 is the page's header
            View v = built.getChildAt(k);
            if (SettingsPage.sectionLabel(v) != null) card++;
            else if (card < 0) all.add(new Item(v, -1, 0));
            else if (rows(v)) for (int j = 0; j < ((ViewGroup) v).getChildCount(); j++) {
                Item i = item(((ViewGroup) v).getChildAt(j), card, k * 100 + j);
                if (i != null) all.add(i);
            }
            else if (!(v instanceof TextView)) all.add(new Item(v, HOME_OF[Math.min(card, HOME_OF.length - 1)], k * 100));   // About
        }
        all.sort((x, y) -> Integer.compare(x.place, y.place));
        return all;
    }

    private static boolean rows(View v) { return v instanceof ViewGroup && ((ViewGroup) v).getChildAt(0) instanceof Ui.Setting.Row; }

    /** A place under 100: named in ROWS */
    private static Item item(View v, int card, int seen) {
        int home = HOME_OF[Math.min(card, HOME_OF.length - 1)];
        if (!(v instanceof Ui.Setting.Row)) return new Item(v, home, seen);
        CharSequence title = ((Ui.Setting.Row) v).of.title.getText();
        for (int id : OTHER_LOOKS) if (Tx.s(id).contentEquals(title)) return null;
        for (int s = 0; s < ROWS.length; s++) for (int p = 0; p < ROWS[s].length; p++) if (Tx.s(ROWS[s][p]).contentEquals(title)) return new Item(v, s, p);
        return new Item(v, home, seen);
    }
}
