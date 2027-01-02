package dev.nxnative.android.settings;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.R;
import dev.nxnative.android.base.AdbControl;
import dev.nxnative.android.base.BuildKind;
import dev.nxnative.android.base.ExitNotice;
import dev.nxnative.android.base.Signer;
import dev.nxnative.android.base.Tx;

import android.content.Context;
import android.content.SharedPreferences;

/** The launcher's own settings (the on-screen controls keep theirs in TouchControls): the overlay over the game, frame generation. */
public final class Prefs {
    private Prefs() {}

    /**
     * A settings file, read again whenever another process has written it. The launcher and the game (GameActivity, in its own process :game) each keep the file in memory:
     * with MODE_PRIVATE a change made in the game's panel stayed unseen by the launcher, whose next write put its old copy back over it, so in-game settings came back
     * as they were. MODE_MULTI_PROCESS reloads the file on each getSharedPreferences when it changed on disk (deprecated, still honoured), so every access goes through
     * here, and writes use commit(): written before the call returns, so Stop (which ends the game's process) cannot drop one still queued by apply().
     */
    @SuppressWarnings("deprecation")
    public static SharedPreferences open(Context c, String name) { return c.getSharedPreferences(name, Context.MODE_MULTI_PROCESS); }
    public static SharedPreferences of(Context c) { return open(c, "launcher"); }

    /** The update tag the player last saw in Settings (the update dot on Home's Settings button goes until a newer one comes) */
    public static String updateSeen(Context c) { return of(c).getString("update_seen", ""); }
    public static void updateSeen(Context c, String tag) { of(c).edit().putString("update_seen", tag).apply(); }

    /** Home's tile order the player chose (GameOrder: game ids, one per line); empty: the order the games were added in */
    public static java.util.List<String> gameOrder(Context c) { return GameOrder.decode(of(c).getString("game_order", "")); }
    public static void gameOrder(Context c, java.util.List<String> ids) { of(c).edit().putString("game_order", GameOrder.encode(ids)).commit(); }
    /** The names the player gave games (GameNames: one line per game); empty: none */
    public static String gameNames(Context c) { return of(c).getString("game_names", ""); }
    public static void gameNames(Context c, String v) { of(c).edit().putString("game_names", v).commit(); }
    /** Once per install: a Home layout saved before 2.0.1 gives way to the new look. No other setting changes, and a layout picked afterwards stays.
     *  A layout from 1.3.4 and one picked in 2.0.0 are stored alike, so both are switched */
    public static void newLookOnce(Context c) {
        SharedPreferences p = of(c);
        if (!p.getBoolean("new_look_shown", false)) p.edit().remove("home_layout").putBoolean("new_look_shown", true).commit();
    }

    /** The bananas popped on the launcher's background (BananaBackgroundView), all time; shown in Settings › About */
    public static long bananasPopped(Context c) { return of(c).getLong("bananas_popped", 0); }
    public static long addBananaPopped(Context c) { long n = bananasPopped(c) + 1; of(c).edit().putLong("bananas_popped", n).commit(); return n; }

    /** Split readings inherit the previous group until the user changes them. Lower-screen keys are independent. */
    public static boolean overlayItem(Context c, String key) { return overlayItem(of(c), key); }
    public static boolean overlayItem(SharedPreferences p, String key) {
        String name = "overlay_" + key;
        if (p.contains(name)) return p.getBoolean(name, true);
        switch (key) {
            case "game_fps": case "presented": case "frame": case "fg": return p.getBoolean("overlay_fps", true);
            case "charge": case "temp": return p.getBoolean("overlay_battery", true);
            case "power": return false;
            case "app_ram": case "system_ram": return p.getBoolean("overlay_memory", true);
            case "fsr4_mode": case "fsr4_time": case "fsr4_size": return p.getBoolean("overlay_fsr4", true);
            default: return true;
        }
    }
    public static void overlayItem(Context c, String key, boolean on) { of(c).edit().putBoolean("overlay_" + key, on).commit(); }

    /**
     * The "Building shaders (N)" label over the game (LayerStatus.shown): Off, the count alone (default: tiny, it says the game is still filling its shaders and no more), or the full words.
     * A build that is paused (low battery, full storage) is always said, in every choice. A choice made before this setting existed (the Overlay's old "shaders" item switched
     * off) reads as Off. Hiding the label never stops the build
     */
    public static int layerLabel(Context c) {
        android.content.SharedPreferences p = of(c);
        if (!p.contains("layer_label")) return p.getBoolean("overlay_shaders", true) ? LayerLabel.LABEL_NUMBER : LayerLabel.LABEL_OFF;
        return Setting.SHADER_LABEL.get(c);
    }

    /** Settings › Display › Lower screen, in the order of arr_lower_screen. */
    public static final int LOWER_STATS = 0, LOWER_COVER = 1, LOWER_OFF = 2, LOWER_COMPANION = 3;

    /** The game's window size (Game resolution): DM_WINDOW_SIZE for the host (loader.c window_apply), "1920x1080" (Phone 1080p, the default), "original" (the game's own, 2880x1620 in Donkey Kong Bananza), "1280x720" (Phone 720p: less GPU time a frame), "2560x1440" (Phone 1440p: for QHD screens), "960x540" (Phone 540p: for weaker GPUs) or "848x480" (Phone 480p). DM_WINDOW_SIZE in env.txt overrides it for a run.
     *  A game whose profile has graphics_scale rows gets the graphics scale and operation mode that give the size instead (Profile.resolutionEnv).
     *  Listed from the largest. The stored value is the size itself, so the order can change; the default is WINDOW_DEFAULT. */
    public static final String[] WINDOWS = {"original", "2560x1440", "1920x1080", "1280x720", "960x540", "848x480"},
            WINDOW_NAMES = {Tx.s(R.string.game_original_the_game_s_own), Tx.s(R.string.game_phone_1440p_2560x1440), Tx.s(R.string.game_phone_1080p_1920x1080), Tx.s(R.string.game_phone_720p_1280x720), Tx.s(R.string.game_phone_540p_960x540), Tx.s(R.string.game_phone_480p_848x480)},
            WINDOW_SHORT = {Tx.s(R.string.game_original), "1440p", "1080p", "720p", "540p", "480p"};
    static final String WINDOW_DEFAULT = "1920x1080";   // Phone 1080p
    /** A window size's name in the lists, its short name for a settings row (short); the value itself when it is none of WINDOWS (an env.txt-style size) */
    public static String windowName(String v, boolean shortName) {
        int i = java.util.Arrays.asList(WINDOWS).indexOf(v);
        return i < 0 ? v : (shortName ? WINDOW_SHORT : WINDOW_NAMES)[i];
    }

    // ---- A game's own settings (its Manage sheet › Game settings, the in-game panel), stored per title ID as "<key>@<title ID>"; a game without its own value
    // takes the default (the main screen's Settings, global). DKB with nothing of its own set runs exactly as before ----
    public static String gameKey(String key, String titleId) { return key + "@" + settingsId(titleId); }
    /** A collection's games (programs 1 and up of a Switch application) use the settings of its card, program 0; a Switch 2 Edition's program 1 has its own */
    static String settingsId(String titleId) { return titleId != null && titleId.length() == 16 && titleId.startsWith("01") ? titleId.substring(0, 14) + "00" : titleId; }
    /** Game settings › Console mode: DM_OPMODE at the next start, 1 docked or 0 handheld; -1 the mode Resolution gives. A game with graphics_scale rows starts on a row of the mode
     *  (Profile.inMode). A game without a profile written by hand has Fast or Sharp there instead (sizeChoice), kept in the same value: 1 Sharp, 2 Fast (handheld to such a row) */
    public static int opMode(Context c, String id) { int v = Setting.CONSOLE_MODE.get(c, id); return v == 2 ? 0 : v; }
    public static void opMode(Context c, String id, int v) { Setting.CONSOLE_MODE.set(c, id, v < 0 ? null : v); }
    /** Game settings › Fast or Sharp (DM_AUTO_MODE at the next start): 0 Sharp, 1 Fast, 2 Handheld as an earlier version set it, -1 the game's own */
    public static int sizeChoice(Context c, String id) { int v = Setting.CONSOLE_MODE.get(c, id); return v == 1 ? 0 : v == 2 ? 1 : v == 0 ? 2 : -1; }
    public static void sizeChoice(Context c, String id, int k) { opMode(c, id, k < 0 ? -1 : (k + 1) % 3); }
    /** Game settings › Hold full resolution (DM_SCENE_HOLD at the next start): the game's own dynamic resolution does not shrink its 3D scene. 1 on, 0 off, -1 automatic: in a
     *  game without a profile written by hand whose upscaler shows the scene's size (hle_oe.c dm_auto_hold) */
    public static void sceneHold(Context c, String id, int v) { Setting.SCENE_HOLD.set(c, id, v < 0 ? null : v); autoNote(c, id).delete(); }
    /** The picture a game without a choice starts with, as in GameActivity.settingsEnv and hle_oe.c: 0 Sharp, 1 Fast, 2 Handheld, 3 Fast with room for Sharp. */
    static int pictureNote(Context c, String id) {
        Profile p = Profile.of(id);
        VersionExtras t = p == null ? null : p.extras;
        if (t != null && (t.inHand || t.hand60 && start60(c, p, id))) return 2;
        if (id == null || !id.startsWith("04") || t != null && !t.window.isEmpty()) return 0;
        boolean known = t != null && !t.sizes.isEmpty();   // every known pair starts Sharp unless the host already settled on a picture
        try (java.util.Scanner s = new java.util.Scanner(autoNote(c, id), "UTF-8")) {
            if (s.nextInt() == 7) {
                s.nextInt();   // hold
                int fast = s.nextInt(), room = s.nextInt();
                s.nextLong(); s.nextLong(); s.nextInt(); s.nextInt();   // pixels, windows of play (earlier notes end here)
                int settled = s.hasNextInt() ? s.nextInt() : 0;
                if (fast == 0 || known && settled == 0) return 0;
                if (s.hasNextInt() && s.nextInt() == 1) return 2;   // Fast at scale 0 is Handheld in the picker
                return room == 1 ? 3 : 1;
            }
        } catch (java.io.IOException | java.util.NoSuchElementException e) { /* no start yet */ }
        return known ? 0 : 1;
    }
    /** Whether the prepared game will use its 60 fps start, including any change of console mode that goes with it. */
    public static boolean start60(Context c, Profile p, String id) { return p != null && p.fps60Ready() && (!p.extras.fixed60 || wants60(c, id)); }
    /** What a start without a pick is, an index of GameSettings.pictureSizes: 0 Sharp, 1 Fast, 2 Handheld */
    public static int sizeDefault(Context c, String id) { int v = pictureNote(c, id); return v == 3 ? 1 : v; }
    /** What the host learned about a game (DM_AUTO_FILE): the sizes it draws and the automatic hold. Kept over game updates, begun anew when the player sets the hold */
    public static java.io.File autoNote(Context c, String id) { java.io.File d = new java.io.File(c.getFilesDir(), "auto-mode"); d.mkdirs(); return new java.io.File(d, settingsId(id)); }
    /** Xbox button label swap: 0 off; 1 labels (the prompts' A/B and X/Y drawn the Xbox way: DM_XBOX_LABELS, hle_fs.c); 2 labels + confirm with A (A and B by label,
     *  DM_PAD_LABELLED=2, so only X/Y are redrawn). The main screen's default (off), then each game's own */
    static final String[] XBOX_NAMES = {"Off", "Swap labels for X/Y and A/B", "Swap labels for X/Y, swap buttons A/B"};
    public static String xboxLabel(int v) { return Tx.arr(R.array.arr_xbox)[v]; }

    /** Settings › Screen rotation: false = Landscape (the default: the game window is locked to landscape on a phone), true = Automatic (no orientation request, the window follows the display, portrait too) */
    static final String[] ROTATION_NAMES = {"Landscape", "Automatic"};
    static final String[] DISPLAY_NAMES = {"Fit (keep aspect)", "Stretch to screen"};

    /** The one-time hint over the game that says how the panel opens (GameActivity.panelHint), once it has been shown */
    public static boolean panelHinted(Context c) { return of(c).getBoolean("panel_hint", false); }
    public static void panelHinted(Context c, boolean v) { of(c).edit().putBoolean("panel_hint", v).commit(); }
    /** Games whose speed follows the measured frame rate (their profile has fps_decouple sead: the host's sead_rate) get a frame limit instead of 60 / 30 / 20 locking.
     *  The limit is one of PACE_CAPS: 0 = 60 fps (the game's fastest rate, where the measured rate is clamped), or at most that many frames a second (paceOf) */
    public static final int[] PACE_CAPS = {0, 45, 40, 30, 20};   // saved as the rate itself (fps_cap), not an index: 20 was added last, the others keep their meaning
    public static boolean paced(String titleId) { Profile p = Profile.of(titleId); return p != null && p.decoupled; }
    /** Games that count frames and keep their speed by skipping late frames' presents through their own draw flag (fps_decouple skip: runtime/extras/mtf_speed.c). No frame
     *  limit and no change to presentation: the game's own interval holds a shown frame for the frames skipped before it */
    public static boolean frameSkip(String titleId) { Profile p = Profile.of(titleId); return p != null && p.frameSkip; }
    /** Games that show Full game speed at low frame rates (decouple): the paced ones and the frame-skip ones */
    public static boolean fullSpeed(String titleId) { return paced(titleId) || frameSkip(titleId); }
    /** Games whose framework runs whole fixed steps a frame that the host holds (game.tsv fps_steps: hle_fpslock.c steps_tick), as Mario Kart World's */
    public static boolean steps(String titleId) { Profile p = Profile.of(titleId); return p != null && (p.steps || p.found("STEPS_FRAME")); }
    /** Advanced › 3D scene (Game settings, a game with scene_scale rows: SceneRes; before the Resolution presets, Scene resolution): the row's name, "" for Game default (the game's own palette).
     *  Applies under Advanced only (resolutionChoice); a value from before the presets picks the preset it matches (ResPresets.current) */
    public static void sceneRes(Context c, String titleId, String name) { Setting.SCENE_RES.set(c, titleId, name == null || name.isEmpty() ? null : name); }
    public static boolean gameOption(Context c, String titleId, String env) { return of(c).getBoolean(gameKey("opt_" + env, titleId), Recommend.bool(rec(c, titleId, Recommend.OPTION + env), false)); }
    public static void gameOption(Context c, String titleId, String env, boolean on) { of(c).edit().putBoolean(gameKey("opt_" + env, titleId), on).commit(); }
    static String HOLD60_TEXT() { return Tx.s(R.string.game_hold60_text); }
    /** Timing plans use the frame limit even when a generated profile carries only the supported rates. */
    public static boolean limited(String titleId) { Profile p = Profile.of(titleId); return p != null && (p.decoupled || p.fpsLimit > 0 || p.fpsProfileCaps.length > 0); }
    /** A game the host found no limiter for (ownRate): the cap screens offer the host's own frame limit (PACE_CAPS), experimental (PRESENT_ONLY_NOTE) */
    public static boolean ownRateCaps(Context c, String titleId) { return !limited(titleId) && !has60(titleId) && ownRate(c, titleId); }
    /**
     * Such a game with a cap the player chose: the host paces it itself, presenting on its own tick with the game's present interval ignored, as a paced game without the
     * decoupling (GameActivity). It can lower the game's rate and raise one the game holds at 30; a game whose logic counts frames then runs slower or faster
     */
    public static boolean hostCapped(Context c, String titleId) { return ownRateCaps(c, titleId) && Setting.FPS_CAP.own(c, titleId); }
    /** The caps a game's screens offer: PACE_CAPS, and for a game the host paces itself (ownRateCaps) first the screen's faster rates, 120 and 90, when it has them */
    public static int[] paceCaps(Context c, String titleId) {
        Profile p = Profile.of(titleId);
        if (p != null && p.fpsProfileCaps.length > 0) return p.fpsProfileCaps;
        if (!ownRateCaps(c, titleId)) return PACE_CAPS;
        android.view.Display d = ((android.hardware.display.DisplayManager) c.getSystemService(Context.DISPLAY_SERVICE)).getDisplay(android.view.Display.DEFAULT_DISPLAY);
        float hz = 60;
        if (d != null) for (android.view.Display.Mode m : d.getSupportedModes()) hz = Math.max(hz, m.getRefreshRate());
        int[] fast = Math.round(hz) >= 120 ? new int[] {120, 90} : Math.round(hz) >= 90 ? new int[] {90} : new int[0];
        int[] out = java.util.Arrays.copyOf(fast, fast.length + PACE_CAPS.length);
        System.arraycopy(PACE_CAPS, 0, out, fast.length, PACE_CAPS.length);
        return out;
    }
    public static boolean fpsProfile(String titleId) {
        Profile p = Profile.of(titleId);
        return p != null && p.fpsProfileCaps.length > 0;
    }
    /** The profile's default frame limit (game.tsv fps_limit), 0 without one */
    public static int profileLimit(String titleId) { Profile p = Profile.of(titleId); return p == null ? 0 : p.fpsLimit; }
    /** A saved cap as one of PACE_CAPS: the highest at or below it, 20 below that (the main screen's 15 for the other games). Since 20 was added a saved 20 or 15 (only the main
     *  screen's default can be one) is 20 fps here, where it was 30 */
    public static int paceOf(int v) { return v <= 0 ? 0 : v >= 120 ? 120 : v >= 90 ? 90 : v >= 60 ? 0 : v >= 45 ? 45 : v >= 40 ? 40 : v >= 30 ? 30 : 20; }   // 90, 120: paceCaps' own-rate games only
    /** A timing plan's 0 leaves the game in charge. Other limits use 0 for the fastest rate. */
    public static String paceLabel(String titleId, int v) {
        if (v <= 0 && fpsProfile(titleId)) return Tx.s(R.string.game_the_game_s_own);
        if (v <= 0 && limited(titleId) && !paced(titleId)) return Tx.s(R.string.game_uncapped);
        return Tx.s(R.string.game_n_fps, v <= 0 ? 60 : v);
    }
    /** A limited game's cap as saved, without capOf (which turns 45 and 40 into 30 for the other games): its own, else its profile's fps_limit, else the main screen's default, as one of PACE_CAPS */
    public static int paceCap(Context c, String titleId) {
        int pl = profileLimit(titleId);
        if (fpsProfile(titleId)) {
            int saved = ownCap(c, titleId, pl);
            if (saved == -1) return 0;   // Game owned
            if (saved == 0) saved = 60;   // older frame-limit preferences stored 60 as 0
            for (int cap : Profile.of(titleId).fpsProfileCaps) if (cap == saved) return cap;
            return pl;
        }
        Integer r = recCap(c, titleId);   // the recommended limit comes before the profile's and the main screen's (Recommend.effective)
        return paceOf(ownCap(c, titleId, r != null ? r : pl > 0 ? pl : Setting.FPS_CAP.get(c)));
    }
    /** The recommended frame rate cap as the launcher stores it (Recommend.cap), null for none */
    public static Integer recCap(Context c, String titleId) { return Recommend.cap(rec(c, titleId, Recommend.FPS_CAP), limited(titleId)); }
    /** What Reset to defaults forgets beside the settings: hidden notices, what was measured, choices of older versions, the Recommended / Custom card */
    private static final String[] RESET_TOO = {"memory_notice", "ram_saver", "ram_saver_strong", "ram_saver2", "ram_saver_killed", "ram_saver_killed_on", "ram_saver_killed_run", "custom_card"};
    /** Game settings › Reset to defaults: every choice of the game's own back to the main screen's default (Extra environment's lines stay) */
    public static void resetGame(Context c, String titleId) {
        SharedPreferences.Editor e = of(c).edit();
        for (String k : RESET_TOO) e.remove(gameKey(k, titleId));
        e.remove(gameKey("lp_mode", titleId));   // Turn Link Play off, retaining the saved host and room for next time.
        Profile p = Profile.of(titleId);
        if (p != null) {
            for (Profile.Option opt : p.options) e.remove(gameKey("opt_" + opt.env, titleId));
        }
        editTexDetail(e, titleId, null);   // (kept in its Advanced rows)
        Setting.reset(c, titleId, e);
        e.commit();   // one write: an app stopped here has reset all of them or none
        memoryFile(c, titleId).delete();
    }

    // ---- Recommended settings per phone (game.tsv recommend rows: Recommend). Computed at each read, never stored: a release that changes a recommendation reaches every
    // player who did not set that setting for the game. The game's own value wins, then the recommendation, then the main screen's default, then the built-in one ----

    /** What the readiness check found on a driver (Recommend.keep of its answer), kept per driver choice (Recommend.SYSTEM or an installed driver's folder name):
     *  GameActivity's start-up check and the Readiness check screen write it; the matches read it */
    public static void rememberFacts(Context c, String driverChoice, String vulkan) {
        String k = Recommend.keep(vulkan);
        if (!k.isEmpty() && !k.equals(of(c).getString("vk_facts@" + driverChoice, ""))) of(c).edit().putString("vk_facts@" + driverChoice, k).commit();
    }
    /** The phone's own driver's facts from GLES (Recommend.glFacts; GpuGl at the launcher's start), kept only while no readiness check has answered on that driver, so
     *  the recommendations show from a fresh install on; the check's own answer replaces them */
    public static void rememberGlFacts(Context c, String glFacts) {
        String k = Recommend.keep(glFacts);
        if (!k.isEmpty() && of(c).getString("vk_facts@" + Recommend.SYSTEM, "").isEmpty()) of(c).edit().putString("vk_facts@" + Recommend.SYSTEM, k).commit();
    }
    public static java.util.Map<String, String> facts(Context c, String driverChoice) { return Readiness.facts(of(c).getString("vk_facts@" + driverChoice, "")); }

    /** The game's process pins the recommended driver when its readiness check starts (GameActivity.readinessHold): the facts the check
     *  writes cannot move the start to another driver than the one checked */
    private static String pinnedFor, pinnedDriver;
    public static void pinDriver(Context c, String titleId) { pinnedDriver = recommendedDriver(c, titleId); pinnedFor = titleId; }

    /** A game-specific pick or matching driver row takes priority over the bundled default. */
    public static String recommendedDriver(Context c, String titleId) {
        if (titleId == null) return null;
        if (titleId.equals(pinnedFor)) return pinnedDriver;
        if (ThorProfile.bundledSelected(c, titleId)) return ThorProfile.DRIVER;
        Profile p = Profile.of(titleId);
        if (p == null) return null;
        if (p.recommend.isEmpty()) return ThorProfile.defaultRecommendation(c);
        java.util.Map<String, String> sys = facts(c, Recommend.SYSTEM);
        String want = Recommend.driver(Recommend.parse(p.recommend), sys);
        if (want == null) return ThorProfile.defaultRecommendation(c);
        java.util.Map<String, java.util.Map<String, String>> inst = new java.util.LinkedHashMap<>();
        java.util.List<GpuDriver.Info> drivers = GpuDriver.installed(c);   // the bundled Turnip first: the stock and test builds beside it sort ahead of it by folder
        drivers.sort(java.util.Comparator.comparing(i -> !i.dir.getName().equals(ThorProfile.DRIVER)));
        for (GpuDriver.Info i : drivers) inst.put(i.dir.getName(), facts(c, i.dir.getName()));
        return Recommend.resolveDriver(want, sys, inst, java.util.Objects.toString(Setting.GPU_DRIVER.get(c), ""));
    }

    /** The driver choice a game starts with (GpuDriver.selected's): Recommend.SYSTEM or a folder name */
    public static String driverChoice(Context c, String titleId) {
        GpuDriver.Info i = DriverStart.forProgress(c, titleId);
        return i == null ? Recommend.SYSTEM : i.dir.getName();
    }

    /** Resolve game options against the selected driver. A game without rows of its own takes Recommend.EVERY_GAME's. */
    private static java.util.Map<String, String> profileSettings(Context c, String titleId) {
        Profile p = titleId == null ? null : Profile.of(titleId);
        if (titleId == null) return java.util.Collections.emptyMap();
        String rows = p == null || p.recommend.isEmpty() ? Recommend.EVERY_GAME : p.recommend;
        GpuDriver.Info driver = GpuDriver.selected(c, titleId);
        String folder = driver == null ? Recommend.SYSTEM : driver.dir.getName();
        java.util.Map<String, String> f = facts(c, folder);
        // A cached probe identifies the GPU, but the package in the same folder can change on update.
        String v3 = "feature.bundled_query_wait_v3";
        if (rows.contains(v3)) {
            boolean supported = driver != null && ThorProfile.bundledV3(c, folder, driver.packageVersion)
                    && Readiness.queryWaitSupported(driver.queryWaitSkip, f, true, 0);
            f.put(v3, supported ? "1" : "0");
        }
        return Recommend.values(Recommend.parse(rows), f);
    }

    /** The default driver can be recommended even when a game has no other settings to recommend. */
    public static java.util.Map<String, String> recommended(Context c, String titleId) {
        java.util.Map<String, String> out = new java.util.LinkedHashMap<>(profileSettings(c, titleId));
        String d = recommendedDriver(c, titleId);
        if (d != null) out.put(Recommend.DRIVER, d);
        return out;
    }
    public static String rec(Context c, String titleId, String setting) {
        return Recommend.DRIVER.equals(setting) ? recommendedDriver(c, titleId) : profileSettings(c, titleId).get(setting);
    }

    /** Every recommended setting the game offers (Game settings shows each), as it stands: its value, the player's own or not, the recommendation */
    public static java.util.List<Recommend.State> recStates(Context c, String titleId) {
        java.util.List<Recommend.State> out = new java.util.ArrayList<>();
        Profile p = Profile.of(titleId);
        if (p == null) return out;
        java.util.Map<String, String> r = recommended(c, titleId);
        if (!ResPresets.presets(p).isEmpty()) out.add(state(Recommend.RES_PRESET, resolutionChoice(c, titleId), ownResolution(c, titleId), r));
        out.add(state(Recommend.DRIVER, driverChoice(c, titleId), GpuDriver.choice(c, titleId) != null, r));
        boolean dlss = dlssGame(titleId);
        out.add(state(Recommend.UPSCALER, GameUpscaler.fsr4(c, titleId) ? "fsr4" : dlss ? Recommend.DLSS_MODES[GameUpscaler.dlssMode(c, titleId)] : Recommend.UPSCALERS[GameUpscaler.mode(c, titleId)],
                      dlss ? Setting.DLSS_MODE.own(c, titleId) : Setting.UPSCALER.own(c, titleId), r));
        if (steps(titleId)) out.add(state(Recommend.HOLD60, Recommend.onOff(Setting.HOLD_60.get(c, titleId)), Setting.HOLD_60.own(c, titleId), r));
        boolean lim = limited(titleId);
        out.add(state(Recommend.FPS_CAP, Recommend.capName(lim ? paceCap(c, titleId) : fpsCap(c, titleId), lim && !fpsProfile(titleId)), Setting.FPS_CAP.own(c, titleId), r));
        if (p.ramSaver) out.add(Recommend.ramSaver(ramSaverLevel(c, titleId), ownRamSaver(c, titleId), ramSaverDefault(c, titleId)));
        if (drsGame(titleId)) out.add(state(Recommend.DRS, Recommend.DRS_VALUES[Setting.DRS.get(c, titleId)], Setting.DRS.own(c, titleId), r));
        if (p.vegetationDetail) out.add(state(Recommend.VEGETATION, Recommend.onOff(Setting.VEGETATION.get(c, titleId)), Setting.VEGETATION.own(c, titleId), r));
        out.add(state(Recommend.KEEP_GPU_UP, Recommend.onOff(Setting.KEEP_GPU_UP.get(c, titleId)), Setting.KEEP_GPU_UP.own(c, titleId), r));
        out.add(state(Recommend.PSO_ASYNC, Recommend.onOff(Setting.BACKGROUND_PIPELINES.get(c, titleId)), Setting.BACKGROUND_PIPELINES.own(c, titleId), r));
        if (r.containsKey(Recommend.SKIP_QUERY_WAITS)) out.add(state(Recommend.SKIP_QUERY_WAITS, Recommend.onOff(Setting.SKIP_QUERY_WAITS.get(c, titleId)), Setting.SKIP_QUERY_WAITS.own(c, titleId), r));
        if (skipLayersGame(titleId)) out.add(state(Recommend.SKIP_LAYERS, Recommend.onOff(Setting.SKIP_LAYERS.get(c, titleId)), Setting.SKIP_LAYERS.own(c, titleId), r));
        for (Profile.Option o : p.options) {
            String k = Recommend.OPTION + o.env;
            out.add(new Recommend.State(k, o.label, Recommend.onOff(gameOption(c, titleId, o.env)), own(c, "opt_" + o.env, titleId), r.get(k)));
        }
        return out;
    }
    private static Recommend.State state(String setting, String value, boolean own, java.util.Map<String, String> r) {
        String v = setting.equals(Recommend.DRIVER) && Recommend.SYSTEM.equals(value) ? "system" : value, rv = r.get(setting);
        if (setting.equals(Recommend.DRIVER) && Recommend.SYSTEM.equals(rv)) rv = "system";
        return new Recommend.State(setting, Recommend.label(setting), v, own, rv);
    }
    private static boolean own(Context c, String key, String titleId) { return of(c).contains(gameKey(key, titleId)); }

    /** The player picked Custom on the Recommended / Custom card of Game settings (kept per game, so it survives leaving the page, an app update and Prepare again: the card shows
     *  Custom while the player's own values for settings that have no recommendation stand); only Recommended (backToRecommended) and Reset to defaults clear it */
    public static boolean customPicked(Context c, String titleId) { return of(c).getBoolean(gameKey("custom_card", titleId), false); }
    public static void customPicked(Context c, String titleId, boolean on) { if (on) of(c).edit().putBoolean(gameKey("custom_card", titleId), true).commit(); else of(c).edit().remove(gameKey("custom_card", titleId)).commit(); }

    /** Game settings › Use recommended (the "Recommended for this phone" card): the game's own values of the settings that have a recommendation on this phone are removed, so they take it again; the rest stays */
    public static void backToRecommended(Context c, String titleId) {
        SharedPreferences.Editor e = of(c).edit();
        e.remove(gameKey("custom_card", titleId));
        for (Recommend.State s : recStates(c, titleId))
            if (s.recommended != null) for (String k : Recommend.prefKeys(s.setting, dlssGame(titleId))) e.remove(gameKey(k, titleId));
        e.commit();
    }

    /** A recommended value's short name, as the player reads it (a changed row's "Recommended: …" line, a list's "Recommended (…)"): the preset's label, the driver's name
     *  without its version, the Upscaler's or Dynamic resolution's name as its list shows it, a cap in fps, On / Off */
    public static String recName(Context c, String titleId, String setting, String v) {
        if (setting.equals(Recommend.RES_PRESET)) { ResPresets.Preset p = ResPresets.of(ResPresets.presets(Profile.of(titleId)), v); return p == null ? v : p.label; }
        if (setting.equals(Recommend.DRIVER)) {
            if (v.equals("system")) return "System";
            for (GpuDriver.Info i : GpuDriver.installed(c)) if (i.dir.getName().equals(v)) return i.label();
        }
        if (setting.equals(Recommend.RAM_SAVER)) return ramSaverNames()[Recommend.index(Recommend.RAM_LEVELS, v)];
        if (v.equals("on") || v.equals("off")) return v.equals("on") ? "On" : "Off";
        if (setting.equals(Recommend.UPSCALER)) {
            boolean dl = dlssGame(titleId);
            int i = Recommend.index(dl ? Recommend.DLSS_MODES : Recommend.UPSCALERS, v);
            String n = i < 0 ? v : (dl ? Tx.arr(R.array.arr_dlss_modes) : Tx.arr(R.array.arr_upscaler_modes))[i];
            return n.contains(" (") ? n.substring(0, n.indexOf(" (")) : n;
        }
        if (setting.equals(Recommend.DRS)) { int i = Recommend.index(Recommend.DRS_VALUES, v); return i < 0 ? v : DRS_NAMES[i]; }
        if (setting.equals(Recommend.FPS_CAP) && limited(titleId) && !fpsProfile(titleId)) return paceLabel(titleId, Recommend.cap(v, true));
        if (setting.equals(Recommend.FPS_CAP)) return v.equals("own") ? "the game's own" : v + " fps";
        return v;
    }

    /** Dynamic resolution, for games whose profile has drs_ctl rows (the host steers them: probe.c drs_install): the range the render size moves in, as % of the window,
     *  always up to 100 %; {100, 100} is off: the full size and no upscaling. Stored as an index into DRS, the main screen's default then each game's own */
    public static boolean drsGame(String titleId) { Profile p = Profile.of(titleId); return p != null && p.drs; }
    /** Whether this game's frame limit only paces the presents (game.tsv fps_limit_present): the cap screens add PRESENT_ONLY_NOTE() */
    public static boolean presentOnly(String titleId) { Profile p = Profile.of(titleId); return p != null && p.presentOnly; }
    public static String PRESENT_ONLY_NOTE() { return Tx.s(R.string.game_present_only_note); }
    /** A game whose DLSS runs on the host's GSR2 stand-in (game.tsv dlss_standin): its Upscaler row in Game settings and the in-game panel offers the stand-in's modes, with Motion clarity and Temporal sharpness (GameUpscaler, DlssTune) */
    public static boolean dlssGame(String titleId) { Profile p = Profile.of(titleId); return p != null && p.dlss; }
    public static final int[][] DRS = {{100, 100}, {80, 100}, {70, 100}, {60, 100}, {50, 100}, {40, 100}, {30, 100}};   // 30 %: the game's rate table stops at 3x (640x360 at 1080p)
    public static final String[] DRS_NAMES = {"Off", "80%", "70%", "60%", "50%", "40%", "30%"};   // the lowest render size, as % of the window (always up to 100 %)
    static final int DRS_DEFAULT = 5;   // 40-100 %

    /** The game's window size: its own choice, else the default (defaultWindow) */
    public static String gameWindow(Context c, String titleId) { String v = Setting.WINDOW.chosen(c, titleId); return v == null ? defaultWindow(c, titleId) : v; }
    /** A game's default window size: the main screen's when the player chose one there, else its profile's android_window (a workaround for one game, game.tsv), else Phone 1080p */
    public static String defaultWindow(Context c, String titleId) {
        Profile p = Profile.of(titleId);
        if (p != null && p.generated) return p.extras != null && !p.extras.window.isEmpty() ? p.extras.window : "original";   // its size is Fast or Sharp's until the player picks one here (picked)
        if (of(c).contains("window")) return Setting.WINDOW.get(c);
        return p != null && java.util.Arrays.asList(WINDOWS).contains(p.window) ? p.window : WINDOW_DEFAULT;
    }
    /** Whether the game's render size is the profile's or the player's to set: always with a profile written by hand, else once the player picked one, or in a version tuned to a window's size (VersionExtras) */
    public static boolean picked(Context c, Profile p, String titleId) { return p != null && (p.hasResolution() || p.renderCfg()) && (!p.generated || Setting.WINDOW.own(c, titleId) || p.extras != null && !p.extras.window.isEmpty()); }
    /** Without a profile, a picked size that brings its console mode and graphics scale with it: Fast or Sharp then has nothing to say */
    public static boolean sized(Context c, Profile p, String titleId) { return p != null && p.generated && p.resolutionLive() && picked(c, p, titleId); }

    /**
     * The Resolution choice in force for a game with presets: a preset id or ResPresets.ADVANCED; "" for a game without presets. Nothing stored: the preset that the choices
     * from before the presets match (the game's own Game resolution or the main screen's, and Scene resolution: ResPresets.current), the profile's default without them
     */
    public static String resolutionChoice(Context c, String titleId) {
        Profile p = Profile.of(titleId);
        java.util.List<ResPresets.Preset> ps = ResPresets.presets(p);
        if (ps.isEmpty()) return "";
        boolean legacy = Setting.WINDOW.own(c, titleId) || of(c).contains("window") || !Setting.SCENE_RES.get(c, titleId).isEmpty();
        String stored = ResPresets.mapStored(ps, p.presetFrom, Setting.RES_PRESET.get(c, titleId)), r = rec(c, titleId, Recommend.RES_PRESET);
        if (stored.isEmpty() && !ownResolution(c, titleId) && ResPresets.of(ps, r) != null) stored = r;   // nothing of the game's own: the recommended preset, before the main screen's window
        return ResPresets.current(ps, p, SceneRes.presets(p), stored, legacy, gameWindow(c, titleId), Setting.SCENE_RES.get(c, titleId));
    }
    /** Whether a game shows the simple Resolution only: its profile has Resolution presets and the tester rows are off */
    public static boolean simpleRes(Context c, String titleId) { return !Setting.TESTER_ROWS.get(c) && !ResPresets.presets(Profile.of(titleId)).isEmpty(); }
    /** Whether the player chose this game's Resolution: a preset or Advanced, or (from before the presets) its own window or 3D scene */
    static boolean ownResolution(Context c, String titleId) {
        return !Setting.RES_PRESET.get(c, titleId).isEmpty() || Setting.WINDOW.own(c, titleId) || !Setting.SCENE_RES.get(c, titleId).isEmpty();
    }
    /** The window the game starts with: its Resolution preset's, else (Advanced, or a game without presets) Game resolution's (gameWindow) */
    public static String startWindow(Context c, String titleId) {
        return ResPresets.window(ResPresets.presets(Profile.of(titleId)), resolutionChoice(c, titleId), gameWindow(c, titleId));
    }
    /** The 3D scene overlay the game starts with, by its name in the pack's scene_res rows ("" for the game's own palette): its preset's, else (Advanced, or a game without presets) Advanced › 3D scene's */
    public static String startScene(Context c, String titleId) {
        java.util.List<ResPresets.Preset> ps = ResPresets.presets(Profile.of(titleId));
        return ps.isEmpty() ? Setting.SCENE_RES.get(c, titleId) : ResPresets.scene(ps, resolutionChoice(c, titleId), Setting.SCENE_RES.get(c, titleId));
    }

    /**
     * Resolution, Upscaling quality and Graphics quality of a game whose profile has a render_cfg row (Profile.renderCfg): the output in "window" (the Game resolution key, so
     * an older choice carries over), the render scale in "render_pct" and the graphics quality in "gfx_quality" (1 quality, 0 performance), each per game. Read through
     * Profile.renderSetting (the lazy migration of an older Game resolution value); a pick writes all three
     */
    public static Profile.Render render(Context c, Profile p, String titleId) {
        return p.renderSetting(gameWindow(c, titleId), Setting.RENDER_PCT.get(c, titleId), Setting.GFX_QUALITY.get(c, titleId));
    }
    public static void render(Context c, String titleId, Profile.Render r) {
        Setting.WINDOW.set(c, titleId, r.out); Setting.RENDER_PCT.set(c, titleId, r.pct); Setting.GFX_QUALITY.set(c, titleId, r.quality ? 1 : 0);
    }
    /** Back to the game's own sizes */
    public static void renderOwn(Context c, String titleId) { Setting.WINDOW.set(c, titleId, null); Setting.RENDER_PCT.set(c, titleId, null); Setting.GFX_QUALITY.set(c, titleId, null); }
    /** The device class of the host's render target pool choice (vka_low_ram: MemTotal 12 GiB or less; ActivityManager's totalMem is MemTotal) */
    public static boolean lowRam(Context c) {
        android.app.ActivityManager am = (android.app.ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null) return true;
        android.app.ActivityManager.MemoryInfo m = new android.app.ActivityManager.MemoryInfo();
        am.getMemoryInfo(m);
        return m.totalMem <= (12L << 30);
    }

    /**
     * The frame rate cap (the in-game panel): -1 = not set (the game profile's fps_target), 0 = the game's own, else 15, 20, 30 or 60. DM_FPS_TARGET for the host at
     * start, and Native.fpsCapSet while the game runs. A DM_FPS_TARGET line in env.txt overrides it for a run. 40 and 45 are no longer offered (they did not hold):
     * a stored 40 or 45 reads as the next lower cap (capOf), so an older install keeps a working choice.
     */
    public static final int[] FPS_CAPS = {0, 60, 30, 20, 15};
    /** A stored cap as one of FPS_CAPS: -1 and 0 as they are, else the highest offered cap at or below it (45 → 30), the game's own when none is */
    static int capOf(int v) {
        if (v <= 0) return v;
        int best = 0;
        for (int k : FPS_CAPS) if (k > 0 && k <= v && k > best) best = k;
        return best;
    }
    /** The caps a game's frame rate choice offers: FPS_CAPS, and 45 and 40 for a version that runs at any rate at full speed (VersionExtras.measured) */
    public static int[] fpsCaps(String id) { Profile p = Profile.of(id); return p != null && p.extras != null && p.extras.measured ? new int[] {0, 60, 45, 40, 30, 20, 15} : FPS_CAPS; }
    /** Such a game's own pick of 45 or 40, else 0: the host then limits the frames and hands the game the measured rate (GameActivity) */
    public static int measuredCap(Context c, String id) { int v = ownCap(c, id, 0); return (v == 45 || v == 40) && fpsCaps(id) != FPS_CAPS ? v : 0; }
    public static boolean hasFpsLocker(String id) { return "010015100B514000".equalsIgnoreCase(id) || "010093C0215B4000".equalsIgnoreCase(id); }
    public static boolean fpsLocker(Context c, String id) {
        return hasFpsLocker(id) && Setting.FPS_LOCKER.get(c, id);
    }
    public static int fpsCap(Context c) { return capOf(Setting.FPS_CAP.get(c)); }
    /** The stored cap of a game, dflt without one */
    private static int ownCap(Context c, String titleId, int dflt) { Integer v = Setting.FPS_CAP.chosen(c, titleId); return v == null ? dflt : v; }
    /** The game's cap: its own (set in its Game settings or its in-game panel), else the recommended one, else the default */
    public static int fpsCap(Context c, String titleId) { if (old60(c, titleId)) return 60; int m = measuredCap(c, titleId); if (m > 0) return m; Integer r = limited(titleId) ? null : recCap(c, titleId); return capOf(ownCap(c, titleId, r != null ? r : fpsCap(c))); }
    /** Whether the game starts with a cap chosen for it, its own or the recommended one (a limited game passes DM_FPS_LIMIT only then: GameActivity) */
    public static boolean chosenFpsCap(Context c, String titleId) { return Setting.FPS_CAP.own(c, titleId) || recCap(c, titleId) != null; }

    /**
     * Whether the host found that this game picks its own frame rate (its cap status reports no rate it can hold: Native.fpsCapStatus rates 0), as the last run
     * saw it: its Game settings and its in-game panel then show no cap choices, which would do nothing. Written by GameActivity and the panel while the game runs.
     */
    public static boolean ownRate(Context c, String titleId) { return of(c).getBoolean(gameKey("own_rate", titleId), false); }
    public static void ownRate(Context c, String titleId, boolean v) { if (ownRate(c, titleId) != v && !has60(titleId)) of(c).edit().putBoolean(gameKey("own_rate", titleId), v).commit(); }
    /** null: back to the default */
    public static void fpsCap(Context c, String titleId, Integer v) {
        if (has60(titleId)) of(c).edit().remove(gameKey("own_rate", titleId)).commit();   // (old60)
        Setting.FPS_CAP.set(c, titleId, v);
    }
    /** A version known to run at 60 fps where the game itself holds 30 (VersionExtras.fps60): its default, as with a profile */
    public static boolean has60(String titleId) { Profile p = Profile.of(titleId); return p != null && p.extras != null && p.extras.fps60.contains("DM_FPS_TARGET"); }   // (three only need the display's own ticks and are paced by a limit, as with their profile)
    /** Its cap was picked as 60 fps among the frame limits (ownRateCaps), which stored that as 0, before the app knew its 60. The next pick ends that (fpsCap) */
    private static boolean old60(Context c, String titleId) { return has60(titleId) && ownRate(c, titleId) && ownCap(c, titleId, -1) == 0; }
    /** One whose patches hold 60 only (VersionExtras.fixed60): its cap changes at the next start */
    public static boolean fixed60(String titleId) { return has60(titleId) && Profile.of(titleId).extras.fixed60; }
    /** Such a version's cap is 60 fps: the player picked no other rate, for it or on the main screen */
    public static boolean wants60(Context c, String titleId) { int v = has60(titleId) ? fpsCap(c, titleId) : 0; return v < 0 || v == 60; }

    /** Game settings › Controls › Motion sensitivity: how far the phone's gyro turns the game's aim, a step of MOTION_PCT (100 % = the real turn, as on a console); DM_MOTION_SENS, always
     *  passed (default 50 %: a held phone is heavier and less steady than a Switch); stored as the percentage, so the steps can change */
    public static final int[] MOTION_PCT = {10, 20, 30, 40, 50, 60, 75, 100, 125, 150};
    public static final String[] MOTION_NAMES = {"10%", "20%", "30%", "40%", "50%", "60%", "75%", "100%", "125%", "150%"};
    public static final int MOTION_DEFAULT = 4;
    public static int motionSens(Context c, String titleId) {
        int pct = Setting.MOTION_SENSITIVITY.get(c, titleId);
        int best = MOTION_DEFAULT;
        for (int i = 0; i < MOTION_PCT.length; i++) if (Math.abs(MOTION_PCT[i] - pct) < Math.abs(MOTION_PCT[best] - pct)) best = i;
        return best;
    }
    public static float motionFactor(Context c, String titleId) { return MOTION_PCT[motionSens(c, titleId)] / 100f; }
    /** null removes the game's own choice */
    public static void motionSens(Context c, String titleId, Integer v) { Setting.MOTION_SENSITIVITY.set(c, titleId, v == null ? null : MOTION_PCT[v]); }
    /** A controller's own button mapping (PadMap's spec) by its descriptor, "" = none: it follows Settings' */
    public static String controllerMap(Context c, String descriptor) { return of(c).getString("pad_map_of:" + descriptor, ""); }
    public static void controllerMap(Context c, String descriptor, String spec) { put(c, "pad_map_of:" + descriptor, spec.isEmpty() ? null : spec); }
    /** A gamepad's sticks: the dead zone in percent of full tilt (DM_PAD_DEADZONE) and the sensitivity in percent (DM_PAD_STICK_SENS). Settings' default, then each
     *  game's own; read when the game starts, and passed only where it is not the host's own value */
    public static final int DEADZONE_DEFAULT = 10, DEADZONE_MAX = 50, STICK_DEFAULT = 100, STICK_MIN = 50, STICK_MAX = 200;
    private static int clampPct(int v, int lo, int hi) { return Math.max(lo, Math.min(hi, v)); }
    public static void stickEnv(Context c, String titleId, java.util.List<String> env) {
        int dz = Setting.DEAD_ZONE.get(c, titleId), sens = Setting.STICK_SENSITIVITY.get(c, titleId);
        if (dz != DEADZONE_DEFAULT) env.add("DM_PAD_DEADZONE=" + dz / 100f);
        if (sens != STICK_DEFAULT) env.add("DM_PAD_STICK_SENS=" + sens / 100f);
        if (Setting.STICK_DPAD.get(c, titleId)) env.add("DM_PAD_STICK_DPAD=1");
        if (Setting.TOUCH_ROLL.get(c)) env.add("DM_TOUCH_ROLL=1");
    }

    /** The notice that a game wants more memory, hidden by the player for this game: what it was about (GameActivity.warnKey), "" = shown. A driver change shows it again */
    public static String memoryNotice(Context c, String titleId) { return of(c).getString(gameKey("memory_notice", titleId), ""); }
    /** null: shown again */
    public static void memoryNotice(Context c, String titleId, String key) { put(c, gameKey("memory_notice", titleId), key); }
    /** Game settings › Skip hidden layers (experimental), for a game whose profile names such layers (game.tsv skip_layers): draws of those pixel shaders are
     *  dropped (DM_VK_SKIP_FS). Off by default: the layers were judged hidden by eye in a few places only */
    public static boolean skipLayersGame(String titleId) { Profile p = Profile.of(titleId); return p != null && !p.skipLayers.isEmpty(); }
    static String skipLayersKeys(String titleId) { Profile p = Profile.of(titleId); return p == null ? "" : p.skipLayers; }
    /** The mods the player turned off for a game (Mods.encodeOff); a mod not listed is on */
    public static java.util.Set<String> modsOff(Context c, String titleId) { return Mods.decodeOff(of(c).getString(gameKey("mods_off", titleId), "")); }
    public static void modOff(Context c, String titleId, String name, boolean off) {
        java.util.Set<String> s = modsOff(c, titleId);
        if (off) s.add(name); else s.remove(name);
        of(c).edit().putString(gameKey("mods_off", titleId), Mods.encodeOff(s)).commit();
    }
    public static boolean cheatsGame(String titleId) { Profile p = Profile.of(titleId); return p != null && p.cheats; }
    /** The cheats turned on in the in-game panel, by key (Cheats.Entry.key), kept per game and written into &lt;build&gt;.enabled before each start (Cheats.install) */
    public static java.util.Set<String> cheatsOn(Context c, String titleId) { return Cheats.decodeOn(of(c).getString(gameKey("cheats_on", titleId), "")); }
    public static void cheatsOn(Context c, String titleId, java.util.Set<String> on) { of(c).edit().putString(gameKey("cheats_on", titleId), Cheats.encodeOn(on)).commit(); }
    public static void cheatOn(Context c, String titleId, String key, boolean on) {
        java.util.Set<String> s = cheatsOn(c, titleId);
        if (on) s.add(key); else s.remove(key);
        cheatsOn(c, titleId, s);
    }
    /**
     * RAM saver (per game; the default is ramSaverDefault): DM_VK_RAM_SAVER=1 trims the Vulkan texture cache to keep the process under 70% of the phone's RAM, with softer textures
     * and one background compile in play. Lines in env.txt or the game's own lines win.
     */
    public static boolean ramSaver(Context c, String titleId) { return ramSaverLevel(c, titleId) > 0; }
    /** 0 Off, 1 On, 2 Strong (DM_VK_RAM_SAVER=2: also softest textures, fewer pipelines made ahead). "ram_saver_level"
     *  holds the player's choice; an older stored switch ("ram_saver2") is On or Off as it was, never Strong. Never set: ramSaverDefault */
    public static int ramSaverLevel(Context c, String titleId) {
        strongMoved(c, titleId);
        SharedPreferences p = of(c);
        Integer level = Setting.RAM_SAVER.chosen(c, titleId);
        if (level != null) return level;
        if (p.contains(gameKey("ram_saver2", titleId))) return p.getBoolean(gameKey("ram_saver2", titleId), false) ? 1 : 0;
        return ramSaverDefault(c, titleId);
    }
    public static boolean ownRamSaver(Context c, String titleId) { return Setting.RAM_SAVER.own(c, titleId) || of(c).contains(gameKey("ram_saver2", titleId)); }
    /** v null: back to the default */
    public static void ramSaverLevel(Context c, String titleId, Integer v) {
        Setting.RAM_SAVER.set(c, titleId, v);
        of(c).edit().remove(gameKey("ram_saver2", titleId)).commit();
    }
    /** Android stopped the game for memory while it was played (ExitWatch.end, which can tell of one run several times): noted with whether RAM saver was on in that run */
    public static void memoryKilled(Context c, String titleId, String run) {
        if (titleId == null || run.equals(of(c).getString(gameKey("ram_saver_killed_run", titleId), null))) return;
        of(c).edit().putBoolean(gameKey(ramSaver(c, titleId) ? "ram_saver_killed_on" : "ram_saver_killed", titleId), true)
                .putString(gameKey("ram_saver_killed_run", titleId), run).commit();
    }
    private static int killed(Context c, String titleId) {
        return of(c).getBoolean(gameKey("ram_saver_killed_on", titleId), false) ? 2 : of(c).getBoolean(gameKey("ram_saver_killed", titleId), false) ? 1 : 0;
    }
    /** The graphics chip stopped in this game's last run: its next start leaves marks that say which part of the picture it was in (once; they cost a little speed) */
    public static void gpuLost(Context c, String titleId) { if (titleId != null) of(c).edit().putBoolean(gameKey("gpu_lost", titleId), true).apply(); }
    public static boolean takeGpuLost(Context c, String titleId) {
        boolean lost = of(c).getBoolean(gameKey("gpu_lost", titleId), false);
        if (lost) of(c).edit().remove(gameKey("gpu_lost", titleId)).commit();
        return lost;
    }
    /** What the host measured of the game's memory (vka_tex.c mem_need): ExitNotice.NEEDS, FITS or UNMEASURED. Begun anew by Reset to defaults */
    static java.io.File memoryFile(Context c, String id) { return new java.io.File(autoNote(c, id).getPath() + ".mem"); }
    static int memoryNote(Context c, String id) {
        try (java.util.Scanner s = new java.util.Scanner(memoryFile(c, id), "UTF-8")) { int v = s.nextInt(); return v == ExitNotice.NEEDS || v == ExitNotice.FITS ? v : ExitNotice.UNMEASURED; }
        catch (java.io.IOException | java.util.NoSuchElementException e) { return ExitNotice.UNMEASURED; }   // (not measured yet)
    }
    /** For every game, by the device's memory and what the game needs (ExitNotice.ramSaverStart) */
    public static int ramSaverDefault(Context c, String titleId) {
        android.app.ActivityManager am = (android.app.ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null || titleId == null) return 0;
        android.app.ActivityManager.MemoryInfo m = new android.app.ActivityManager.MemoryInfo();
        am.getMemoryInfo(m);
        Profile pr = Profile.of(titleId);
        return ExitNotice.ramSaverStart(pr != null && pr.ramSaver, killed(c, titleId), Profile.switch2(titleId), memoryNote(c, titleId), m.totalMem);
    }
    public static String[] ramSaverNames() { return new String[] {Tx.s(R.string.game_ram_saver_off), Tx.s(R.string.game_ram_saver_on), Tx.s(R.string.game_ram_saver_strong)}; }
    /** Until 2026-12-09 RAM saver had two switches. "ram_saver" is not carried over (soft textures, the part that helped, are everyone's default now); Strong
     *  ("ram_saver_strong") becomes RAM saver on with Texture detail Softest, once */
    private static void strongMoved(Context c, String titleId) {
        String k = gameKey("ram_saver_strong", titleId);
        if (!of(c).contains(k)) return;
        boolean strong = of(c).getBoolean(k, false);
        SharedPreferences.Editor e = of(c).edit().remove(k);
        if (strong && !of(c).contains(gameKey("ram_saver2", titleId))) e.putBoolean(gameKey("ram_saver2", titleId), true);
        if (strong && !ownTexDetail(c, titleId)) editTexDetail(e, titleId, 2);
        e.commit();
    }
    /**
     * Texture detail (per game; the Advanced rows DM_VK_TEX_SOFT and DM_VK_TEX_SOFT_LEVELS hold it, also set on the Advanced page and by the fix finder): 0 Full (DM_VK_TEX_SOFT=0), 1 Softer (soft textures,
     * one level left out), 2 Softest (DM_VK_TEX_SOFT_LEVELS=2; 3 from the Advanced row shows as Softest too). Unset is Automatic: full detail (or the profile's, texDetailDefault),
     * softer by itself with RAM saver (On Softer, Strong Softest) or while the scene does not fit the memory (DM_VK_TEX_SOFT_AUTO)
     */
    public static int texDetail(Context c, String titleId) {
        int saver = ramSaverLevel(c, titleId);   // moves an old Strong before reading the Advanced rows
        return texDetail(titleId, saver, AdvancedSettings.effective(c, "DM_VK_TEX_SOFT", titleId), AdvancedSettings.effective(c, "DM_VK_TEX_SOFT_LEVELS", titleId));
    }
    // Developer lines can contain decimal numbers and trailing comments. VKA_ENV takes the integer part.
    public static int textureNumber(String text) {
        String v = text.trim().split("\\s+", 2)[0];
        try { return v.startsWith("0x") || v.startsWith("0X") ? Integer.decode(v) : (int) Double.parseDouble(v); }
        catch (NumberFormatException e) { return 0; }
    }
    // A later explicit line, even an empty value, overrides any Advanced suggestion.
    public static boolean softOfferBlocked(String titleId, int saver, java.util.List<String> lines) {
        for (String kv : lines) {
            if (kv.startsWith("DM_VK_TEX_SOFT=")) return true;
            if (kv.startsWith("DM_VK_RAM_SAVER=")) saver = textureNumber(kv.substring("DM_VK_RAM_SAVER=".length()));
        }
        return texDetail(titleId, saver, null, null) > 0;
    }
    public static final class MemoryDefaults {
        public final boolean saver, detail;
        MemoryDefaults(boolean saver, boolean detail) { this.saver = saver; this.detail = detail; }
    }
    // Which per-game rows prevent the 8 GB default from taking effect? Resetting the rows
    // cannot remove a separate override in a file, the game's environment or global Advanced.
    public static MemoryDefaults memoryDefaults(Context c, String id, int recommended, java.util.List<String> extra) {
        if (recommended != 2 || AdvancedSettings.effective(c, "DM_VK_RAM_SAVER", id) != null
                || AdvancedSettings.own(c, "DM_VK_TEX_SOFT", null) != null
                || AdvancedSettings.own(c, "DM_VK_TEX_SOFT_LEVELS", null) != null) return null;
        for (String kv : extra) {
            if (kv.startsWith("DM_VK_RAM_SAVER=") || kv.startsWith("DM_VK_TEX_SOFT=") || kv.startsWith("DM_VK_TEX_SOFT_LEVELS=")) return null;
        }
        boolean saver = ramSaverLevel(c, id) < recommended;
        // Evaluate the texture choice with Strong, since it can already be Softest after that one change.
        boolean detail = texDetail(id, recommended, AdvancedSettings.own(c, "DM_VK_TEX_SOFT", id),
                AdvancedSettings.own(c, "DM_VK_TEX_SOFT_LEVELS", id)) < 2;
        return saver || detail ? new MemoryDefaults(saver, detail) : null;
    }
    /** Match soft_on and soft_levels at startup. The explicit choice wins over RAM saver. */
    public static int texDetail(String titleId, int saver, String on, String lv) {
        if (on == null || on.isEmpty() ? saver < 1 && texDetailDefault(titleId) == 0 : textureNumber(on) == 0) return 0;
        if (lv == null || lv.isEmpty()) return saver >= 2 ? 2 : 1;
        int levels = textureNumber(lv);
        return levels == 0 || levels == 1 ? 1 : 2;   // soft_levels clamps to 1..3
    }
    /** Full, or Softer for a profile with tex_soft on (none now): what the host does with no DM_VK_TEX_SOFT line */
    static int texDetailDefault(String titleId) { Profile p = Profile.of(titleId); return p != null && p.texSoft ? 1 : 0; }
    static boolean ownTexDetail(Context c, String titleId) { return AdvancedSettings.own(c, "DM_VK_TEX_SOFT", titleId) != null || AdvancedSettings.own(c, "DM_VK_TEX_SOFT_LEVELS", titleId) != null; }
    /** null: the profile's default (texDetailDefault) */
    public static void texDetail(Context c, String titleId, Integer v) {
        SharedPreferences.Editor e = of(c).edit();
        editTexDetail(e, titleId, v);
        e.commit();
    }
    private static void editTexDetail(SharedPreferences.Editor e, String titleId, Integer v) {
        AdvancedSettings.edit(e, "DM_VK_TEX_SOFT", titleId, v == null ? null : v == 0 ? "0" : "1");
        AdvancedSettings.edit(e, "DM_VK_TEX_SOFT_LEVELS", titleId, v == null || v == 0 ? null : String.valueOf(v));
    }
    /** The dialog's choices: Automatic (nothing set), then texDetailNames */
    public static String[] texDetailChoices() { String[] n = texDetailNames(); return new String[] {Tx.s(R.string.game_automatic), n[0], n[1], n[2]}; }
    public static int texDetailChoice(Context c, String titleId) { int v = texDetail(c, titleId); return ownTexDetail(c, titleId) ? v + 1 : 0; }   // (texDetail first: it moves an old Strong over)
    static String[] texDetailNames() { return new String[] {Tx.s(R.string.game_texture_full), Tx.s(R.string.game_softer), Tx.s(R.string.game_texture_softest)}; }

    /** Whether the launcher takes the adb control commands of the intents that start it (AdbControl: add a game, start Prepare, install or pick a GPU driver, export or
     *  import a pack; platform/android/TESTING.md): a test build always; a play or release build only while Settings › Help › ADB control (debug) is on, off by default */
    public static boolean adbControl(Context c) { return AdbControl.allowed(BuildConfig.NX_PLAY, Setting.ADB_CONTROL.get(c)); }

    /** The optional shader update's row (GameSettings) was dismissed for this game at this shader library version (BuildConfig.NX_DMSH_VK_CHAIN): it comes back with the next version */
    public static boolean shaderUpdateDismissed(Context c, String titleId, String chain) { return chain.equals(of(c).getString(gameKey("shader_update_dismissed", titleId), "")); }
    public static void dismissShaderUpdate(Context c, String titleId, String chain) { put(c, gameKey("shader_update_dismissed", titleId), chain); }
    /** The folded row opened again (GameSettings: a tap on "Shaders: built while playing") */
    static void undismissShaderUpdate(Context c, String titleId) { put(c, gameKey("shader_update_dismissed", titleId), null); }

    /** The game's own lines as the shader layer's rules read them (ShaderLibs.layerCovers): with DM_VK_LAYER=0 added while {@link #layerBuild} is off */
    public static String layerEnv(Context c, String titleId) {
        String e = Setting.EXTRA_LINES.get(c, titleId);
        return Setting.SHADERS_WHILE_PLAYING.get(c, titleId) ? e : (e.isEmpty() ? "" : e + "\n") + "DM_VK_LAYER=0";
    }

    /** The one-time explanation at the first start of a game that builds its shaders as it plays (MainActivity.launch) was shown */
    public static boolean layerExplained(Context c, String titleId) { return of(c).getBoolean(gameKey("layer_explained", titleId), false); }
    /** "Start anyway" was chosen for this game on a phone with large memory pages (BigPages) */
    static boolean bigPages(Context c, String titleId) { return of(c).getBoolean(gameKey("big_pages", titleId), false); }
    static void markBigPages(Context c, String titleId) { of(c).edit().putBoolean(gameKey("big_pages", titleId), true).commit(); }
    public static void markLayerExplained(Context c, String titleId) { of(c).edit().putBoolean(gameKey("layer_explained", titleId), true).commit(); }
    public static void gameEnv(Context c, String titleId, String text) { Setting.EXTRA_LINES.set(c, titleId, text == null || text.trim().isEmpty() ? null : text.trim()); }

    private static void put(Context c, String key, String v) {
        if (v == null) of(c).edit().remove(key).commit();
        else of(c).edit().putString(key, v).commit();
    }

    /**
     * Folders the user picked (main screen, Folders…), as /storage paths; null = the default. Kept in the app's preferences, so an APK update keeps them (an
     * uninstall does not). "pack_<title ID>": the game's pack folder (pack.tsv and shaders/; default the app's packs/<id> when it holds one, else
     * <game>/../<id>-work/android-pack, Pack.find; the older single-game "pack" key is still read when it holds a pack of that title, Folders.packFor);
     * "save_<title ID>": the game's save folder, given to the host as DM_SAVE (default the app's saves/<id>, AppStorage.save).
     */
    public static String folder(Context c, String key) { return of(c).getString("folder_" + key, null); }
    public static void folder(Context c, String key, String path) { of(c).edit().putString("folder_" + key, path).commit(); }

    /**
     * The default save folder of versions up to 0.1.0, on shared storage: <Switch2 root>/saves/<id> for the play app, saves-test/<id> for the others, the root
     * being the folder that holds the game folder or the .nup. The default is now the app's own saves/<id> (AppStorage.save); a save found here is copied in once
     * (SaveMigrate, GameActivity.saveDir), and this folder is never changed
     */
    public static java.io.File oldSaveDefault(java.io.File game, String id) {
        return new java.io.File(game.getAbsoluteFile().getParentFile(), (BuildConfig.NX_PLAY ? "saves/" : "saves-test/") + id);
    }

    /** The old default save folder whose save was copied into app storage (SaveMigrate), null when none was. Written by the game's process (GameActivity) */
    public static String migratedFrom(Context c, String id) {
        String path = of(c).getString("save_migrated_owner@" + id, null);
        if (path != null) return path;
        // Older versions shared a settings key across programs. Only the source folder names the actual save owner.
        String shared = of(c).getString(gameKey("save_migrated", id), null);
        if (shared != null && shared.endsWith("/" + id)) return shared;
        // Before shared settings, a standalone program recorded its own migration.
        return id.equals(settingsId(id)) ? null : of(c).getString("save_migrated@" + id, null);
    }
    public static void migratedFrom(Context c, String id, String path) { put(c, "save_migrated_owner@" + id, path); }

    /** An empty folder alone is no evidence. It might be the first start with the old save offline. */
    public static boolean saveInitialized(Context c, String id) {
        return of(c).getBoolean("save_initialized@" + id, false) || migratedFrom(c, id) != null;
    }
    public static boolean markSaveInitialized(Context c, String id) { return of(c).edit().putBoolean("save_initialized@" + id, true).commit(); }

    /** Where a game's save backups go (SaveStore): <Switch2 root>/save-backups/<id>, the root being the game folder's parent, for the play and the test app alike
     *  (each backup's manifest says which save folder it came from) */
    public static java.io.File backupsDir(java.io.File game, String id) {
        return new java.io.File(game.getAbsoluteFile().getParentFile(), "save-backups/" + id);
    }

    /**
     * Which build a log or a screenshot came from. Play and release apps: "Asterwake 1.0.6 · 1a50bdafabd2" (the app name, the version up to its "-", the commit);
     * test app: "Asterwake test · int@6a6448d" (the branch without "android-", the commit). "+dirty" follows the commit when the
     * tree had changes. The play app adds " · official" when the release key signed the APK, else " · unofficial build" (Signer). The main screen shows it and it
     * is the first line of every game log ("[nxlaunch] build ...").
     */
    public static String buildTag(Context ctx) {
        if ("dev.asterwake.android".equals(ctx.getPackageName()))
            return ctx.getString(R.string.app_name) + " " + BuildConfig.VERSION_NAME + " · " + BuildConfig.NX_COMMIT;
        return Signer.tag(Signer.buildTag(ctx.getString(R.string.app_name), BuildConfig.NX_PLAY, buildId()), BuildConfig.NX_PLAY, signers(ctx));
    }

    private static String[] signers;

    /** The SHA-256 of each certificate that signed this APK (its current signers, not past ones of a rotated key), read once; empty when it cannot be read */
    static synchronized String[] signers(Context ctx) {
        if (signers != null) return signers;
        try {
            android.content.pm.SigningInfo si = ctx.getPackageManager().getPackageInfo(ctx.getPackageName(), android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES).signingInfo;
            android.content.pm.Signature[] sig = si == null ? new android.content.pm.Signature[0] : si.getApkContentsSigners();
            String[] h = new String[sig.length];
            for (int i = 0; i < sig.length; i++) h[i] = Signer.sha256(sig[i].toByteArray());
            signers = h;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            signers = new String[0];
        }
        return signers;
    }

    /** Which key signed this APK, for logs and reports: the signer's SHA-256, first 16 hex digits */
    public static String signerId(Context ctx) { return Signer.shortId(signers(ctx)); }

    /** The build identifier alone (Signer.buildId): "launcher-2@4a15067", "0.1 · 6a6448d". Home shows it under its title (the build tag would not fit a phone's width) */
    static String buildId() {
        return Signer.buildId(BuildConfig.NX_PLAY, BuildConfig.VERSION_NAME, BuildConfig.NX_COMMIT, BuildConfig.NX_DIRTY, BuildConfig.NX_BRANCH);
    }

    /** This build's kind (BuildKind.of on BuildConfig): preview, hotfix, critical, major, or "" for a test build */
    public static String buildKind() { return BuildKind.of(BuildConfig.VERSION_NAME, BuildConfig.NX_RELEASE_KIND); }

    // ---- Look: theme, background, UI sounds (Settings › Appearance) ----
    static final String[] THEME_NAMES = {"Follow the system", "Light", "Dark"};
    static final String[] BACKGROUND_NAMES = {"Bananas", "Plain", "My picture"};

    public static long playedMs(Context c, String titleId) { return open(c, "play_time").getLong(titleId, 0); }
    public static void addPlayedMs(Context c, String titleId, long ms) {
        SharedPreferences time = open(c, "play_time");
        time.edit().putLong(titleId, time.getLong(titleId, 0) + ms).commit();
    }
}
