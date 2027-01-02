package dev.nxnative.android.home;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.MainActivity;
import dev.nxnative.android.PackService;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.controllers.PadMapUi;
import dev.nxnative.android.devices.DriverUi;
import dev.nxnative.android.devices.NpuDevice;
import dev.nxnative.android.devices.NpuSettings;
import dev.nxnative.android.devices.ReadinessActivity;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.options.AdvancedPage;
import dev.nxnative.android.options.StickUi;
import dev.nxnative.android.play.CompanionImport;
import dev.nxnative.android.play.Overlay;
import dev.nxnative.android.play.SelftestActivity;
import dev.nxnative.android.play.ThorLowerScreen;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.saves.UsersUi;
import dev.nxnative.android.settings.AdvancedSettings;
import dev.nxnative.android.settings.DrsSlider;
import dev.nxnative.android.settings.GameUpscaler;
import dev.nxnative.android.settings.GpuDriver;
import dev.nxnative.android.settings.Languages;
import dev.nxnative.android.settings.Lsfg;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.settings.TouchMode;
import dev.nxnative.android.settings.TimeOfDay;
import dev.nxnative.android.ui.AppVolume;
import dev.nxnative.android.ui.Look;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.StepSlider;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.ui.UiSound;
import dev.nxnative.android.updates.Reports;
import dev.nxnative.android.updates.Updater;

import android.content.Intent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.util.ArrayList;

/** The launcher settings, their sections on narrow and wide screens and the rows that change while the page is open. */
public final class SettingsPage {
    private final MainActivity a;

    public SettingsPage(MainActivity a) { this.a = a; }

    private TextView poppedText;   // Settings › About: "Stars popped: n" (null when Settings is not shown)
    private Ui.Setting overlayRow, workersRow, resRow, capRow, upsRow, sharpRow, drsRow, lsfgRow, gpuRow, updateRow, timeRow, channelRow;
    public int settingsOpen = -1;   // a narrow window: the section of Settings that is open, -1 for the list of sections
    public static int settingsGroup;   // the section of Settings the wide page shows

    public void popped(long n) { if (poppedText != null) poppedText.setText(poppedLine(n)); }
    public void clearCounter() { poppedText = null; }
    public void hide() { overlayRow = null; }

    public void updatesChanged() {
        if (updateRow != null) updateRow.value(Updater.versionText(a));
        if (channelRow != null) channelRow.value(Updater.channelValue(Updater.channel(a)));
    }

    private String poppedLine(long n) { return "Stars popped: " + java.text.NumberFormat.getIntegerInstance().format(n); }

    /** Asterwake's own page (Home's book button, Settings › Updates): its README, releases and install notes. Not the upstream Banana Native wiki, and not the repo's
     *  wiki/ folder: that is still upstream's copy, and its wiki-style links break outside a GitHub wiki */
    static final String PROJECT_URL = "https://github.com/Link-248/asterwake";
    private static final String DISCORD_URL = "https://discord.gg/BhS2X5UZ7n";

    // ---- Settings page ----

    private boolean defaultsOpen;   // "Defaults for all games" open (closed at first; kept while the page is rebuilt)

    public void buildSettings(LinearLayout target) {
        if (Ui.groups()) {
            settingsGroup = Math.max(0, Math.min(settingsGroup, GroupsSettings.SECTIONS - 1));
            GroupsSettings.show(a, target, settingsGroup, i -> { settingsGroup = i; a.build(); }, () -> a.page(false));
            return;
        }
        boolean narrow = a.getResources().getConfiguration().screenWidthDp < 600;
        // Wide: the page is built as one column as always, then cut at its section labels: the labels become the left list, one section's rows show at the right
        LinearLayout col = new LinearLayout(a);
        col.setOrientation(LinearLayout.VERTICAL);
        buildSettingsInto(col);
        java.util.List<String> names = new ArrayList<>();
        java.util.List<java.util.List<View>> groups = new ArrayList<>();
        java.util.List<View> before = new ArrayList<>();
        for (int k = 1; k < col.getChildCount(); k++) {   // child 0 is the header: replaced by the left column's back button and title
            View v = col.getChildAt(k);
            TextView label = sectionLabel(v);
            if (label != null) { names.add(label.getText().toString()); groups.add(new ArrayList<>()); }
            if (groups.isEmpty()) before.add(v); else groups.get(groups.size() - 1).add(v);
        }
        if (groups.isEmpty()) { buildSettingsInto(target); return; }
        if (narrow) { narrowSettings(target, col, names, groups, before); return; }
        settingsGroup = Math.max(0, Math.min(settingsGroup, groups.size() - 1));
        LinearLayout body = new LinearLayout(a);
        body.setOrientation(LinearLayout.HORIZONTAL);
        target.addView(body, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        LinearLayout left = new LinearLayout(a);
        left.setOrientation(LinearLayout.VERTICAL);
        android.widget.ScrollView ls = new android.widget.ScrollView(a);
        ls.setVerticalScrollBarEnabled(false);
        ls.addView(left);
        body.addView(ls, new LinearLayout.LayoutParams(a.dp(200), ViewGroup.LayoutParams.MATCH_PARENT));
        LinearLayout top = Ui.row(a);
        top.addView(Ui.back(a, v -> a.page(false)));
        TextView title = Ui.text(a, Tx.s(R.string.home_settings), 20, R.color.bn_text, 800);
        title.setAccessibilityHeading(true);
        title.setPadding(a.dp(10), 0, 0, 0);
        top.addView(title);
        left.addView(top);
        for (int k = 0; k < names.size(); k++) {
            int i = k;
            String e = sectionEmoji(names.get(k));
            TextView n = Ui.navItem(a, e, names.get(k).substring(0, 1).toUpperCase() + names.get(k).substring(1), k == settingsGroup, v -> { settingsGroup = i; a.build(); });
            n.setMinHeight(a.dp(38));
            Ui.add(left, n, k == 0 ? 8 : 0);
        }
        LinearLayout pane = a.newPane(body);
        for (View v : before) { col.removeView(v); pane.addView(v); }
        for (View v : new ArrayList<>(groups.get(settingsGroup))) { col.removeView(v); pane.addView(v); }
    }

    /** The emoji of a Settings section, by its (translated) label */
    private static String sectionEmoji(String label) {
        String[][] map = {{Tx.s(R.string.settings_updates), "\uD83D\uDD04"}, {Tx.s(R.string.common_appearance), "\uD83C\uDF17"}, {Tx.s(R.string.common_display), "\uD83D\uDDA5\uFE0F"},
                {Tx.s(R.string.common_controls), "\uD83D\uDD79\uFE0F"}, {Tx.s(R.string.common_defaults_for_all_games), "\uD83C\uDF9B\uFE0F"}, {Tx.s(R.string.common_system), "\u2699\uFE0F"},
                {Tx.s(R.string.common_help), "\uD83D\uDEDF"}, {Tx.s(R.string.common_about), "\u2139\uFE0F"}};
        for (String[] m : map) if (m[0].equals(label)) return m[1];
        return "\u2022";
    }

    /** A narrow window: first the list of sections (one tap opens one), then the section's rows under a header whose Back returns to the list */
    private void narrowSettings(LinearLayout target, LinearLayout col, java.util.List<String> names, java.util.List<java.util.List<View>> groups, java.util.List<View> before) {
        if (settingsOpen >= groups.size()) settingsOpen = -1;
        if (settingsOpen < 0) {
            target.addView(Ui.header(a, Ui.back(a, v -> a.page(false)), Tx.s(R.string.settings_settings), null));
            for (View v : before) { col.removeView(v); target.addView(v); }
            LinearLayout list = Ui.add(target, Ui.listCard(a), 10);
            for (int k = 0; k < names.size(); k++) {
                int i = k;
                String e = sectionEmoji(names.get(k));
                TextView n = Ui.navItem(a, e, names.get(k).substring(0, 1).toUpperCase() + names.get(k).substring(1), false, v -> { settingsOpen = i; a.build(); });
                n.setCompoundDrawablesRelativeWithIntrinsicBounds(null, null, Ui.icon(a, R.drawable.ic_chevron, R.color.bn_text_2), null);
                list.addView(n);
            }
            return;
        }
        String name = names.get(settingsOpen);
        target.addView(Ui.header(a, Ui.back(a, v -> { settingsOpen = -1; a.build(); }), name.substring(0, 1).toUpperCase() + name.substring(1), null));
        for (View v : before) { col.removeView(v); target.addView(v); }
        for (View v : new ArrayList<>(groups.get(settingsOpen))) {
            col.removeView(v);
            if (!"section".equals(v.getTag())) target.addView(v);   // the section's own label repeats the header
        }
    }

    /** The section label a view is or starts with (Ui.section's tag; "Defaults for all games" has it inside its head row), else null */
    static TextView sectionLabel(View v) {
        if ("section".equals(v.getTag()) && v instanceof TextView) return (TextView) v;
        if (v instanceof ViewGroup && ((ViewGroup) v).getChildCount() > 0) return sectionLabel(((ViewGroup) v).getChildAt(0));
        return null;
    }

    /** Settings › Appearance › Language: System default first, then each language by its own name (Languages); the system recreates the screens after a pick */
    private Ui.Setting languageRow() {
        Ui.Setting row = new Ui.Setting(a, "🌐", Tx.s(R.string.settings_language_title), R.string.help_language, null).chevron(a);
        row.value(Languages.current(a));
        row.view.setOnClickListener(v -> {
            String[] names = new String[Languages.LIST.length + 1];
            names[0] = Languages.systemLabel();
            for (int i = 0; i < Languages.LIST.length; i++) names[i + 1] = Languages.LIST[i].label();
            Languages.Lang cur = Languages.picked(a);
            int sel = 0;
            for (int i = 0; i < Languages.LIST.length; i++) if (Languages.LIST[i] == cur) sel = i + 1;
            new PadFocus.Builder(a).setTitle(Tx.s(R.string.settings_language_title))
                    .setSingleChoiceItems(names, sel, (d, w) -> { d.dismiss(); Languages.apply(a, w == 0 ? null : Languages.LIST[w - 1]); })
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        });
        return row;
    }

    void buildSettingsInto(LinearLayout content) {
        a.clearHome();
        content.addView(Ui.header(a, Ui.back(a, v -> a.page(false)), Tx.s(R.string.settings_settings), null));

        // Updates first, so the version and the check are easy to find (Updater: the release app also checks at every fresh start)
        Ui.add(content, Ui.section(a, Tx.s(R.string.settings_updates)), 16);
        LinearLayout upd = settingsCard(content);
        updateRow = new Ui.Setting(a, "🔄", Tx.s(R.string.common_check_for_updates), v -> Updater.checkNow(a)).chevron(a);
        upd.addView(updateRow.view);
        channelRow = Updater.channelSetting(a);   // Update channel: Stable, Hotfix or Preview; names a newer release on another channel
        upd.addView(channelRow.view);
        String runLine = Updater.runningBuild(Updater.channel(a));   // what kind of build this is: a preview or a hotfix says so; a weekly release says nothing
        if (!runLine.isEmpty()) Ui.add(upd, Ui.small(a, runLine), 8);
        Updater.seen(a);   // Settings shows the waiting update: the dot goes (a critical one keeps it)
        upd.addView(Setting.BACKUP_BEFORE_UPDATE.toggle(a, null).view);   // UpdateBackupUi: the saves outside app storage before an update installs
        upd.addView(new Ui.Setting(a, "📖", Tx.s(R.string.settings_project_page), v -> a.openLink(PROJECT_URL)).chevron(a)
                .value(Tx.s(R.string.settings_project_page_note)).view);
        upd.addView(new Ui.Setting(a, "💬", Tx.s(R.string.settings_discord), v -> a.openLink(DISCORD_URL)).chevron(a)
                .value(Tx.s(R.string.settings_discord_note)).view);

        Ui.add(content, Ui.section(a, Tx.s(R.string.common_appearance)), Ui.SECTION_GAP);
        LinearLayout look = settingsCard(content);
        look.addView(languageRow().view);
        Ui.Setting theme = Setting.THEME.row(a, null).chevron(a);
        theme.view.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(Tx.s(R.string.settings_theme))
                .setSingleChoiceItems(Tx.arr(R.array.arr_theme), Setting.THEME.get(a), (d, w) -> { Setting.THEME.set(a, w); d.dismiss(); NxApp.applyTheme(a); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        theme.value(Tx.arr(R.array.arr_theme)[Setting.THEME.get(a)]);
        look.addView(theme.view);
        Ui.Setting bg = Setting.BACKGROUND.row(a, null).chevron(a);
        bg.view.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(Tx.s(R.string.settings_background))
                .setSingleChoiceItems(Tx.arr(R.array.arr_background), Setting.BACKGROUND.get(a), (d, w) -> {
                    d.dismiss();
                    if (w == 2) {   // a picture: pick it first, the choice is kept once it is read
                        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("image/*");
                        a.startActivityForResult(i, MainActivity.PICK_BG);
                        return;
                    }
                    Setting.BACKGROUND.set(a, w);
                    a.background(w);
                    bg.value(Tx.arr(R.array.arr_background)[w]);
                }).setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        bg.value(Tx.arr(R.array.arr_background)[Setting.BACKGROUND.get(a)]);
        look.addView(bg.view);
        Ui.Setting lay = Setting.HOME_LAYOUT.row(a, null).chevron(a);
        lay.view.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(Tx.s(R.string.settings_home_layout))
                .setSingleChoiceItems(HomeLayout.names(), HomeLayout.place(HomeLayout.mode(a)), (d, w) -> {
                    d.dismiss();
                    boolean groups = Ui.groups();
                    Setting.HOME_LAYOUT.set(a, HomeLayout.at(w));
                    NxApp.applyTheme(a);
                    if (groups != Ui.groups()) { a.recreate(); return; }   // Groups dresses every page, not only Home
                    lay.value(HomeLayout.names()[w]);   // Home is built again when Settings closes
                }).setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        lay.value(HomeLayout.names()[HomeLayout.place(HomeLayout.mode(a))]);
        look.addView(lay.view);
        if (Ui.groups()) look.addView(Setting.GAME_COLOURS.row(a, null)
                .toggle(a, Setting.GAME_COLOURS.get(a), (b, on) -> { Setting.GAME_COLOURS.set(a, on); Look.follow(on, true); }).view);
        Ui.Setting shape = Setting.CARD_STYLE.row(a, null).chevron(a);
        shape.view.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(Tx.s(R.string.settings_card_style))
                .setSingleChoiceItems(Tx.arr(R.array.arr_card_style), HomeLayout.style(a), (d, w) -> {
                    d.dismiss();
                    Setting.CARD_STYLE.set(a, w);
                    shape.value(Tx.arr(R.array.arr_card_style)[w]);   // Home is built again when Settings closes
                }).setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        shape.value(Tx.arr(R.array.arr_card_style)[HomeLayout.style(a)]);
        look.addView(shape.view);
        look.addView(Setting.UI_SOUNDS.row(a, null).toggle(a, Setting.UI_SOUNDS.get(a), (b, on) -> { Setting.UI_SOUNDS.set(a, on); if (on) UiSound.select(a); })
                .value(Tx.s(R.string.settings_a_tick_when_the_focus)).view);
        // The app's volume (AppVolume): every game and the UI sounds; a game's own page and the in-game panel can set the game's own
        Ui.Setting vol = Setting.VOLUME.row(a, null).chevron(a);
        vol.note(Tx.s(R.string.settings_volume_note)).value(AppVolume.label(Setting.VOLUME.get(a)));
        vol.view.setOnClickListener(v -> StepSlider.dialog(a, Tx.s(R.string.common_volume), "", AppVolume.names(),
                AppVolume.stepOf(Setting.VOLUME.get(a)), AppVolume.label(AppVolume.MIN), AppVolume.label(AppVolume.MAX), null, true,
                i -> {
                    int pct = AppVolume.pctOfStep(i);
                    Setting.VOLUME.set(a, pct);
                    vol.value(AppVolume.label(pct));
                }, () -> {}));
        look.addView(vol.view);
        // Off (the default): a game asks for the audio focus, so its start pauses music or a video. On: no focus, they play beside the game and only a phone call
        // interrupts its sound (GameActivity.hostSetup, AudioFocus.interrupts). Read at the game's start
        look.addView(Setting.MIX_AUDIO.toggle(a, null).view);
        Ui.Setting snd = new Ui.Setting(a, "🎵", Tx.s(R.string.settings_my_sound), null).chevron(a);
        snd.view.setOnClickListener(v -> {
            if (UiSound.custom(a).isFile()) new PadFocus.Builder(a).setTitle(Tx.s(R.string.settings_my_sound)).setItems(new String[]{Tx.s(R.string.settings_pick_another_sound), Tx.s(R.string.settings_use_the_built_in_sounds)}, (d, w) -> {
                if (w == 0) pickSound(); else { UiSound.clearCustom(a); snd.value(Tx.s(R.string.settings_built_in)); }
            }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            else pickSound();
        });
        snd.value(UiSound.custom(a).isFile() ? Tx.s(R.string.settings_your_sound) : Tx.s(R.string.settings_built_in));
        look.addView(snd.view);
        look.addView(Setting.UI_HAPTICS.toggle(a, null).view);
        if (BuildConfig.DEBUG) look.addView(Setting.SAMPLE_GAMES.toggle(a, null, () -> a.refresh()).view);

        Ui.add(content, Ui.section(a, Tx.s(R.string.common_display)), Ui.SECTION_GAP);
        LinearLayout play = settingsCard(content);
        Ui.add(content, Ui.section(a, Tx.s(R.string.common_controls)), Ui.SECTION_GAP);
        LinearLayout ctl = settingsCard(content);
        Ui.add(content, Ui.section(a, Tx.s(R.string.common_system)), Ui.SECTION_GAP);
        LinearLayout sys = settingsCard(content);
        // what the old Home had in its top bar: the players, the console's keys and the NPU's setup
        sys.addView(new Ui.Setting(a, "\uD83D\uDC64", Tx.s(R.string.common_users), v -> a.openUsers()).chevron(a).value(UsersUi.summary(a)).view);
        sys.addView(new Ui.Setting(a, "\uD83D\uDD11", Tx.s(R.string.home_import_keys_file), v -> a.addGames.pickNspKeys(null)).chevron(a).view);
        if (NpuSettings.AVAILABLE)
            sys.addView(new Ui.Setting(a, "\uD83E\uDDE0", Tx.s(R.string.settings_npu), R.string.help_npu, v -> NpuDevice.home(a)).chevron(a).value(NpuDevice.soc()).view);
        // Every default a game inherits and its own page can override: one collapsed group, after the settings that only exist here
        LinearLayout perf = defaultsGroup(content);
        overlayRow = Setting.OVERLAY.row(a, v -> overlayItems(false))
                .toggle(a, Setting.OVERLAY.get(a), (b, on) -> { Setting.OVERLAY.set(a, on); refreshSettings(); });
        play.addView(overlayRow.view);
        if (ThorLowerScreen.presentationDisplay(a) != null) {
            String[] choices = Tx.arr(R.array.arr_lower_screen);
            String title = Tx.s(R.string.settings_lower_screen);
            Ui.Setting row = Setting.LOWER_SCREEN.row(a, null).chevron(a).value(choices[Setting.LOWER_SCREEN.get(a)]);
            row.view.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(title)
                    .setSingleChoiceItems(choices, Setting.LOWER_SCREEN.get(a), (d, w) -> {
                        Setting.LOWER_SCREEN.set(a, w);
                        row.value(choices[w]);
                        d.dismiss();
                    }).setNegativeButton(Tx.s(R.string.common_cancel), null).show());
            play.addView(row.view);
            play.addView(new Ui.Setting(a, "📊", Overlay.lowerTitle(), v -> overlayItems(true)).chevron(a).view);
            play.addView(new Ui.Setting(a, "🖥️", Tx.s(R.string.companion_title),
                    v -> a.startActivity(new Intent(a, CompanionImport.class))).chevron(a).view);
        }
        Ui.Setting labelRow = Setting.SHADER_LABEL.row(a, null).chevron(a);   // the small count over a game that builds shaders while it plays
        labelRow.value(Overlay.labelChoices()[Prefs.layerLabel(a)]).note(Tx.s(R.string.settings_building_shaders_label_note));
        labelRow.view.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(Tx.s(R.string.settings_building_shaders_label))
                .setSingleChoiceItems(Overlay.labelChoices(), Prefs.layerLabel(a), (d, w) -> { Setting.SHADER_LABEL.set(a, w); labelRow.value(Overlay.labelChoices()[w]); d.dismiss(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        play.addView(labelRow.view);
        play.addView(Setting.STARTUP_LOG.toggle(a, null).view);
        play.addView(Setting.DEBUG_LOGS.toggle(a, null).view);
        Ui.Setting touch = Setting.TOUCH_CONTROLS.row(a, null).chevron(a);
        touch.view.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(Tx.s(R.string.common_on_screen_controls))
                .setSingleChoiceItems(Tx.arr(R.array.arr_touch_mode), Setting.TOUCH_CONTROLS.get(a), (d, w) -> { Setting.TOUCH_CONTROLS.set(a, w); touch.value(touchLabel(w)); d.dismiss(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        touch.value(touchLabel(Setting.TOUCH_CONTROLS.get(a)));
        ctl.addView(touch.view);
        Ui.Setting rot = Setting.ROTATION.row(a, null).chevron(a);
        rot.view.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(Tx.s(R.string.common_screen_rotation))
                .setSingleChoiceItems(Tx.arr(R.array.arr_rotation), Setting.ROTATION.get(a) ? 1 : 0, (d, w) -> { Setting.ROTATION.set(a, w == 1); rot.value(rotationLabel(w == 1)); d.dismiss(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        rot.value(rotationLabel(Setting.ROTATION.get(a)));
        play.addView(rot.view);
        ctl.addView(Setting.TOUCH_BUTTON.toggle(a, null).view);
        ctl.addView(Setting.TOUCH_ROLL.toggle(a, null).view);
        // How a controller opens the in-game panel (PadPanel); the panel opens by touch with a swipe in from the right edge or Back
        Ui.Setting padPanel = Setting.PANEL_BUTTON.row(a, null).chevron(a);
        padPanel.view.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(Tx.s(R.string.common_open_the_in_game_panel))
                .setSingleChoiceItems(Tx.arr(R.array.arr_pad_open), Setting.PANEL_BUTTON.get(a), (d, w) -> { Setting.PANEL_BUTTON.set(a, w); padPanel.value(padPanelLabel(w)); d.dismiss(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        padPanel.value(padPanelLabel(Setting.PANEL_BUTTON.get(a)));
        ctl.addView(padPanel.view);
        resRow = Setting.WINDOW.row(a, v -> gameRes()).note(Ui.groups() ? Tx.s(R.string.help_resolution) : null).chevron(a);
        perf.addView(resRow.view);
        if (!Profile.anyResolution()) resRow.view.setVisibility(View.GONE);   // no game of this APK has a window_fn or graphics_scale lever: the default would do nothing
        capRow = Setting.FPS_CAP.row(a, v -> fpsCap()).chevron(a);
        perf.addView(capRow.view);
        ctl.addView(Setting.JOY_PAIR.toggle(a, null).view);
        ctl.addView(Setting.RUMBLE.toggle(a, null).view);
        perf.addView(Setting.FAST_CORES.toggle(a, null).view);
        Ui.Setting xbox = Setting.XBOX_LABELS.row(a, null).chevron(a);
        xbox.view.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_xbox_button_labels))
                .setSingleChoiceItems(Tx.arr(R.array.arr_xbox), Setting.XBOX_LABELS.get(a), (d, w) -> { Setting.XBOX_LABELS.set(a, w); xbox.value(Prefs.xboxLabel(w)); d.dismiss(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        xbox.value(Prefs.xboxLabel(Setting.XBOX_LABELS.get(a)));
        ctl.addView(xbox.view);
        Ui.Setting padMap = Setting.BUTTON_MAP.row(a, null).chevron(a);
        padMap.view.setOnClickListener(v -> PadMapUi.forDefault(a, () -> padMap.value(PadMapUi.label(a, null))));
        padMap.value(PadMapUi.label(a, null));
        ctl.addView(padMap.view);
        ctl.addView(StickUi.deadzone(a, null, () -> {}).view);
        ctl.addView(StickUi.sensitivity(a, null, () -> {}).view);
        ctl.addView(Setting.STICK_DPAD.toggle(a, null).view);
        upsRow = Setting.UPSCALER.row(a, v -> pick(Tx.s(R.string.common_upscaler), Tx.arr(R.array.arr_upscaler_modes), GameUpscaler.mode(a), w -> Setting.UPSCALER.set(a, w))).chevron(a);
        perf.addView(upsRow.view);
        sharpRow = Setting.SHARPNESS.row(a, v -> pick(Tx.s(R.string.common_fsr_sharpness), Tx.arr(R.array.arr_fsr_sharp), GameUpscaler.sharpIndex(Setting.SHARPNESS.get(a)),
                w -> Setting.SHARPNESS.set(a, GameUpscaler.SHARPS[w]))).chevron(a);
        perf.addView(sharpRow.view);
        perf.addView(Setting.VIVID.toggle(a, null).view);
        drsRow = Setting.DRS.row(a, v -> DrsSlider.dialog(a, "", Setting.DRS.get(a), null, true, w -> Setting.DRS.set(a, w),
                this::refreshSettings)).chevron(a);
        perf.addView(drsRow.view);
        lsfgRow = Setting.FRAME_GENERATION.row(a, v -> frameGen()).chevron(a);
        play.addView(lsfgRow.view);   // no per-game twin (the in-game panel has it): not a default, so it stays on the page
        gpuRow = Setting.GPU_DRIVER.row(a, v -> DriverUi.dialog(a, MainActivity.PICK_DRIVER)).chevron(a);   // custom GPU drivers (GpuDriver.java)
        sys.addView(gpuRow.view);
        timeRow = Setting.TIME_OF_DAY.row(a, v -> TimeOfDay.dialog(a, this::refreshSettings)).chevron(a);   // the clock the next start gives the game (Setting.TIME_OF_DAY → DM_TIME)
        sys.addView(timeRow.view);
        Ui.Setting advRow = new Ui.Setting(a, "🛠️", Tx.s(R.string.game_advanced_switches), null).chevron(a);   // every switch the host offers, by area, with search (AdvancedPage.java)
        advRow.view.setOnClickListener(v -> AdvancedPage.show(a, null, null, () -> advRow.value(AdvancedSettings.count(a, null) == 0 ? Tx.s(R.string.common_search_every_switch_each_starts) : Tx.n(R.plurals.common_n_set, AdvancedSettings.count(a, null), AdvancedSettings.count(a, null)))));
        advRow.value(AdvancedSettings.count(a, null) == 0 ? Tx.s(R.string.common_search_every_switch_each_starts) : Tx.n(R.plurals.common_n_set, AdvancedSettings.count(a, null), AdvancedSettings.count(a, null)));
        sys.addView(advRow.view);
        sys.addView(new Ui.Setting(a, "📁", Tx.s(R.string.common_folders), v -> Folders.dialog(a)).value(Tx.s(R.string.common_game_pack_and_save_folders)).chevron(a).view);
        sys.addView(new Ui.Setting(a, "🧹", Tx.s(R.string.settings_storage), v -> StorageUi.dialog(a)).value(Tx.s(R.string.settings_remove_leftovers_and_old_files)).chevron(a).view);   // (StorageUi.java)
        workersRow = Setting.SHADER_WORKERS.row(a, null).chevron(a);
        workersRow.note(Tx.s(R.string.settings_shader_workers_note));
        workersRow.view.setOnClickListener(v -> {
            int limit = PackService.shaderWorkerLimit(a, 0), wanted = Setting.SHADER_WORKERS.get(a);
            String[] choices = new String[limit + 1];
            choices[0] = Tx.s(R.string.game_auto) + " (" + limit + ")";
            for (int i = 1; i <= limit; i++) choices[i] = String.valueOf(i);
            new PadFocus.Builder(a).setTitle(Tx.s(R.string.settings_shader_workers))
                    .setSingleChoiceItems(choices, wanted <= limit ? wanted : -1, (d, w) -> {
                        Setting.SHADER_WORKERS.set(a, w);
                        refreshWorkers();
                        d.dismiss();
                    }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        });
        sys.addView(workersRow.view);
        // some phones stop or slow a background job once the screen is off (GitHub discussion 58): Home keeps the screen on while preparing (Ondevice), the service its wake lock
        sys.addView(Setting.KEEP_SCREEN_ON.toggle(a, null).view);
        sys.addView(Setting.ONLY_CHARGING.toggle(a, null).view);
        sys.addView(Setting.ONLINE_DETAILS.toggle(a, null)
                .notice(Tx.s(R.string.settings_online_details_note)).view);   // NetIcons
        // the game, pack and save folders, kept across updates (Folders.java)

        Ui.add(content, Ui.section(a, Tx.s(R.string.common_help)), Ui.SECTION_GAP);
        LinearLayout help = settingsCard(content);
        help.addView(new Ui.Setting(a, "📋", Tx.s(R.string.common_readiness_check), v -> a.startActivityForResult(new Intent(a, ReadinessActivity.class), ReadinessActivity.REQUEST))
                .value(Tx.s(R.string.settings_can_this_phone_run_your)).chevron(a).view);   // (ReadinessActivity.java)
        help.addView(new Ui.Setting(a, "🧪", Tx.s(R.string.settings_graphics_self_test), v -> a.startActivity(new Intent(a, SelftestActivity.class))).value(Tx.s(R.string.settings_needs_no_game)).chevron(a).view);
        if (Reports.enabled()) help.addView(new Ui.Setting(a, "🐞", Tx.s(R.string.report_problem), v -> a.reports.help(Ondevice.currentJob())).chevron(a).view);
        help.addView(new Ui.Setting(a, "📨", Tx.s(R.string.common_share_log), v -> a.shareLog()).value(Tx.s(R.string.settings_the_newest_log)).chevron(a).view);
        help.addView(Setting.TESTER_ROWS.toggle(a, null).view);   // (Prefs.simpleRes)
        if (BuildConfig.NX_PLAY) {   // a test build always takes adb's commands (Prefs.adbControl)
            Ui.Setting adb = Setting.ADB_CONTROL.row(a, null)
                    .value(Tx.s(R.string.settings_lets_adb_commands_add_games));
            adb.toggle(a, Prefs.adbControl(a), (b, on) -> {
                if (on == Prefs.adbControl(a)) return;   // the switch set back to what is stored (below): nothing to do
                if (!on) { Setting.ADB_CONTROL.set(a, false); return; }
                b.setChecked(false);   // stays off until confirmed
                Ui.confirmDanger(a, Tx.s(R.string.settings_turn_adb_control_on), Tx.s(R.string.settings_adb_control_warning),
                        Tx.s(R.string.settings_turn_on), () -> { Setting.ADB_CONTROL.set(a, true); b.setChecked(true); });
            });
            help.addView(adb.view);
        }

        Ui.add(content, Ui.section(a, Tx.s(R.string.common_about)), Ui.SECTION_GAP);
        LinearLayout about = Ui.add(content, Ui.card(a), 8);
        TextView tag = Ui.chip(a, Prefs.buildTag(a));   // which build this is (also the first line of every log)
        tag.setTextIsSelectable(true);
        about.addView(tag, Ui.wrap());
        poppedText = Ui.small(a, poppedLine(Prefs.bananasPopped(a)));   // the background's bananas pop when tapped (BananaBackgroundView)
        Ui.add(about, poppedText, 10);
        StringBuilder ids = new StringBuilder();   // the games this build includes, so a player can tell whether it has theirs (Profile.missing points here)
        for (Profile p : Profile.all()) ids.append("\n· ").append(p.name).append(" (").append(p.titleId).append(")");   // names and title IDs, not text   // names and title IDs, not text
        TextView t = Ui.small(a, Tx.s(R.string.settings_about_games, ids) + (BuildConfig.NX_LSFG ? "" : Tx.s(R.string.settings_built_without_lsfg)));
        t.setTextIsSelectable(true);
        Ui.add(about, t, 10);
        refreshSettings();
    }

    /** "Defaults for all games": a closed group (its head is one focusable line, like Advanced on a game's page) whose card keeps its rows as views while closed,
     *  so refreshSettings and the row fields work the same. Returns the card to add the rows to */
    private LinearLayout defaultsGroup(LinearLayout content) {
        LinearLayout head = Ui.row(a);
        head.setMinimumHeight(a.dp(44));
        head.setBackground(Ui.ripple(a, Ui.round(android.graphics.Color.TRANSPARENT, a.dp(12), 0, 0)));
        head.addView(Ui.section(a, Tx.s(R.string.common_defaults_for_all_games)), Ui.weight());
        TextView act = Ui.text(a, "", 13, R.color.bn_accent, 700);
        act.setPadding(a.dp(8), 0, a.dp(4), 0);
        head.addView(act);
        ImageView ch = new ImageView(a);
        ch.setImageDrawable(Ui.icon(a, R.drawable.ic_chevron, R.color.bn_accent));
        ch.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        head.addView(ch, new LinearLayout.LayoutParams(a.dp(20), a.dp(20)));
        head.setClickable(true);
        head.setFocusable(true);
        Ui.add(content, head, Ui.SECTION_GAP);
        TextView note = Ui.small(a, Tx.s(R.string.settings_each_game_s_page_can));
        note.setPadding(a.dp(4), 0, a.dp(4), 0);
        Ui.add(content, note, 4);
        LinearLayout card = settingsCard(content);
        if (a.getResources().getConfiguration().screenWidthDp >= 600) {   // the wide page shows one section at a time: picking it in the list opens it, no second Show
            act.setVisibility(View.GONE);
            ch.setVisibility(View.GONE);
            head.setFocusable(false);
            head.setClickable(false);
            head.setBackground(null);
            return card;
        }
        Runnable show = () -> {
            card.setVisibility(defaultsOpen ? View.VISIBLE : View.GONE);
            act.setText(defaultsOpen ? Tx.s(R.string.common_hide) : Tx.s(R.string.settings_show));
            ch.setRotation(defaultsOpen ? -90 : 90);
            head.setContentDescription(defaultsOpen ? Tx.s(R.string.home_hide_defaults_for_all_games) : Tx.s(R.string.home_show_defaults_for_all_games));
        };
        head.setOnClickListener(v -> { defaultsOpen = !defaultsOpen; show.run(); });
        show.run();
        return card;
    }

    /** A settings group's card of rows, under its section label */
    private LinearLayout settingsCard(LinearLayout content) { return Ui.add(content, Ui.listCard(a), 8); }

    private void refreshWorkers() {
        int wanted = Setting.SHADER_WORKERS.get(a), limit = PackService.shaderWorkerLimit(a, 0);
        workersRow.value(wanted == 0 ? Tx.s(R.string.game_auto) + " (" + limit + ")"
                : wanted > limit ? wanted + " → " + limit : String.valueOf(wanted));
    }

    /** The settings rows' current values (after a dialog, on resume) */
    public void refreshSettings() {
        if (overlayRow == null) return;
        refreshWorkers();
        updateRow.value(Updater.versionText(a));
        boolean ov = Setting.OVERLAY.get(a);
        if (overlayRow.toggle.isChecked() != ov) overlayRow.toggle.setChecked(ov);
        int n = 0;
        android.content.SharedPreferences prefs = Prefs.of(a);
        String[][] items = Overlay.items();
        for (String[] it : items) if (Prefs.overlayItem(prefs, it[0])) n++;
        overlayRow.value(ov ? Tx.s(R.string.home_on_n_of_m_items, n, items.length) : Tx.s(R.string.game_off));
        resRow.value(resLabel());
        capRow.value(capLabel(Prefs.fpsCap(a)));
        upsRow.value(Tx.arr(R.array.arr_upscaler_modes)[GameUpscaler.mode(a)]);
        sharpRow.value(GameUpscaler.sharpName(Setting.SHARPNESS.get(a)));
        sharpRow.view.setVisibility(GameUpscaler.mode(a) == GameUpscaler.MODE_FSR ? View.VISIBLE : View.GONE);
        drsRow.value(Prefs.DRS_NAMES[Setting.DRS.get(a)]);
        lsfgRow.value(!BuildConfig.NX_LSFG ? Tx.s(R.string.home_not_in_this_build) : Setting.FRAME_GENERATION.get(a) ? Tx.s(R.string.home_on_multiplier, Lsfg.multiplier(a)) + (Lsfg.find(a) == null ? Tx.s(R.string.home_lossless_dll_missing) : "") : Tx.s(R.string.game_off));
        GpuDriver.Info d = GpuDriver.selected(a);
        gpuRow.value(d == null ? Tx.s(R.string.common_system) : d.label());
        timeRow.value(TimeOfDay.label(a));
    }

    private void pickSound() {
        a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("audio/*"), MainActivity.PICK_SND);
    }

    /** The overlay's master switch and its items (Overlay.rows); the main screen's switch follows the master switch */
    private void overlayItems(boolean lower) {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        Overlay.rows(a, box, lower);
        Ui.sheet(a, lower ? Overlay.lowerTitle() : Tx.s(R.string.home_overlay), box).setPositiveButton(Tx.s(R.string.common_done), null).setOnDismissListener(d -> refreshSettings()).show();
    }

    private String resLabel() { return Prefs.windowName(Setting.WINDOW.get(a), true); }

    /** Game resolution: the window size the host gives the game (DM_WINDOW), from the next start */
    private void gameRes() {
        int i = Math.max(0, java.util.Arrays.asList(Prefs.WINDOWS).indexOf(Setting.WINDOW.get(a)));
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.home_game_resolution)).setSingleChoiceItems(Prefs.WINDOW_NAMES, i, (d, w) -> { Setting.WINDOW.set(a, Prefs.WINDOWS[w]); refreshSettings(); d.dismiss(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    static String capLabel(int v) { return v < 0 ? Tx.s(R.string.home_default) : v == 0 ? Tx.s(R.string.game_the_game_s_own) : v + " fps"; }

    /** The frame rate cap the next start uses (Prefs.fpsCap, DM_FPS_TARGET); the in-game panel changes it while the game runs */
    private void fpsCap() {
        int cur = Prefs.fpsCap(a), n = Prefs.FPS_CAPS.length;
        String[] labels = new String[n + 1];
        labels[0] = capLabel(-1);
        int checked = 0;
        for (int k = 0; k < n; k++) {
            int v = Prefs.FPS_CAPS[k];
            labels[k + 1] = capLabel(v);
            if (v == cur) checked = k + 1;
        }
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.common_frame_rate_cap))
                .setSingleChoiceItems(labels, checked, (d, w) -> { Setting.FPS_CAP.set(a, w == 0 ? -1 : Prefs.FPS_CAPS[w - 1]); refreshSettings(); d.dismiss(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** Frame generation's settings and the Lossless.dll found (or a manual pick when it is in none of the known places) */
    private void frameGen() {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        File dll = Lsfg.find(a);
        Lsfg.rows(a, box, Lsfg.note + (dll != null ? "" : Tx.s(R.string.game_put_dll_in_documents)), () -> {});
        Ui.add(box, Ui.small(a, Tx.s(R.string.home_ported_from_eden_gpl_3)), 10);
        Ui.sheet(a, Tx.s(R.string.home_frame_generation), box).setPositiveButton(Tx.s(R.string.common_done), null).setOnDismissListener(d -> refreshSettings())
                .setNeutralButton(Tx.s(R.string.home_pick_lossless_dll), (d, w) -> {
                    Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
                    a.startActivityForResult(i, MainActivity.PICK_DLL);
                }).show();
    }

    private static String padPanelLabel(int v) {
        return Tx.arr(R.array.arr_pad_open)[v] + Tx.s(R.string.game_by_touch_swipe_or_back);
    }
    private static String touchLabel(int m) { return m == TouchMode.MODE_AUTO ? Tx.s(R.string.home_auto_hidden_while_a_controller) : Tx.arr(R.array.arr_touch_mode)[m]; }
    private static String rotationLabel(boolean auto) { return auto ? Tx.s(R.string.home_automatic_the_game_follows_the) : Tx.s(R.string.home_landscape_the_game_window_stays); }
    /** A default's choice in Settings (no "Default" entry: this is the default) */
    private void pick(String title, String[] items, int cur, java.util.function.IntConsumer set) {
        new PadFocus.Builder(a).setTitle(title).setSingleChoiceItems(items, cur, (d, w) -> { set.accept(w); refreshSettings(); d.dismiss(); }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }
}
