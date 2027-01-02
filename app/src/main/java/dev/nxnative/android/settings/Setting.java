package dev.nxnative.android.settings;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.ui.AppVolume;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.view.View;

import java.util.ArrayList;
import java.util.List;
import java.util.function.BinaryOperator;

/**
 * Every setting the player can change, each defined once: where it is kept, its default, its row's icon, name and help, and the line it gives the game. To add one, add it
 * here with a sentence above it, put its row on a page (row, toggle) and run tools/settings_table.py, which writes docs/reference/settings.md from this file.
 * A setting is kept in the app's preferences as its key (app: the same for every game) or as "key@title ID" (game). One made with both() has the app's value as the
 * default of every game. A key and a default stay as they are for good: players have them stored.
 */
public final class Setting<T> {
    // ---- Definition ----
    private final String key;
    private final T dflt;
    private final boolean inApp;
    private static final List<Setting<?>> GAME_OWN = new ArrayList<>();

    private String file = "launcher", recommend;
    private String[] recommended;
    private BinaryOperator<T> fit = (v, otherwise) -> v;
    private boolean kept;
    private String icon = "⚙", lineOn, lineOff;
    private int title, help, about, on, off;

    private Setting(String key, T dflt, boolean inApp, boolean inGame) {
        this.key = key; this.dflt = dflt; this.inApp = inApp;
        if (inGame) GAME_OWN.add(this);
    }
    private static <T> Setting<T> app(String key, T dflt) { return new Setting<>(key, dflt, true, false); }
    private static <T> Setting<T> game(String key, T dflt) { return new Setting<>(key, dflt, false, true); }
    private static <T> Setting<T> both(String key, T dflt) { return new Setting<>(key, dflt, true, true); }

    /** Its row: icon and name */
    private Setting<T> row(String icon, int title) { this.icon = icon; this.title = title; return this; }
    /** One plain line under the name in the Groups look, for a setting that isn't obvious from it */
    private Setting<T> help(int text) { help = text; return this; }
    /** The app page's line under a switch */
    private Setting<T> about(int text) { about = text; return this; }
    /** What a switch says on and off */
    private Setting<T> says(int on, int off) { this.on = on; this.off = off; return this; }
    /** The line a switch gives the game while it is on, and while it is off (null: none) */
    private Setting<T> passes(String on, String off) { lineOn = on; lineOff = off; return this; }
    /** The name of the line that the start-up code makes from it (GameEnv, RendererEnv, GameUpscaler): for the table alone */
    private Setting<T> becomes(String name) { return this; }
    /** The name a profile recommends it by (Recommend); for a number, the recommendable values in the order of its numbers */
    private Setting<T> recommend(String name, String... values) { recommend = name; recommended = values; return this; }
    /** What a stored value becomes, given the value it would have without it */
    private Setting<T> fit(BinaryOperator<T> f) { fit = f; return this; }
    private Setting<T> in(String file) { this.file = file; return this; }
    /** Stays at "Reset to defaults" */
    private Setting<T> kept() { kept = true; return this; }

    private static BinaryOperator<Integer> oneOf(int count) { return (v, otherwise) -> v >= 0 && v < count ? v : otherwise; }
    private static BinaryOperator<Integer> between(int lo, int hi) { return (v, otherwise) -> Math.max(lo, Math.min(hi, v)); }

    // ---- Picture ----
    /** The game's window size: "original" or width x height. A game's own default can differ (Prefs.defaultWindow) */
    public static final Setting<String> WINDOW = both("window", Prefs.WINDOW_DEFAULT).row("🖼️", R.string.common_resolution).becomes("DM_WINDOW_SIZE");
    /** The Resolution preset of a game that has them, or "advanced" */
    public static final Setting<String> RES_PRESET = game("res_preset", "").row("🖼️", R.string.common_resolution).recommend(Recommend.RES_PRESET);
    /** The size of the 3D scene, by the name of the game's row; empty: the game's own */
    public static final Setting<String> SCENE_RES = game("scene_res", "").row("🎬", R.string.game_3d_scene);
    /** The scene's size in percent of the output, for a game with its own render settings; -1: its own */
    public static final Setting<Integer> RENDER_PCT = game("render_pct", -1);
    /** The graphics quality of a game with its own render settings: 1 quality, 0 performance, -1 its own */
    public static final Setting<Integer> GFX_QUALITY = game("gfx_quality", -1);
    /** Docked (1) or handheld (0); -1: what the resolution gives. For a game without a profile the same value holds Sharp (1) or Fast (2) */
    public static final Setting<Integer> CONSOLE_MODE = game("op_mode", -1).row("📺", R.string.game_console_mode).help(R.string.help_console_mode).becomes("DM_OPMODE");
    /** The game's own dynamic resolution does not shrink its 3D scene: 1 on, 0 off, -1 automatic */
    public static final Setting<Integer> SCENE_HOLD = game("scene_hold", -1).row("🔒", R.string.game_hold_resolution).help(R.string.help_hold_resolution).becomes("DM_SCENE_HOLD");
    /** The lowest size dynamic resolution may use, an index of Prefs.DRS */
    public static final Setting<Integer> DRS = both("drs2", Prefs.DRS_DEFAULT).fit(oneOf(Prefs.DRS.length)).recommend(Recommend.DRS, Recommend.DRS_VALUES)
            .row("📏", R.string.common_dynamic_resolution).help(R.string.help_dynamic_resolution).becomes("DM_DRS");
    /** How a picture is enlarged, an index of GameUpscaler.MODES */
    public static final Setting<Integer> UPSCALER = both("ndsr_choice2", GameUpscaler.MODE_DEFAULT).fit(oneOf(GameUpscaler.COUNT))
            .row("🔍", R.string.common_upscaler).help(R.string.help_upscaler).becomes("DM_VK_NDSR");
    /** The upscaler's sharpness in stops, 0 the strongest, below 0 none */
    public static final Setting<Float> SHARPNESS = both("ndsr_sharp", 0.25f).row("✨", R.string.common_fsr_sharpness).becomes("DM_VK_NDSR_SHARP");
    /** The picture is shown in the screen's wide colour range, which makes its colours stronger */
    public static final Setting<Boolean> VIVID = both("vivid", false).row("🌈", R.string.common_vivid).about(R.string.help_vivid).passes("DM_VK_VIVID=1", null);
    /** The upscaler of a game with DLSS, an index of DlssTune's modes */
    public static final Setting<Integer> DLSS_MODE = game("dlss_mode", DlssTune.MODE_DEFAULT).row("🔍", R.string.common_game_upscaler).becomes("DM_VK_DLSS");
    /** How much a moving picture is kept sharp in a game with DLSS */
    public static final Setting<Integer> MOTION_CLARITY = game("gsr2_clarity", DlssTune.CLARITY_DEFAULT).fit(oneOf(DlssTune.CLARITY_NAMES.length))
            .row("🌀", R.string.game_motion_clarity).help(R.string.help_motion_clarity).becomes("DM_VK_GSR2_CLARITY");
    /** The sharpness of the upscaler of a game with DLSS */
    public static final Setting<Integer> DLSS_SHARPNESS = game("dlss_sharp", DlssTune.SHARP_DEFAULT).fit(oneOf(DlssTune.SHARPS.length)).becomes("DM_VK_DLSS_SHARP");
    /** How the finished picture is enlarged to the screen; -1: as the upscaler says */
    public static final Setting<Integer> SCREEN_SCALING = game("screen_scale", -1).row("📐", R.string.common_screen_scaling).help(R.string.help_screen_scaling).becomes("DM_VK_PRESENT_SCALE");
    /** The picture fills the screen instead of keeping its shape */
    public static final Setting<Boolean> STRETCH = game("stretch", false).row("📺", R.string.game_fit_to_screen).help(R.string.help_fit_to_screen).passes("DM_VK_STRETCH=1", null);
    /** The picture's share of its size on the screen, in percent */
    public static final Setting<Integer> PICTURE_SIZE = game("picture_size", PictureFit.SIZE_MAX).fit((v, otherwise) -> PictureFit.size(v)).becomes("DM_VK_PICTURE_SIZE");
    /** The picture's shape in a game whose profile offers others, such as "4:3"; none: 16:9 */
    public static final Setting<String> ASPECT = game("aspect", (String) null).row("🔳", R.string.game_aspect_ratio).help(R.string.help_wide_screen).becomes("DM_VK_PICTURE_ASPECT");

    // ---- Speed ----
    /** Frames a second: -1 not set, 0 the game's own */
    public static final Setting<Integer> FPS_CAP = both("fps_cap", -1).row("⏱️", R.string.common_frame_rate_cap).help(R.string.help_frame_rate).becomes("DM_FPS_TARGET");
    /** Lets FPSLocker's patches for this game apply */
    public static final Setting<Boolean> FPS_LOCKER = game("fps_locker", false).row("⏱️", R.string.game_fps_locker).becomes("DM_FPSLOCKER");
    /** One step of the game's world a frame always: a long frame plays a little slower instead of dropping to 30 fps */
    public static final Setting<Boolean> HOLD_60 = game("hold60", false).recommend(Recommend.HOLD60)
            .row("🎯", R.string.game_hold_60_fps).says(R.string.game_never_drops_to_30_less, R.string.game_drops_to_30_when_60).becomes("DM_FPS_HOLD60");
    /** The game keeps its speed when the frame rate falls */
    public static final Setting<Boolean> FULL_SPEED = game("decouple", true)
            .row("🏃", R.string.game_full_game_speed).says(R.string.game_normal_speed_when_the_frame, R.string.game_slows_down_with_the_frame).becomes("DM_FPS_DECOUPLE");
    // Off by default for the heat. Some systems cap the GPU by the frame times they are told: with this the times are measured against the shortest period the game uses,
    // so the cap does not walk down in a menu and stay there (docs/reference/frame-rate.md "The GPU stays at a low clock after a menu")
    /** The graphics chip keeps its clock in menus, so it is up when play goes on; the phone runs warmer */
    public static final Setting<Boolean> KEEP_GPU_UP = game("vk_adpf_span_any", false).recommend(Recommend.KEEP_GPU_UP).row("🌡️", R.string.game_keep_gpu_clock_up)
            .help(R.string.help_keep_chip_awake).says(R.string.game_keep_gpu_clock_up_on, R.string.game_keep_gpu_clock_up_off).passes("DM_VK_ADPF_SPAN_ANY=1", null);
    /** The GPU driver: an installed driver's folder, empty for the phone's own. Without a choice, the one that suits the phone */
    public static final Setting<String> GPU_DRIVER = both("gpu_driver", (String) null).row("🎮", R.string.common_gpu_driver).help(R.string.help_graphics_driver).becomes("DM_VK_DRIVER");
    /** The game does not wait for the graphics chip's counts */
    public static final Setting<Boolean> SKIP_QUERY_WAITS = game("skip_query_waits", false).recommend(Recommend.SKIP_QUERY_WAITS)
            .row("⏱", R.string.game_skip_query_waits).help(R.string.help_skip_waits);
    /** The app places the busiest threads on the fast cores */
    public static final Setting<Boolean> FAST_CORES = both("pin_threads", false).row("🚀", R.string.common_use_fast_cores).help(R.string.help_fast_cores)
            .about(R.string.settings_keeps_the_busiest_threads_off).says(R.string.game_busy_threads_off_the_small, R.string.game_android_places_the_threads);

    // ---- The game's own options ----
    /** All grass and foliage, in a game whose profile can leave some out */
    public static final Setting<Boolean> VEGETATION = game("full_vegetation", true).recommend(Recommend.VEGETATION)
            .row("🌿", R.string.game_full_vegetation).says(R.string.game_all_grass_and_foliage, R.string.game_less_grass_and_foliage_less).passes(null, "DM_VK_VEGETATION=0");
    /** Leaves out layers that later ones cover, in a game whose profile names them */
    public static final Setting<Boolean> SKIP_LAYERS = game("vk_skip_layers", false).recommend(Recommend.SKIP_LAYERS)
            .row("🚀", R.string.game_hidden_layers_off).says(R.string.game_skips_layers_drawn_over_later, R.string.game_draws_every_layer).becomes("DM_VK_SKIP_FS");
    /** The language the game is told, a console language code; none: the phone's */
    public static final Setting<String> LANGUAGE = game("lang", (String) null).row("🌐", R.string.game_game_language).becomes("DM_LANG");
    /** The game's cheat files may be used */
    public static final Setting<Boolean> CHEATS = game("cheats", false).row("🧪", R.string.cheats_title).becomes("DM_CHEATS");
    /** The game shows paused when it comes back from the background */
    public static final Setting<Boolean> PAUSE_ON_RETURN = game("pause_return", true)
            .row("⏸️", R.string.game_pause_on_return).says(R.string.game_back_from_the_background_paused, R.string.game_back_from_the_background_runs);

    // ---- Sound ----
    /** The volume in percent */
    public static final Setting<Integer> VOLUME = both("app_volume", AppVolume.DEFAULT).fit((v, otherwise) -> AppVolume.clamp(v)).row("🔊", R.string.common_volume).becomes("DM_AUDIO_VOLUME");
    /** A game plays beside another app's music or video instead of pausing it */
    public static final Setting<Boolean> MIX_AUDIO = app("mix_audio", false)
            .row("🎧", R.string.settings_play_with_other_apps_sound).says(R.string.settings_music_or_a_video_keeps, R.string.settings_starting_a_game_pauses_music);

    // ---- Controls ----
    /** On-screen controls: 0 only without a gamepad, 1 on, 2 off */
    public static final Setting<Integer> TOUCH_CONTROLS = both("mode", TouchMode.MODE_AUTO).in("touch_controls").fit(oneOf(TouchMode.MODE_NAMES.length)).row("🎮", R.string.common_on_screen_controls);
    /** The small button that shows or hides the on-screen controls */
    public static final Setting<Boolean> TOUCH_BUTTON = app("button", true).in("touch_controls").row("🔘", R.string.settings_show_hide_button).about(R.string.settings_the_small_button_at_the);
    /** A finger that slides from one on-screen button towards another holds both */
    public static final Setting<Boolean> TOUCH_ROLL = app("touch_roll", false).row("👍", R.string.settings_touch_roll).about(R.string.settings_touch_roll_note).becomes("DM_TOUCH_ROLL");
    /** Which button does what (PadMap); empty: as printed on the gamepad */
    public static final Setting<String> BUTTON_MAP = both("pad_map", "").row("🕹️", R.string.common_button_mapping).becomes("DM_PAD_MAP");
    /** Rumble, on the controller or the phone */
    public static final Setting<Boolean> RUMBLE = both("rumble", true).row("📳", R.string.common_rumble).about(R.string.settings_on_the_controller_or_the);
    /** A stick's dead zone in percent of full tilt */
    public static final Setting<Integer> DEAD_ZONE = both("pad_deadzone", Prefs.DEADZONE_DEFAULT).fit(between(0, Prefs.DEADZONE_MAX)).row("🕹️", R.string.common_stick_dead_zone).becomes("DM_PAD_DEADZONE");
    /** A stick's sensitivity in percent */
    public static final Setting<Integer> STICK_SENSITIVITY = both("stick_sens", Prefs.STICK_DEFAULT).fit(between(Prefs.STICK_MIN, Prefs.STICK_MAX))
            .row("🎚️", R.string.common_stick_sensitivity).becomes("DM_PAD_STICK_SENS");
    /** The left stick presses the D-pad too, for games that read only the D-pad */
    public static final Setting<Boolean> STICK_DPAD = both("stick_dpad", false).row("✚", R.string.common_stick_dpad).about(R.string.help_stick_dpad).becomes("DM_PAD_STICK_DPAD");
    /** How far turning the phone turns the game's aim, in percent */
    public static final Setting<Integer> MOTION_SENSITIVITY = game("motion_pct", Prefs.MOTION_PCT[Prefs.MOTION_DEFAULT])
            .row("🎯", R.string.game_motion_sensitivity).help(R.string.help_motion_aiming).becomes("DM_MOTION_SENS");
    /** An Xbox gamepad's letters: 0 off, 1 the game shows them, 2 it also takes A and B by their letters */
    public static final Setting<Integer> XBOX_LABELS = both("xbox_buttons", 0).fit(oneOf(Prefs.XBOX_NAMES.length)).row("🅰️", R.string.game_xbox_button_labels).becomes("DM_XBOX_LABELS");
    /** How a controller opens the in-game panel (PadPanel) */
    public static final Setting<Integer> PANEL_BUTTON = both("panel_pad", PadPanel.OPEN_BOTH).fit((v, otherwise) -> PadPanel.open(v)).row("🎛️", R.string.settings_controller_in_game_panel);
    /** Two Joy-Con count as one player */
    public static final Setting<Boolean> JOY_PAIR = app("joy_pair", true).row("🎮", R.string.settings_joy_pair).says(R.string.settings_joy_pair_on, R.string.settings_joy_pair_off);
    /** The gamepad that is player 1, by its descriptor; empty: automatic */
    public static final Setting<String> PLAYER_ONE = app("pad_first", "");

    // ---- Screen and in-game panel ----
    /** The game's window follows the phone's orientation instead of staying landscape */
    public static final Setting<Boolean> ROTATION = both("rotation_auto", false).row("🔄", R.string.common_screen_rotation);
    /** The frame rate and other readings over the game; which ones is kept beside it (overlay_...) */
    public static final Setting<Boolean> OVERLAY = app("overlay", true).row("👀", R.string.settings_overlay).help(R.string.help_stats);
    /** The count of shaders still being built: 0 off, 1 the number, 2 in words */
    public static final Setting<Integer> SHADER_LABEL = app("layer_label", LayerLabel.LABEL_NUMBER).fit(between(LayerLabel.LABEL_OFF, LayerLabel.LABEL_FULL)).row("🔨", R.string.settings_building_shaders_label);
    // One value of its own, so what was shown before comes back as it was
    /** Everything over the game hidden at once */
    public static final Setting<Boolean> CLEAN_PICTURE = app("clean", false);
    /** The size of the in-game panel (PanelLook) */
    public static final Setting<Integer> PANEL_SIZE = app("panel_size", PanelLook.NORMAL).fit((v, otherwise) -> PanelLook.of(v));
    /** The size of the in-game panel's text (PanelLook) */
    public static final Setting<Integer> PANEL_TEXT = app("panel_text", PanelLook.NORMAL).fit((v, otherwise) -> PanelLook.of(v));
    /** What a second screen shows, an index of arr_lower_screen */
    public static final Setting<Integer> LOWER_SCREEN = app("lower_screen", Prefs.LOWER_STATS).fit(oneOf(Prefs.LOWER_OFF + 1)).row("🖥️", R.string.settings_lower_screen).help(R.string.help_lower_screen);
    /** What a second screen shows in this game where it has a companion, an index of arr_lower_screen */
    public static final Setting<Integer> COMPANION = game("companion_screen", Prefs.LOWER_COMPANION).kept();
    /** The app uses the second screen while this game runs; off: it stays as it is */
    public static final Setting<Boolean> QUIET_LOWER_SCREEN = game("quiet_lower_screen", true)
            .row("▣", R.string.thor_quiet_screen).says(R.string.thor_quiet_detail, R.string.thor_lower_screen_default);

    // ---- Frame generation (Lsfg) ----
    /** Pictures are generated between the game's own */
    public static final Setting<Boolean> FRAME_GENERATION = app("lsfg", false).row("✨", R.string.settings_frame_generation).help(R.string.help_frame_generation);
    /** How many pictures are shown for each of the game's */
    public static final Setting<Integer> FRAME_MULTIPLIER = app("lsfg_mult", 2);
    /** The frame rate to reach instead of a fixed multiplier; 0: the multiplier */
    public static final Setting<Integer> FRAME_TARGET = app("lsfg_target", 0);
    /** The size at which motion is looked for, in percent */
    public static final Setting<Integer> FRAME_FLOW = app("lsfg_flow", 50).fit((v, otherwise) -> v <= 0 ? 100 : v);
    /** The finer and slower way to generate them */
    public static final Setting<Boolean> FRAME_QUALITY = app("lsfg_quality", false);

    // ---- Look ----
    /** 0 as the phone, 1 light, 2 dark */
    public static final Setting<Integer> THEME = app("ui_theme", 0).row("🌗", R.string.settings_theme);
    /** 0 bananas, 1 plain, 2 the player's picture */
    public static final Setting<Integer> BACKGROUND = app("ui_background", 0).row("🖼️", R.string.settings_background);
    /** Home's layout (HomeLayout): 0 a row, 1 a grid, 2 a list, 3 the new look */
    public static final Setting<Integer> HOME_LAYOUT = app("home_layout", 3).fit(between(0, 3)).row("\uD83D\uDDC2\uFE0F", R.string.settings_home_layout).help(R.string.help_home_layout);
    /** The app takes the colours of the game that is selected */
    public static final Setting<Boolean> GAME_COLOURS = app("game_colours", true).row("🎨", R.string.settings_game_colours).help(R.string.help_game_colours);
    /** The shape of Home's cards: square, portrait or wide */
    public static final Setting<Integer> CARD_STYLE = app("card_style", 0).row("\uD83C\uDCCF", R.string.settings_card_style);
    /** The app's click and focus sounds */
    public static final Setting<Boolean> UI_SOUNDS = app("ui_sounds", true).row("🔉", R.string.settings_ui_sounds).help(R.string.help_menu_sounds).about(R.string.settings_a_tick_when_the_focus);
    /** The app's short vibrations */
    public static final Setting<Boolean> UI_HAPTICS = app("ui_haptics", true).row("📳", R.string.settings_ui_haptics);
    /** Sample games on Home, in test builds */
    public static final Setting<Boolean> SAMPLE_GAMES = app("demo_games", false).row("🧪", R.string.settings_sample_games).about(R.string.settings_test_builds_shows_sample_tiles);

    // ---- System ----
    /** Changed saves are backed up before an update of the app */
    public static final Setting<Boolean> BACKUP_BEFORE_UPDATE = app("backup_before_update", true).row("💾", R.string.settings_backup_before_update).about(R.string.settings_backup_before_update_note);
    /** The date and time the games are told; empty: the phone's */
    public static final Setting<String> TIME_OF_DAY = app("time_override", "").row("🕒", R.string.common_time_of_day).becomes("DM_TIME");
    /** The most cores that build shaders while a game is prepared; 0: automatic */
    public static final Setting<Integer> SHADER_WORKERS = app("shader_workers", 0).fit((v, otherwise) -> Math.max(0, v)).row("⚙️", R.string.settings_shader_workers).help(R.string.help_cores);
    /** The screen stays on while a game is prepared */
    public static final Setting<Boolean> KEEP_SCREEN_ON = app("keep_screen_preparing", true).row("🔆", R.string.settings_keep_the_screen_on_while).about(R.string.settings_while_home_shows_a_game);
    /** Games are prepared only while the device charges */
    public static final Setting<Boolean> ONLY_CHARGING = app("prepare_only_charging", false).row("🔌", R.string.prepare_only_charging).help(R.string.help_only_charging);
    /** A picture or name that a game's files lack is looked up on the internet, by its number */
    public static final Setting<Boolean> ONLINE_DETAILS = app("online_details", true).row("🌐", R.string.settings_online_details);

    // ---- For testers ----
    /** Shows the rows made for testers */
    public static final Setting<Boolean> TESTER_ROWS = app("tester_rows", false)
            .row("🧰", R.string.settings_tester_settings).says(R.string.settings_showing_the_rows_made_for, R.string.settings_hidden_a_game_with_resolution);
    /** The newest log lines show until the game's first picture */
    public static final Setting<Boolean> STARTUP_LOG = app("startup_log", false).row("📜", R.string.settings_startup_log).help(R.string.help_startup_log).about(R.string.settings_startup_log_note);
    /** The game logs everything */
    public static final Setting<Boolean> DEBUG_LOGS = app("debug_logs", false).row("🐞", R.string.settings_debug_logs).help(R.string.help_detailed_logs).about(R.string.settings_debug_logs_note).becomes("DM_LOG");
    /** The app takes commands from a computer (AdbControl); a test build always does */
    public static final Setting<Boolean> ADB_CONTROL = app("adb_control", false).row("🛠", R.string.settings_adb_control_debug);
    /** The game logs what the graphics chip does */
    public static final Setting<Boolean> GPU_DIAGNOSTICS = game("gpu_diagnostics", false).row("🔍", R.string.game_gpu_diagnostics).becomes("DM_VK_CRUMBS");
    /** What the game's timing questions get: "segment" or "submission"; none: as its profile says */
    public static final Setting<String> GPU_TIMING = game("gpu_ts", (String) null).row("⏲️", R.string.game_gpu_timing).help(R.string.help_gpu_timing).becomes("DM_NVN_GPU_TS");
    // This and the older render passes are off by default: with either on, a tester lost the GPU on an Adreno 830 with Turnip in 1 to 2 of 5 starts (open)
    /** Repeated meshes are drawn as one */
    public static final Setting<Boolean> INSTANCED_DRAWS = game("vk_instance", false).row("🧩", R.string.game_instanced_draws).help(R.string.help_group_objects)
            .says(R.string.game_repeated_meshes_drawn_as_one, R.string.game_one_draw_per_mesh).passes("DM_VK_INSTANCE=1", null);
    /** The older kind of render pass, for drivers that are faster with it */
    public static final Setting<Boolean> CLASSIC_PASSES = game("vk_classic_rp", false).row("🧱", R.string.game_classic_render_passes).help(R.string.help_older_drawing)
            .says(R.string.game_less_cpu_a_pass_on, R.string.game_dynamic_rendering).passes("DM_VK_CLASSIC_RP=1", null);
    /** Shaders calculate with half precision where they allow it */
    public static final Setting<Boolean> FP16 = game("vk_fp16", false).row("⚡", R.string.game_fast_fp16_shader_math).help(R.string.help_shader_math)
            .says(R.string.game_fp16_on_turnip_faster, R.string.game_fp16_default_precision);
    /** The driver's features that were switched away from its default, with commas (Readiness.DRIVER_FEATURES) */
    public static final Setting<String> DRIVER_FEATURES = game("driver_features", "").row("🧪", R.string.game_driver_features_title).help(R.string.help_driver_features);
    // Bananza's heaviest area with an empty cache: worst frame 8.1 s without it, 3.7 s with it. Passes into a texture the game keeps and mesh pipelines still wait (vka_pso.c)
    /** A new pipeline is made in the background: a short pop-in instead of a pause */
    public static final Setting<Boolean> BACKGROUND_PIPELINES = game("vk_pso_async", true).recommend(Recommend.PSO_ASYNC).row("🧵", R.string.game_background_pipelines)
            .says(R.string.game_a_short_pop_in_not, R.string.game_made_when_first_drawn_may).passes("DM_VK_PSO_ASYNC=2", "DM_VK_PSO_ASYNC=0");
    /** Missing shaders are built while the game runs */
    public static final Setting<Boolean> SHADERS_WHILE_PLAYING = game("layer_build", true).kept().passes(null, "DM_VK_LAYER=0");
    /** Keeps the game's memory small: 0 off, 1 on, 2 strong. Without a choice, by the device's memory (Prefs.ramSaverDefault) */
    public static final Setting<Integer> RAM_SAVER = game("ram_saver_level", 0).fit(between(0, 2)).row("💾", R.string.game_ram_saver).help(R.string.help_ram_saver).becomes("DM_VK_RAM_SAVER");
    /** Lines of the player's own, given to the game after all others */
    public static final Setting<String> EXTRA_LINES = game("env", "").kept().row("📝", R.string.game_extra_environment).help(R.string.help_extra_environment);

    // ---- NPU ----
    /** The game may use the NPU */
    public static final Setting<Boolean> NPU = game("npu_enabled", false);
    /** FSR 4 on the NPU: 0 no, 1 automatic, 2 burst */
    public static final Setting<Integer> NPU_UPSCALER = game("npu_fsr", 1);
    /** Motion for frame generation comes from the NPU: 0 no, 1 yes */
    public static final Setting<Integer> NPU_MOTION = game("npu_flow", 0);
    /** Frames are generated on the NPU, in a game with DLSS */
    public static final Setting<Boolean> NPU_FRAMES = game("npu_mlfg", false);

    // ---- Reading and writing ----

    /** The app's value */
    public T get(Context c) { return read(c, key, dflt); }

    /** The game's own value, else the one recommended for it on this phone, else the app's */
    public T get(Context c, String titleId) { return read(c, Prefs.gameKey(key, titleId), without(c, titleId)); }

    private T without(Context c, String titleId) {
        T r = recommend == null ? null : recommendation(Prefs.rec(c, titleId, recommend));
        return r != null ? r : inApp ? get(c) : dflt;
    }

    @SuppressWarnings("unchecked")
    private T recommendation(String v) {
        if (v == null) return null;
        if (dflt instanceof Boolean) return (T) (v.equals("on") ? Boolean.TRUE : v.equals("off") ? Boolean.FALSE : null);
        int i = Recommend.index(recommended, v);
        return i < 0 ? null : (T) (Integer) i;
    }

    /** The game's own value alone, null without one */
    public T chosen(Context c, String titleId) { return read(c, Prefs.gameKey(key, titleId), null); }

    /** Whether the player set it for this game */
    public boolean own(Context c, String titleId) { return Prefs.open(c, file).contains(Prefs.gameKey(key, titleId)); }


    public void set(Context c, T v) { write(c, key, v); }

    /** null: the game follows the app, or its default, again */
    public void set(Context c, String titleId, T v) { write(c, Prefs.gameKey(key, titleId), v); }

    /** Takes a game's own values away for "Reset to defaults": the launcher's file through its open editor, which the caller commits */
    static void reset(Context c, String titleId, SharedPreferences.Editor launcher) {
        java.util.Map<String, SharedPreferences.Editor> others = new java.util.HashMap<>();
        for (Setting<?> s : GAME_OWN) {
            if (s.kept) continue;
            SharedPreferences.Editor e = s.file.equals("launcher") ? launcher : others.computeIfAbsent(s.file, f -> Prefs.open(c, f).edit());
            e.remove(Prefs.gameKey(s.key, titleId));
        }
        for (SharedPreferences.Editor e : others.values()) e.commit();
    }

    @SuppressWarnings("unchecked")
    private T read(Context c, String k, T otherwise) {
        SharedPreferences p = Prefs.open(c, file);
        if (!p.contains(k)) return otherwise;
        Object v = dflt instanceof Boolean ? (Object) p.getBoolean(k, false) : dflt instanceof Integer ? (Object) p.getInt(k, 0) : dflt instanceof Float ? (Object) p.getFloat(k, 0) : p.getString(k, null);
        return fit.apply((T) v, otherwise);
    }

    private void write(Context c, String k, T value) {
        SharedPreferences.Editor e = Prefs.open(c, file).edit();
        T v = value == null ? null : fit.apply(value, value);
        if (v == null) e.remove(k);
        else if (v instanceof Boolean) e.putBoolean(k, (Boolean) v);
        else if (v instanceof Integer) e.putInt(k, (Integer) v);
        else if (v instanceof Float) e.putFloat(k, (Float) v);
        else e.putString(k, (String) v);
        e.commit();
    }

    // ---- For the game ----

    /** Adds the line a switch gives the game */
    public void env(Context c, String titleId, List<String> env) {
        String line = Boolean.TRUE.equals(get(c, titleId)) ? lineOn : lineOff;
        if (line != null) env.add(line);
    }

    // ---- Its row ----

    public String title() { return Tx.s(title); }

    public Ui.Setting row(Activity a, View.OnClickListener click) { return new Ui.Setting(a, icon, title(), help, click); }

    /** The row of a switch, on a game's page or (titleId null) on the app's; after: run once it is changed */
    @SuppressWarnings("unchecked")
    public Ui.Setting toggle(Activity a, String titleId, Runnable after) {
        Setting<Boolean> s = (Setting<Boolean>) this;
        Ui.Setting row = row(a, null).toggle(a, titleId == null ? s.get(a) : s.get(a, titleId), (b, is) -> {
            if (titleId == null) s.set(a, is); else s.set(a, titleId, is);
            if (after != null) after.run();
        });
        if (titleId == null && about != 0) row.value(Tx.s(about));
        else if (on != 0) row.says(Tx.s(on), Tx.s(off));
        return row;
    }
    public Ui.Setting toggle(Activity a, String titleId) { return toggle(a, titleId, null); }

    // ---- A Switch 2 Edition ----
    /** What a Switch 2 Edition starts with: the values its game's page kept under the Switch game's ID, before the page had the Edition's own (Edition.settings). Once; a value the
     *  Edition has, from the in-game panel, stays: it is the one the game ran with. A picture size means another thing in a profile written by hand, so it goes only between two without */
    public static synchronized void carry(Context c, String application, String edition) {
        if (Prefs.of(c).getBoolean(Prefs.gameKey(CARRIED, application), false)) return;
        boolean sizes = Profile.autoMode(Profile.of(application)) && Profile.autoMode(Profile.of(edition));
        for (Setting<?> s : GAME_OWN) if (sizes || !SIZES.contains(s)) s.copy(c, application, edition);
        AdvancedSettings.copy(c, application, edition);
        carried(c, application);
    }
    /** The two versions' settings are apart from here on */
    public static void carried(Context c, String application) { Prefs.of(c).edit().putBoolean(Prefs.gameKey(CARRIED, application), true).commit(); }
    private static final String CARRIED = "edition_settings";
    private static final List<Setting<?>> SIZES = List.of(WINDOW, RES_PRESET, SCENE_RES, RENDER_PCT, GFX_QUALITY, CONSOLE_MODE);
    private void copy(Context c, String from, String to) {
        T v = chosen(c, from);
        if (v != null && !own(c, to)) set(c, to, v);
    }
}
