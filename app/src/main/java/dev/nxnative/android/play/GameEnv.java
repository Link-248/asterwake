package dev.nxnative.android.play;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.settings.VersionExtras;
import dev.nxnative.android.base.App;
import dev.nxnative.android.base.BuildKind;
import dev.nxnative.android.base.Logs;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.formats.PickedPath;
import dev.nxnative.android.formats.Streams;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.ComputeProgress;
import dev.nxnative.android.library.DumpLayout;
import dev.nxnative.android.library.GameHost;
import dev.nxnative.android.library.LayerDir;
import dev.nxnative.android.library.ShaderLibs;
import dev.nxnative.android.library.Users;
import dev.nxnative.android.options.CheatsUi;
import dev.nxnative.android.options.GameFonts;
import dev.nxnative.android.options.LinkPlay;
import dev.nxnative.android.options.ModsUi;
import dev.nxnative.android.saves.MiiStore;
import dev.nxnative.android.saves.UserImages;
import dev.nxnative.android.settings.AdvancedSettings;
import dev.nxnative.android.settings.Cheats;
import dev.nxnative.android.settings.GameLanguage;
import dev.nxnative.android.settings.GameUpscaler;
import dev.nxnative.android.settings.GpuDriver;
import dev.nxnative.android.settings.Languages;
import dev.nxnative.android.settings.Lsfg;
import dev.nxnative.android.settings.MesaGl;
import dev.nxnative.android.settings.Mods;
import dev.nxnative.android.settings.PictureFit;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.settings.Readiness;
import dev.nxnative.android.settings.Recommend;
import dev.nxnative.android.settings.RendererEnv;
import dev.nxnative.android.settings.ResPresets;
import dev.nxnative.android.settings.SceneRes;
import dev.nxnative.android.settings.ScreenShape;
import dev.nxnative.android.settings.ThorProfile;
import dev.nxnative.android.ui.AppVolume;
import dev.nxnative.android.updates.ExitWatch;
import dev.nxnative.android.updates.ReportEvidence;
import dev.nxnative.android.updates.Reports;

import android.os.Build;
import android.os.Handler;
import android.system.ErrnoException;
import android.system.Os;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;

public final class GameEnv {
    private final GameActivity act;
    private final GpuSetup gpu;

    public GameEnv(GameActivity act, GpuSetup gpu) {
        this.act = act;
        this.gpu = gpu;
    }

    static boolean fps60Run;   // this process's game started as its version runs at 60 fps (VersionExtras.fps60)
    static boolean measuredRun;   // DM_SEAD_STEP=rate stays active even after the panel changes the saved 40 or 45 fps
    static boolean hostPacedRun;   // this process's game started host-paced (Prefs.hostCapped): the in-game panel's 60 fps is then the host's limit of 60, not none. Static: a screen recreated after the start (the Thor's displays) runs no start() of its own
    static String runProfileKey;

    /** The DM_ switches this build reads (BuildConfig.NX_ENV_SWITCHES, from docs/env_switches.tsv) */
    static final java.util.Set<String> KNOWN_SWITCHES = new java.util.HashSet<>(java.util.Arrays.asList(BuildConfig.NX_ENV_SWITCHES.split(" ")));
    private final List<String> unknownNotes = new ArrayList<>();
    public void addLaunchNote(String message) { unknownNotes.add(message); }
    private List<String> advNotes = new ArrayList<>();   // the [adv] log lines: every override in effect and where it came from (AdvancedSettings.notes)
    private String shapeNote;   // Aspect ratio › Screen shape: the window it read and the shape passed, for the log

    /** Where a user line with this key came from, for the [RED] line: the last of env.txt, the game's settings, env-<id>.txt that has it */
    private String switchFrom(String key, File files, String id) {
        String from = "env.txt";
        if (has(RendererEnv.envLines(Setting.EXTRA_LINES.get(act, id)), key)) from = "the game's settings";
        if (has(RendererEnv.quietEnv(new File(files, "env-" + id + ".txt")), key)) from = "env-" + id + ".txt";
        return from;
    }
    private static boolean has(List<String> lines, String key) { for (String kv : lines) if (kv.substring(0, kv.indexOf('=')).trim().equals(key)) return true; return false; }

    /** The display's refresh rate in whole Hz (60, 90, 120...), 60 when it can't be read */
    private int displayHz() {
        android.view.Display d = act.getDisplay();
        int hz = d == null ? 60 : Math.round(d.getRefreshRate());
        return hz >= 30 && hz <= 240 ? hz : 60;
    }

    private static Profile.Render startRender;   // the render setting this run started with (settingsEnv), null for a game without a render_cfg row
    public Profile.Render startRender() { return startRender; }

    /**
     * The environment the launcher's settings give the game, in start()'s order before the user's lines (which come after and win): Game resolution, frame generation,
     * FSR, the frame rate cap, the GPU driver, GPU timing, the button labels, the two Vulkan options and the game language. start() and the readiness check (readinessHold) both take it.
     * Returns the GPU driver's line for the log
     */
    String settingsEnv(String id, List<String> env) {
        // Game resolution: the game's own setting, else the main screen's: the window size the host gives the game (window_fn), or the graphics scale and operation
        // mode that give that size (graphics_scale rows), as its profile says (Profile.resolutionEnv); nothing for a game with neither
        Profile prof = Profile.of(id);
        // Console mode (Prefs.opMode): docked or handheld. A game with graphics_scale rows starts on a row of that mode (Profile.inMode); any other game gets DM_OPMODE, and a
        // Switch 2 game's graphics scale follows the mode
        VersionExtras tuned = prof == null ? null : prof.extras;   // how this exact version of a game without a profile starts, until the player picks
        int opMode = Prefs.opMode(act, id);
        fps60Run = Prefs.start60(act, prof, id);
        boolean inHand = opMode < 0 && tuned != null && (tuned.inHand || fps60Run && tuned.hand60);
        if (inHand) opMode = 0;
        boolean picked = Prefs.picked(act, prof, id), live = picked && prof.resolutionLive();   // a size of the profile's, or of this exact version's that the player picked
        if (picked) env.addAll(prof.resolutionEnv(prof.inMode(Prefs.startWindow(act, id), prof.generated ? -1 : opMode)));   // a Resolution preset's window, else Game resolution's (Prefs.startWindow, ResPresets)
        int size = Profile.autoMode(prof) && !live && !inHand && (opMode >= 0 || tuned == null || tuned.window.isEmpty()) ? Prefs.sizeChoice(act, id) : 2;   // Fast or Sharp: the player's pick, else the game's own (hle_oe.c, oe_auto.h)
        if (size < 2 && (opMode < 0 || !live)) env.add("DM_AUTO_MODE=" + (size == 0 ? "sharp" : size == 1 ? "fast" : "1"));
        else if (!live && opMode >= 0) env.add("DM_OPMODE=" + opMode);
        int hold = Setting.SCENE_HOLD.get(act, id);   // Hold full resolution: the player's On or Off, else automatic where no profile written by hand sets the scene's size (Dynamic resolution's range does, below)
        if (tuned != null && !tuned.sizes.isEmpty()) env.add("DM_AUTO_SIZES=" + tuned.sizes);
        if (tuned != null && !tuned.env.isEmpty()) env.add(tuned.env);
        if (tuned != null && tuned.touch) env.add("DM_START_IN_HAND=1");
        if (hold >= 0 || Profile.autoMode(prof) && !Prefs.drsGame(id)) env.add("DM_SCENE_HOLD=" + (hold < 0 ? "auto" : hold));
        env.add("DM_AUTO_FILE=" + Prefs.autoNote(act, id));
        // Resolution, Upscaling quality and Graphics quality (a render_cfg row: Profile.renderCfg), kept as the setting this run starts with: the loader sizes the render target
        // pool for it, and the in-game panel compares a pick with it (Profile.renderRestartNote)
        if (picked && prof.renderCfg()) { startRender = Prefs.render(act, prof, id); env.addAll(Profile.renderEnv(startRender)); }
        {   // Time of day (the launcher's System › Time of day): the host's DM_TIME, so a game with a day/night cycle can be started at a chosen time
            String tod = Setting.TIME_OF_DAY.get(act);
            if (!tod.isEmpty()) env.add("DM_TIME=" + tod);
        }
        RendererEnv.settings(act, id, env);   // what reaches the shaders and pipelines: the pass before play reads the same
        gpu.frameGeneration(env);
        GameUpscaler.env(act, id, env);   // the Upscaler (Game settings, the in-game panel): the game's own upscaler and the present's scaling
        if (Prefs.drsGame(id)) { int[] drs = Prefs.DRS[Setting.DRS.get(act, id)]; env.add("DM_DRS=" + drs[0] + "," + drs[1]); }   // dynamic resolution range (Prefs.DRS)
        if (Prefs.fpsLocker(act, id)) env.add("DM_FPSLOCKER=1");
        int cap = Prefs.fpsCap(act, id);   // the game's own frame rate cap (its in-game panel, its Game settings), else the main screen's (unset: the profile's fps_target)
        hostPacedRun = Prefs.hostCapped(act, id);
        if (fps60Run) {   // what the profile gives the host for this version: its second main, where it has one, and 60 as the default cap. The cap below comes later and wins
            if (tuned.main60) env.add("DM_PATCH_VARIANT=fps60");
            env.addAll(Arrays.asList(tuned.fps60.split(" ")));
        }
        boolean timing = Prefs.fpsProfile(id);
        measuredRun = !timing && Prefs.measuredCap(act, id) > 0;
        if (timing) {
            env.add("DM_FPS_TARGET=0");
            env.add("DM_FPS_LIMIT=" + Prefs.paceCap(act, id));
            String[] plan = prof != null && prof.generated ? Profile.fpsPlan(id) : null;   // the generic host has no plan compiled in: the repo profile's (its rows name the exact build)
            if (plan != null) { env.add("DM_FPS_PROFILE_CAPS=" + plan[1]); env.add("DM_FPS_PROFILE_PLAN=" + plan[2]); env.add("DM_FPS_PROFILE_MEMORY=" + plan[3]); }
        } else if (measuredRun) {   // 45 or 40 fps in a version that steps its world by the rate it is told: as a paced game
            env.add("DM_PRESENT_INTERVAL=display"); env.add("DM_PRESENT_HZ=" + displayHz()); env.add("DM_FPS_TARGET=0"); env.add("DM_FPS_LIMIT=" + cap); env.add("DM_SEAD_STEP=rate");
        } else if (Prefs.paced(id) || hostPacedRun) {   // speed follows the measured rate: presents on the host's own tick at the display's refresh rate, no interval locking, and a frame limit (Prefs.PACE_CAPS)
            int pace = Prefs.paceCap(act, id);
            env.add("DM_PRESENT_INTERVAL=display"); env.add("DM_PRESENT_HZ=" + displayHz()); env.add("DM_FPS_TARGET=0"); env.add("DM_FPS_LIMIT=" + (pace > 0 ? pace : 60));
            if (!Setting.FULL_SPEED.get(act, id)) env.add("DM_FPS_DECOUPLE=0");   // Full game speed at low frame rates off (the in-game panel changes it live)
        } else if (Prefs.limited(id)) {   // a profile's default frame limit (fps_limit), which the host applies itself: only the player's own choice is passed (60 fps = none: the game's own interval)
            if (Prefs.chosenFpsCap(act, id)) { int pace = Prefs.paceCap(act, id); env.add("DM_FPS_LIMIT=" + Math.max(pace, 0)); }   // the player's or the recommended cap
        } else if (cap >= 0) env.add("DM_FPS_TARGET=" + cap);
        if (Prefs.frameSkip(id) && !Setting.FULL_SPEED.get(act, id)) env.add("DM_FPS_DECOUPLE=0");   // Full game speed at low frame rates off for a frame-skip game (the in-game panel changes it live); its presentation stays the game's interval
        if (Prefs.steps(id) && Setting.HOLD_60.get(act, id)) env.add("DM_FPS_HOLD60=1");   // Hold 60 fps: one step a frame at the cap of 60 (the in-game panel changes it live)
        gpu.acceleratorEnv(env);
        String gpuNote = GpuDriver.env(act, id, env);   // the game's GPU driver, else the main screen's (DM_VK_DRIVER)
        String ts = Setting.GPU_TIMING.get(act, id);   // Game settings › GPU timing; unset: the profile's gpu_timestamps (a DM_NVN_GPU_TS line of env.txt or the game's own lines comes later and wins)
        if (ts != null) env.add("DM_NVN_GPU_TS=" + ts);
        int xb = Setting.XBOX_LABELS.get(act, id);   // Xbox button label swap (Game settings, Settings)
        if (xb > 0) env.add("DM_XBOX_LABELS=1");
        if (xb == 2) env.add("DM_PAD_LABELLED=2");
        Setting.KEEP_GPU_UP.env(act, id, env);   // Game settings › Keep GPU clock up (off: the ADPF reports keep the span only for the ADPF floor)
        Setting.SHADERS_WHILE_PLAYING.env(act, id, env);   // Game settings › Shaders while playing off: no run-time shader layer (the game then needs a library, as before)
        Setting.BACKGROUND_PIPELINES.env(act, id, env);   // Game settings › Background pipelines (an env.txt line of the player's comes later and wins)
        if (ComputeProgress.partsBuilt(act, id, runProfileKey)) env.add("DM_VK_PREWARM_SEED=0");   // nine minutes at Ocarina of Time's first start for less than the parts give (the Thor, 2026-12-22)
        if (Prefs.ramSaver(act, id) || Prefs.ownRamSaver(act, id)) env.add("DM_VK_RAM_SAVER=" + Prefs.ramSaverLevel(act, id));   // Game settings › RAM saver: 1 On (70% of MemTotal for the process, one background compile in play), 2 Strong (also softest textures, fewer pipelines made ahead); env.txt lines win
        // (Game settings › Texture detail is the Advanced rows DM_VK_TEX_SOFT and DM_VK_TEX_SOFT_LEVELS: they come with the Advanced lines; unset, Automatic: full detail until memory runs short)
        String padMap = Setting.BUTTON_MAP.get(act, id);   // Button mapping (Game settings, Settings): wins over the label swap's A/B for the buttons it names
        if (!padMap.isEmpty()) env.add("DM_PAD_MAP=" + padMap);
        Prefs.stickEnv(act, id, env);   // the sticks' dead zone and sensitivity (env.txt lines come later and win)
        env.add("DM_MOTION_SENS=" + Prefs.motionFactor(act, id));   // Game settings › Controls › Motion sensitivity (the phone's gyro, 50 % unless the player chose; env.txt lines come later and win)
        Setting.VIVID.env(act, id, env);
        Setting.STRETCH.env(act, id, env);   // Game settings › Display › Stretch to screen (or the in-game panel's Picture rows)
        String aspect = Setting.ASPECT.get(act, id), variant = aspect == null || Profile.of(id) == null ? null : Profile.of(id).aspectVariant(aspect);
        if (variant != null && ScreenShape.CHOICE.equals(aspect)) {   // Screen shape on a native-aspect variant that follows the shape (game.tsv variant label "screen", loader.c shape_apply): the window's shape, 1:1 to 16:9
            android.graphics.Rect b = act.getWindowManager().getCurrentWindowMetrics().getBounds();
            String shape = ScreenShape.tall(ScreenShape.ratio(b.width(), b.height(), act.orientationFixed()));
            if (shape != null) { env.add("DM_PATCH_VARIANT=" + variant); env.add("DM_VK_PICTURE_ASPECT=" + shape); }
            shapeNote = ("[nxlaunch] aspect ratio: screen shape (native variant " + variant + "), window " + b.width() + "x" + b.height() + (act.orientationFixed() ? " (landscape)" : "") + (shape == null ? ": 16:9 or wider, as shipped" : " -> " + shape));
        } else if (variant != null) {   // Game settings › Aspect ratio: the pack's native-aspect modules (<pack>/<variant>/, loader.c) and the picture shown at that aspect
            env.add("DM_PATCH_VARIANT=" + variant);
            env.add("DM_VK_PICTURE_ASPECT=" + aspect);
        } else if (aspect != null && aspect.matches("[0-9]+:[0-9]+") && Profile.of(id) != null && Arrays.asList(Profile.of(id).shapes().split(",")).contains(aspect)) {   // a shape the host's camera patch follows (game.tsv aspect rows): the picture at that shape, no variant
            env.add("DM_VK_PICTURE_ASPECT=" + aspect);
        } else if (ScreenShape.CHOICE.equals(aspect) && Profile.of(id) != null && !Profile.of(id).shapes().isEmpty()) {   // Screen shape: the window's own shape (ScreenShape), read now, once; a 16:9-ish window passes nothing
            android.graphics.Rect b = act.getWindowManager().getCurrentWindowMetrics().getBounds();
            String shape = ScreenShape.ratio(b.width(), b.height(), act.orientationFixed());
            boolean tallOnly = true;   // a host that follows taller shapes only (every aspect row narrower than 16:9, Pokopia): a wider window keeps 16:9, as a variant's does
            for (String r : Profile.of(id).shapes().split(",")) if (r.trim().matches("[0-9]+:[0-9]+") && ScreenShape.tall(r.trim()) == null) tallOnly = false;   // "screen" (Screen shape only) is not a ratio
            if (tallOnly) shape = ScreenShape.tall(shape);
            if (shape != null) env.add("DM_VK_PICTURE_ASPECT=" + shape);
            shapeNote = ("[nxlaunch] aspect ratio: screen shape, window " + b.width() + "x" + b.height() + (act.orientationFixed() ? " (landscape)" : "") + (shape == null ? ": about 16:9, nothing passed" : " -> " + shape));
        }
        int picSize = Setting.PICTURE_SIZE.get(act, id);   // the in-game panel's Picture size; 100 (the default) is not passed
        if (picSize < PictureFit.SIZE_MAX) env.add("DM_VK_PICTURE_SIZE=" + picSize);
        String vol = AppVolume.envLine(Setting.VOLUME.get(act, id));   // the app's volume (Settings, Game settings, the in-game panel); 100 (full) is not passed
        if (vol != null) env.add(vol);
        String lang = GameLanguage.env(Setting.LANGUAGE.get(act, id), Languages.phoneTag());   // Game settings › Game language: the phone's by default (a DM_LANG line of the user's wins)
        if (lang != null) env.add(lang);
        env.addAll(Users.env(act));   // Settings › Users: the users the game's account calls list and its user selector offers (hle_account.c), and the one it starts with
        String images = UserImages.env(act);
        if (images != null) env.add(images);
        File miiDatabase = MiiStore.database(act.getFilesDir());
        if (miiDatabase.length() > MiiStore.HEADER_SIZE) env.add("DM_MII_DB=" + miiDatabase.getAbsolutePath());
        return gpuNote;
    }
    /** The profile of the build that starts: only it knows what the preparation found, such as OpenGL (Profile.of knows the game alone) */
    Profile played(String id) {
        Profile p = runProfileKey == null ? null : Profile.forBuild(id, runProfileKey);
        return p != null ? p : Profile.of(id);
    }

    public String configureHost(Pack pack) throws IOException {
        runProfileKey = GameHost.configure(pack);
        return runProfileKey;
    }

    // ---- Cheats (Game settings › Cheats, Cheats.java): with the switch on, the pack's profile cheat file and the player's imported ones merged into the game's cheats
    // folder with the toggles as <build>.enabled, passed as DM_CHEATS; the in-game panel lists cheatList. Switch off: nothing passed, nothing listed ----
    private List<Cheats.Entry> cheatList = java.util.Collections.emptyList();
    private String cheatNote;   // the log line of the cheats this run started with (after the start, with the save's)
    /** The cheats this run started with, for the in-game panel's Cheats section: empty while Game settings › Cheats is off (Cheats.panel) */
    public List<Cheats.Entry> cheats() { return cheatList; }

    private void cheatsEnv(String id, Pack pack, File packDir, List<String> env) {
        if (!Setting.CHEATS.get(act, id)) return;
        java.util.Set<String> builds = Cheats.builds16(String.join(" ", pack.builds));
        String build = builds.isEmpty() ? null : builds.iterator().next();
        if (build == null) { unknownNotes.add("[nxlaunch] Cheats: the pack names no main build; this start runs without cheats"); return; }
        File folder = CheatsUi.folder(act, id), shipped = VersionExtras.cheatFile(packDir, build);
        try {
            List<Cheats.Entry> l = Cheats.install(shipped, folder, build, Prefs.cheatsOn(act, id));
            if (l == null) { unknownNotes.add("[nxlaunch] Cheats: no cheat file for build " + build + (shipped == null ? " in the pack (Prepare again brings the game's own) and none imported" : "")); return; }
            env.addAll(Cheats.env(true, true, folder));
            cheatList = Cheats.panel(true, true, l);
            cheatNote = "[nxlaunch] cheats: " + cheatList.size() + " cheats for build " + build + (shipped == null ? " (imported only: the pack has no profile cheat file)" : "") + ", " + Prefs.cheatsOn(act, id).size() + " on";
        } catch (IOException e) { unknownNotes.add("[nxlaunch] Cheats: not set up (" + e.getMessage() + "); this start runs without cheats"); }
    }

    private String steadyBootId() {
        try {
            return new String(Files.readAllBytes(new File("/proc/sys/kernel/random/boot_id").toPath()), StandardCharsets.US_ASCII).trim();
        } catch (IOException e) {
            // Some devices restrict procfs. Android also keeps a boot counter across app restarts.
            int count = android.provider.Settings.Global.getInt(act.getContentResolver(), android.provider.Settings.Global.BOOT_COUNT, -1);
            return count >= 0 ? "count-" + count : "";
        }
    }

    private final List<String> refused = new ArrayList<>();
    private String testSave;   // DM_SAVE from env-<id>.txt in the test app: a test run's own save folder (a copied seed), never the user's

    /** lines without the protected keys; each one refused is noted (refused). allowSave: DM_SAVE may stay (the test app's files, which only adb writes) */
    private List<String> guard(List<String> lines, String from, boolean allowSave) {
        List<String> out = new ArrayList<>();
        for (String kv : lines) {
            String k = kv.substring(0, kv.indexOf('=')).trim();
            if (k.equals("DM_SAVE") && allowSave) { testSave = kv.substring(kv.indexOf('=') + 1).trim(); continue; }   // taken as the save folder (locked, recovered) below
            if (RendererEnv.PROTECTED.contains(k)) { refused.add(k + " (" + from + ")"); continue; }
            out.add(kv);
        }
        return out;
    }

    public static File mkdirs(File d) throws IOException {
        if (!d.isDirectory() && !d.mkdirs()) throw new IOException("cannot create " + d);
        return d;
    }

    /**
     * DM_AOC_DIR/<index> → each DLC's RomFS folder in the game folder, or DM_AOC_DIR/<index>.nup → the .nup (hle_fs.c aoc_dir; Pack.aocLinks), as symbolic links in
     * app storage. A .nup used where it is (nupFd ≥ 0): the link's target is fd:<n>/<name>, which the host reads with readlink (nothing is at that path).
     * A link that cannot be made, or a pack.tsv aoc row whose DLC the game's folder or .nup has not got (Pack.aocLinks skipped), is a [RED] line in the run's
     * log (aocProblems): the game runs without that DLC
     */
    private File aocLinks(File dir, File game, Pack pack, int nupFd) {
        List<String> skipped = new ArrayList<>();
        Map<String, String> links = pack.aocLinks(game, skipped);
        for (String p : skipped) aocProblems.add("[RED] [nxlaunch] DLC: " + p);
        for (String p : Pack.makeAocLinks(dir, links, t -> nupFd >= 0 ? PickedPath.forHost(t, game, nupFd) : t, (target, path) -> {
            try { Os.symlink(target, path); } catch (ErrnoException e) { throw new IOException(android.system.OsConstants.errnoName(e.errno) + " (" + e.getMessage() + ")"); }
        })) aocProblems.add("[RED] [nxlaunch] DLC: " + p);
        aocLine = "[nxlaunch] DLC: " + links.size() + " link" + (links.size() == 1 ? "" : "s") + " in DM_AOC_DIR " + dir + (links.isEmpty() ? "" : " " + links.keySet());
        return dir;
    }
    private final List<String> aocProblems = new ArrayList<>();
    private String aocLine;

    // A file `adb shell` writes here belongs to the shell user with mode 0660 and group ext_data_rw, which the app is not in: it exists but cannot be read
    // (TESTING.md, Diagnostic switches: chmod 666 after writing it). The run goes on without the switches and the log says why
    private String envProblem;
    private List<String> userEnv(File f) {
        if (!f.exists()) return new ArrayList<>();
        try {
            return RendererEnv.envLines(new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8));
        } catch (IOException | SecurityException e) {
            envProblem = f + " exists but cannot be read (" + e + "): no switches from it this run; after writing it with adb, chmod 666 it";
            return new ArrayList<>();
        }
    }

    /** A numeric switch's value as the host reads it: a number other than 0 is on */
    static boolean envOn(String v) { return envNum(v) != 0; }
    static double envNum(String v) { try { return Double.parseDouble(v.trim()); } catch (NumberFormatException e) { return 0; } }

    /** The run's DM_VK_STRETCH (Game settings › Display, the in-game panel) and DM_VK_PICTURE_SIZE, as the host has them now, for a screen that attaches to the running game */
    private static boolean runStretch;
    private static int runPictureSize = PictureFit.SIZE_MAX;
    /** The run's live control file (DM_CTL), null when an env line turned it off: the in-game panel's changes then apply at the next start */
    private static String runCtl;

    /** Whether the running game takes live switches (DM_CTL): the in-game panel says "applies at the next start" otherwise */
    public boolean live() { return runCtl != null; }
    public boolean runStretch() { return runStretch; }
    public int runPictureSize() { return runPictureSize; }

    /**
     * The in-game panel's Picture rows: Fit / Stretch and the picture size, kept for this game's next start and sent to the running game as live control lines
     * (DM_CTL, read within 100 ms and applied at the next present: vka_present.c), while the touch mapping takes the same rectangle at once (PictureFit.rect).
     * Without a live control file only the next start changes.
     */
    public void picture(TouchControls controls, boolean stretch, int sizePct) {
        String id = act.titleId();
        int sz = PictureFit.size(sizePct);
        Setting.STRETCH.set(act, id, stretch);
        Setting.PICTURE_SIZE.set(act, id, sz);
        if (!act.live()) return;
        try (java.io.FileWriter w = new java.io.FileWriter(runCtl, true)) {
            w.write("env DM_VK_STRETCH=" + (stretch ? 1 : 0) + "\nenv DM_VK_PICTURE_SIZE=" + sz + "\n");
        } catch (IOException e) { Native.note("[RED] picture: the setting could not be sent to the game (" + e.getMessage() + "); it applies at the next start"); return; }
        if (stretch != runStretch || sz != runPictureSize) Native.note("picture: " + (stretch ? "stretched" : "fitted") + " at " + sz + " % (the in-game panel)");
        runStretch = stretch; runPictureSize = sz;
        controls.setPicture(stretch, sz);
    }

    public final class Launch {
        private final String id;
        private final File game, packDir, files;
        private final Pack pack;
        private final boolean nxOnly;
        private final int nupFd;
        private List<String> user;
        private List<String> env;
        private File root, aoc;
        private String gpuNote, sceneNote, resNote, runSoft, testCrash;
        private int runSaver, runDetail;

        public Launch(String id, File game, File packDir, File files, Pack pack, boolean nxOnly, int nupFd) {
            this.id = id;
            this.game = game;
            this.packDir = packDir;
            this.files = files;
            this.pack = pack;
            this.nxOnly = nxOnly;
            this.nupFd = nupFd;
        }

        public String readOverrides() {
            // The user's lines, read first: the paths the launcher sets cannot be changed by them (guard), but the test app's env-<id>.txt may name a test save folder (one game's file only: a global DM_SAVE would point every game at one save)
            user = new ArrayList<>(guard(AdvancedSettings.lines(act, id, RendererEnv.PROTECTED), "Advanced", false));   // Settings > Advanced and the game's Advanced switches: before env.txt, so its lines and the game's own win
            List<String> envTxt = guard(userEnv(new File(files, "env.txt")), "env.txt", false);
            user.addAll(envTxt);   // diagnostic switches (every game: never DM_SAVE) (DM_SVC=1, DM_FS=1, ...), as the iPhone's Documents/env.txt
            user.addAll(guard(LinkPlay.env(act, id), "Link Play", false));   // Game settings › Link Play (before the typed lines, which win)
            List<String> extra = guard(RendererEnv.envLines(Setting.EXTRA_LINES.get(act, id)), "the game's settings", false);
            user.addAll(extra);   // the game's own lines (its Game settings): after env.txt, so they win for this game
            List<String[]> fromFiles = new ArrayList<>();   // for the log's [adv] lines
            for (String l : envTxt) fromFiles.add(new String[] {l, "env.txt"});
            for (String l : extra) fromFiles.add(new String[] {l, Tx.s(R.string.game_extra_environment)});
            advNotes = AdvancedSettings.notes(act, id, RendererEnv.PROTECTED, fromFiles);
            user.addAll(guard(userEnv(new File(files, "env-" + id + ".txt")), "env-" + id + ".txt", App.testApp()));   // and env-<title ID>.txt (adb), the same for one game
            return testSave;
        }

        public void folders() throws IOException {
            root = mkdirs(new File(files, "root"));
            // The DLC links live in internal app storage: the external files folder is shared storage (FUSE), which refuses symbolic links (errno not yet confirmed on a phone; a refused link is now a [RED] line), so
            // every link failed there and no game saw its DLC (docs/reference/packing.md "DLC links in shared storage"). Their targets stay where they are
            aoc = aocLinks(mkdirs(new File(act.getFilesDir(), "aoc/" + id)), game, pack, nupFd);
            Pack.removeDir(new File(files, "aoc/" + id));   // the folder earlier builds used (empty, or links on a device that took them)
        }

        public void configure(File save, File temp, String romfs, boolean nx) throws IOException {
            env = new ArrayList<>(List.of(
                    "DM_ROMFS=" + romfs, "DM_SAVE=" + save, "DM_TEMP=" + temp, "DM_ROOT=" + root, "DM_AOC_DIR=" + aoc,
                    "HOME=" + files, "TMPDIR=" + act.getCacheDir(), "DM_BUILD_COMMIT=" + BuildConfig.NX_COMMIT,
                    "DM_CTL=" + new File(files, "ctl.txt"), "NX_EXIT_RECORD=" + ExitWatch.record(act)));   // live control lines (platform/android/TESTING.md "Live control", platform/android/tools/nxctl.sh); DM_CTL= in env.txt turns it off
            DumpLayout.Split pair = nxOnly || nx ? null : DumpLayout.Split.from(game);
            if (pair != null) env.add("DM_SPLIT_VOLUME=" + pair.first.getPath());
            env.add("DM_VK_IMPORT_PROGRESS=" + ComputeProgress.file(act, temp, id));   // the import's compute record: the boot hold makes the library's compute pipelines while it is not complete (vka_pso.c hold_compute)
            if (LayerDir.inPack(PrepareOverlay.layerRoot, temp)) env.add("DM_VK_LAYER_DIR=" + PrepareOverlay.layerRoot);
            if (!BuildConfig.NX_MESA_GL.isEmpty()) env.add("DM_GL_LIB=" + MesaGl.lib(act));
            PrepareOverlay.seed(nxOnly, game, pack);
            env.add(0, "NX_BUILD_TAG=" + Prefs.buildTag(act) + " \u00b7 signer " + Prefs.signerId(act));   // nxlaunch.c writes it as the log's first line; the signer says which key signed the APK (Signer)
            // a game of several programs: each program index's RomFS for the indexed MountRom (hle_fs.c DM_ROMFS_PROGRAM_<i>; 0 is the game's, an Edition's "conorig")
            for (Map.Entry<Integer, String> e : pack.romfsProgramPaths(game).entrySet())
                env.add("DM_ROMFS_PROGRAM_" + e.getKey() + "=" + (nupFd >= 0 ? PickedPath.forHost(e.getValue(), game, nupFd) : e.getValue()));
            if (act.getIntent().hasExtra(Programs.PREVIOUS)) {   // another program of the game started this one (ProgramLaunch)
                env.add("DM_PREV_PROGRAM=" + act.getIntent().getIntExtra(Programs.PREVIOUS, 0));
                env.add("DM_LAUNCH_PARAM=" + act.getIntent().getStringExtra(Programs.PARAM));
                env.add("DM_OPEN_USERS=" + act.getIntent().getStringExtra(Programs.USERS));
            }
            fonts();
            gpuNote = settingsEnv(id, env);
            String languages = DumpLayout.languages(game);   // the host gives the game only a language it has, as a console does (hle_oe.c dm_lang_limit)
            if (languages != null) env.add("DM_LANGS=" + languages);
            String shown = DumpLayout.displayVersion(game, pack.program, BuildCheck.parse(pack.version));   // what GetDisplayVersion answers when the pack does not know it (hle_sdk16.c)
            if (shown != null) env.add("DM_DISPLAY_VERSION=" + shown);
            env.addAll(DumpLayout.npdmEnv(game, pack.program, BuildCheck.parse(pack.version)));   // its cores and thread priorities
            String sizes = DumpLayout.sizesEnv(game, pack.program, BuildCheck.parse(pack.version));
            if (sizes != null) env.add(sizes);
            cheatsEnv(id, pack, packDir, env);
            scene();
        }

        private void fonts() {
            try (java.io.InputStream fin = act.getAssets().open(GameFonts.ASSET)) {   // the shared-font stand-in (third_party/fonts): the host serves it instead of the phone's own fonts; a DM_FONT_DIR line of the user's comes later and wins
                File fontDir = new File(act.getFilesDir(), "fonts");
                GameFonts.place(fontDir, GameFonts.STANDARD, Streams.readAll(fin));
                env.add(GameFonts.envLine(fontDir));
            } catch (IOException e) { unknownNotes.add("[nxlaunch] the shared font stand-in is not placed (" + e.getMessage() + "): the host uses the phone's own fonts"); }
            try (java.io.InputStream fin = act.getAssets().open(GameFonts.EXT_ASSET)) {   // the button icons in game text (shared-font type 5: hle_sdk16.c), in the same folder; without it they draw as '?'
                GameFonts.place(new File(act.getFilesDir(), "fonts"), GameFonts.EXT, Streams.readAll(fin));
            } catch (java.io.FileNotFoundException e) {   // an APK built without fontTools: the host's [YELLOW] line says so
            } catch (IOException e) { unknownNotes.add("[nxlaunch] the button-icon font is not placed (" + e.getMessage() + "): button icons in game text draw as '?'"); }
        }

        private void scene() {
            // The 3D scene (Game settings › Resolution, ResPresets; Advanced › 3D scene, SceneRes): the chosen RomFS overlay in the pack, made by the pack step from the player's files,
            // or the chosen game arguments (scene_arg); a DM_ROMFS_OVERLAY or DM_GAME_ARGS_ADD line of the user's comes later and wins
            Profile sceneProf = Profile.of(id);
            List<SceneRes.Preset> scenes = SceneRes.presets(sceneProf);
            List<ResPresets.Preset> resPresets = ResPresets.presets(sceneProf);
            sceneNote = null;
            String sceneName = Prefs.startScene(act, id);
            ResPresets.Preset rp = ResPresets.of(resPresets, sceneName);
            if (rp != null) {   // a preset with a scene of its own: its overlay is named by its id
                File ov = SceneRes.overlay(pack.scenes, packDir, rp.id);
                if (ov != null) env.add(SceneRes.envLine(ov));
                sceneNote = SceneRes.note(rp.id, rp.label + " \u00b7 " + rp.detail(), ov);
            } else if (!scenes.isEmpty()) {   // an overlay (scene_scale), or game arguments the engine takes (scene_arg: DM_GAME_ARGS_ADD, nothing in the pack)
                File ov = SceneRes.overlay(scenes, pack.scenes, packDir, sceneName);
                if (ov != null) env.add(SceneRes.envLine(ov));
                String argLine = SceneRes.argLine(scenes, sceneName);
                if (argLine != null) env.add(argLine);
                sceneNote = SceneRes.note(scenes, sceneName, ov);
            }
            Mods.addTo(env, ModsUi.overlay(act, id));   // the player's mods (Game settings › Mods), after the Resolution choice's overlay; a DM_ROMFS_OVERLAY line of the user's comes later and wins
            resNote = resPresets.isEmpty() ? null   // the choice in force, for the log: which preset (or Advanced), and the window and scene it gave
                    : "[nxlaunch] resolution " + Prefs.resolutionChoice(act, id) + (Setting.RES_PRESET.get(act, id).isEmpty() ? " (nothing chosen: the earlier settings' match or the default)" : "")
                    + ": window " + Prefs.startWindow(act, id) + ", scene " + (sceneName.isEmpty() ? "the game's own palette" : sceneName);
        }

        public void applyOverrides() {
            // DM_TEST_CRASH (a test crash, ExitWatch): the test app only
            if (!App.testApp() && user.removeIf(kv -> kv.startsWith("DM_TEST_CRASH="))) unknownNotes.add("[nxlaunch] DM_TEST_CRASH not taken: the test app only");
            if (Prefs.takeGpuLost(act, id)) env.add("DM_VK_CRUMBS=2");   // the graphics chip stopped in the last run. Below, the same for good: Debug logs and the player's own lines win
            if (Setting.GPU_DIAGNOSTICS.get(act, id)) {
                env.add("DM_VK_CRUMBS=2");
                if (ThorProfile.OOT.equals(id)) env.add("DM_VK_GRID_TRACE=2");
                if (!Setting.DEBUG_LOGS.get(act) && user.stream().noneMatch(kv -> kv.startsWith("DM_LOG=")))
                    env.add("DM_LOG=perf,draw,sync,shader,tex,present");
            }
            if (Setting.DEBUG_LOGS.get(act)) env.add("DM_LOG=all");   // Debug logs (Settings); a DM_LOG line of the player's (user, next) wins: the last line wins
            if (gpu.olderLib != null) env.add("DM_VK_SHLIB=" + gpu.olderLib.getPath());
            env.addAll(user);
            if (gpu.verifyScan != null && ShaderLibs.layerCovers(id, String.join("\n", user)))
                env.add("DM_VK_VERIFY_SCAN=" + gpu.verifyScan);
            GpuDriver.applyChecked(id, env);
            GpuDriver.queryWaitEnv(act, id, env);
            env.add("NX_STEADY_DIR=" + act.getNoBackupFilesDir().getAbsolutePath());
            env.add("NX_BOOT_ID=" + steadyBootId());
            for (String k : Readiness.unknownSwitches(user, KNOWN_SWITCHES)) unknownNotes.add(Readiness.unknownLine(k, switchFrom(k, files, id), KNOWN_SWITCHES));
            readBack();
        }

        private float picAspect = 16f / 9f;

        private void readBack() {
            boolean stretch = false;
            testCrash = null;
            int picSize = PictureFit.SIZE_MAX;
            String ctl = null;
            runSaver = 0;
            runSoft = null;
            String runLevels = null;
            PrepareOverlay.driver(null);
            for (String kv : env) {   // the last line wins, as for the host
                if (kv.startsWith("DM_VK_RAM_SAVER=")) runSaver = Prefs.textureNumber(kv.substring("DM_VK_RAM_SAVER=".length()));
                if (kv.startsWith("DM_VK_TEX_SOFT=")) runSoft = kv.substring("DM_VK_TEX_SOFT=".length()).trim();
                if (kv.startsWith("DM_VK_TEX_SOFT_LEVELS=")) runLevels = kv.substring("DM_VK_TEX_SOFT_LEVELS=".length()).trim();
                if (kv.startsWith("DM_VK_DRIVER=")) PrepareOverlay.driver(kv);
                if (kv.startsWith("DM_OVERLAY=")) PrepareOverlay.override(!kv.substring(11).trim().equals("0"));
                if (kv.startsWith("DM_LOG=")) Logs.set(kv.substring(7).trim());   // the launcher's info lines follow the host's log groups (Logs.java)
                if (kv.startsWith("DM_VK_STRETCH=")) stretch = envOn(kv.substring(14));
                if (kv.startsWith("DM_VK_PICTURE_SIZE=")) picSize = PictureFit.size((int) envNum(kv.substring(19)));
                if (kv.startsWith("DM_VK_PICTURE_ASPECT=")) {   // w:h, as the present reads it
                    String[] wh = kv.substring(21).trim().split(":");
                    try { if (wh.length == 2 && Integer.parseInt(wh[0]) > 0 && Integer.parseInt(wh[1]) > 0) picAspect = Integer.parseInt(wh[0]) / (float) Integer.parseInt(wh[1]); } catch (NumberFormatException e) { /* the present ignores it too */ }
                }
                if (kv.startsWith("DM_CTL=")) ctl = kv.substring(7).trim();
                if (kv.startsWith("DM_TEST_CRASH=")) testCrash = kv.substring(14).trim();
            }
            runDetail = Prefs.texDetail(id, runSaver, runSoft, runLevels);
            if (runDetail > 0) ExitWatch.softTextures();
            runCtl = ctl == null || ctl.isEmpty() ? null : ctl;
            runStretch = stretch;
            runPictureSize = picSize;
        }

        public void showPicture(TouchControls controls) {
            controls.setAspect(picAspect);
            controls.setPicture(runStretch, runPictureSize);
        }

        public void tagRun() {
            // Write the run identity before the game thread starts, including when it crashes during startup.
            String format = nxOnly ? "nx" : Nup.isNup(game) ? "package" : "folder";
            env.add("NX_RUN_TAG=" + Reports.launch(pack, format, runProfileKey != null) + " texture=" + runDetail
                    + " cheats=" + (cheatList.isEmpty() ? 0 : Prefs.cheatsOn(act, id).size()) + ReportEvidence.options(env));
        }

        public String[] lines() { return env.toArray(new String[0]); }

        public void log(String name, String romfs, File save, SaveChoice saves, ReadinessHold readiness, Handler ui) {
            if ("java".equals(testCrash)) { Native.note("[RED] DM_TEST_CRASH=java: an exception on the main thread in 10 s"); ExitWatch.testCrash(ui); }   // =native: nxlaunch.c
            readiness.note();
            Native.note("[nxlaunch] game: " + game + (nupFd >= 0 ? " (.nup used where it is, descriptor " + nupFd + ")" : Nup.isNup(game) ? " (.nup)" : " (folder)") + ", DM_ROMFS " + romfs
                    + ", pack " + packDir);
            saves.note(save);
            if (cheatNote != null) Native.note(cheatNote);
            Native.note("nxnative " + BuildConfig.VERSION_NAME + " (" + BuildConfig.NX_COMMIT + ")" + BuildKind.logNote(Prefs.buildKind()) + "; " + (runProfileKey == null ? "the game's own profile; " : "") + name + " " + id + " version " + pack.version);
            Native.note("device " + Build.MANUFACTURER + " " + Build.MODEL + ", Android " + Build.VERSION.RELEASE + " (SDK " + Build.VERSION.SDK_INT + "), " + Build.SUPPORTED_ABIS[0]
                    + "; game " + game + "; pack " + packDir);
            if (envProblem != null) Native.note("[RED] env.txt: " + envProblem);
            if (aocLine != null) Native.note(aocLine);
            for (String n : aocProblems) Native.note(n);
            readiness.noteEnvironment();
            for (String n : unknownNotes) Native.note(n);
            if (!unknownNotes.isEmpty()) act.showStartupWarning(unknownNotes.get(0));
            if (!refused.isEmpty()) {
                String msg = "not taken: " + String.join(", ", refused) + ": the launcher sets the game's paths (DM_SAVE, DM_ROMFS, DM_TEMP, DM_ROOT, DM_AOC_DIR, DM_VK_LAYER_DIR, HOME)"
                        + (App.testApp() ? "; DM_SAVE is taken from env-<title ID>.txt only" : "");
                Native.note("[RED] env: " + msg);
                act.showStartupWarning(Tx.s(R.string.game_environment_lines, msg));
            }
            if (testSave != null) Native.note("[nxlaunch] test app: DM_SAVE from env-" + id + ".txt: " + testSave);
            gpu.note();
            Native.note("frame generation: " + (Setting.FRAME_GENERATION.get(act) ? "on" : "off") + "; " + Lsfg.note);
            Native.note(ReportEvidence.textureDetail(runDetail, runSoft, runSaver));
            Native.note(gpuNote + " (checked at startup, the host's [vk] driver line says which ran)");
            Native.note(Recommend.logLine(Prefs.recStates(act, id)));   // each recommended setting with its value and source (yours / recommended / default); env.txt lines come later and win
            if (resNote != null) Native.note(resNote);
            if (shapeNote != null) Native.note(shapeNote);
            for (String n : advNotes) Native.note(n);
            if (sceneNote != null) Native.note(sceneNote);
        }
    }
}
