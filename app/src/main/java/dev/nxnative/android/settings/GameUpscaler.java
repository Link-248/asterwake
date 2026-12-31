package dev.nxnative.android.settings;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.ui.StepSlider;

import android.content.Context;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.TextView;

import java.io.File;
import java.io.FileWriter;
import java.io.IOException;
import java.util.List;

/**
 * The Upscaler: what runs in place of a game's own neural upscaler, and how the window is scaled to the screen (Nintendo's NDSR, emulated and slow on phones: DM_VK_NDSR, DM_VK_NDSR_SHARP in runtime/vulkan/vka_draw.c), per game:
 * a nearest-neighbour or bilinear stretch, FSR 1 (the default, with RCAS at AMD's default sharpness), Qualcomm's Snapdragon Game Super Resolution 1 (one pass, its own sharpening), or the game's network itself ("Native"). Set in Game settings and live in the in-game panel, sent to the
 * running game as lines of its live control file (DM_CTL) as the in-game panel's other live settings do. For a game whose DLSS runs on the host's GSR2 stand-in (Prefs.dlssGame),
 * the Upscaler row offers the stand-in's modes instead (dlss_mode: DM_VK_DLSS), with its Motion clarity and Temporal sharpness sliders (DlssTune, StepSlider; DM_VK_GSR2_CLARITY,
 * DM_VK_DLSS_SHARP); the stored ndsr_choice2 then drives the present's scaling alone, without DM_VK_NDSR (DlssTune's rule)
 */
public final class GameUpscaler {
    private GameUpscaler() {}

    /** The choices in the order shown, and each one's DM_VK_NDSR value (3 nearest-neighbour blit, 1 bilinear blit, 2 FSR 1, 0 the game's network, 4 Qualcomm's SGSR 1).
     *  New choices go at the end: the stored choice is an index into this list */
    static final String[] MODES = {"Nearest neighbor (fastest, blocky)", "Bilinear (fastest, softest)", "FSR 1 (sharp, fast; too bright on Qualcomm's driver in some games)", "Native (sharpest, slowest)", "SGSR 1 (sharp, fast, one pass)"};
    static final int[] NDSR = {3, 1, 2, 0, 4, 5};   // 5: AMD FSR 4.1.2 Lite INT8 on the Hexagon NPU (the GPU until its graph is compiled)
    static final int COUNT = BuildConfig.NX_FSR4 ? NDSR.length : MODES.length;
    static final int MODE_DEFAULT = 4;   // SGSR 1 (FSR 1 is too bright on Qualcomm's driver in Ocarina of Time: open, docs/reference/shaders.md)
    public static final int MODE_FSR = 2, MODE_NATIVE = 3, MODE_FSR4 = 5;
    /** RCAS sharpness in stops (0 the strongest, each stop halves it); below 0: no RCAS */
    public static final float[] SHARPS = {-1f, 1f, 0.5f, 0.25f, 0f};
    static final String[] SHARP_NAMES = {"Off", "Softer", "Soft", "Default", "Max"};

    /** The choice's index in MODES (stored as ndsr_choice2: the earlier key's indices meant another order): the main screen's default, then each game's own */
    public static int mode(Context c) { return Setting.UPSCALER.get(c); }
    /** The game's own choice, else the recommended one (Prefs.recommended), else the main screen's */
    public static int mode(Context c, String titleId) {
        int r = Prefs.dlssGame(titleId) ? -1 : Recommend.index(Recommend.UPSCALERS, Prefs.rec(c, titleId, Recommend.UPSCALER)), d = r >= 0 ? r : mode(c);
        Integer m = Setting.UPSCALER.chosen(c, titleId);
        return m != null ? m : d;
    }
    public static void mode(Context c, String titleId, Integer m) {
        Setting.UPSCALER.set(c, titleId, m);
        if (!liteNextStart(c) || !fsr4(c, titleId)) push(c, titleId);
    }
    public static void sharp(Context c, String titleId, Float s) {
        Setting.SHARPNESS.set(c, titleId, s);
        push(c, titleId);
    }
    public static String sharpName(float s) { for (int i = 0; i < SHARPS.length; i++) if (SHARPS[i] == s) return Tx.arr(R.array.arr_fsr_sharp)[i]; return Tx.arr(R.array.arr_fsr_sharp)[0]; }
    public static String sharpName(Context c, String titleId) { return sharpName(Setting.SHARPNESS.get(c, titleId)); }
    public static int sharpIndex(float s) { for (int i = 0; i < SHARPS.length; i++) if (SHARPS[i] == s) return i; return 0; }

    // A game whose DLSS runs on the host's GSR2 stand-in (Prefs.dlssGame): Motion clarity and Temporal sharpness (DlssTune), each game's own or the default, sent live like the rest
    public static void clarity(Context c, String titleId, Integer v) {
        Setting.MOTION_CLARITY.set(c, titleId, v);
        push(c, titleId);
    }
    public static void dlssSharp(Context c, String titleId, Integer v) {
        Setting.DLSS_SHARPNESS.set(c, titleId, v);
        push(c, titleId);
    }

    // A game on the DLSS stand-in: its Upscaler row is the stand-in's mode (Tx.arr(R.array.arr_dlss_modes)), stored per game only (no main-screen default: no other game has the stand-in)
    public static int dlssMode(Context c, String titleId) {   // the game's own, else the recommended one (Prefs.recommended), else the stand-in's default
        int r = Recommend.index(Recommend.DLSS_MODES, Prefs.rec(c, titleId, Recommend.UPSCALER)), d = r >= 0 ? r : DlssTune.MODE_DEFAULT;
        Integer v = Setting.DLSS_MODE.chosen(c, titleId);
        return DlssTune.clamp(v == null ? d : v, Tx.arr(R.array.arr_dlss_modes).length, d);
    }
    public static void dlssMode(Context c, String titleId, Integer v) {
        Setting.DLSS_MODE.set(c, titleId, v);
        if (!liteNextStart(c) || !fsr4(c, titleId)) push(c, titleId);
    }

    // Screen scaling, the present's scaling of the window to the screen (DlssTune.SCREEN_NAMES, DM_VK_PRESENT_SCALE), stored per game only;
    // unset, it follows the stored Upscaler choice (DlssTune.screenOf: SGSR 1 for the default SGSR 1, else as before, with no line of its own)
    /** The screen of a running game (GameActivity): whether its start made FSR 4 Lite ready */
    public interface Running { boolean liteReady(); }

    private static int activeMode;
    private static int liveMode(Context c, String id) {
        int requested = mode(c, id);
        return c instanceof Running && requested == MODE_FSR4 && liteNextStart(c) ? activeMode : requested;
    }
    public static int screen(Context c, String titleId) { return DlssTune.screen(Setting.SCREEN_SCALING.chosen(c, titleId), liveMode(c, titleId)); }
    /** Native and Lite map to a different scaler, and a DLSS game chooses its first stage separately. */
    public static String screenDefaultLabel(Context c, String titleId) {
        int mode = liveMode(c, titleId);
        if (!Prefs.dlssGame(titleId) && mode != MODE_NATIVE && mode != MODE_FSR4) return Tx.s(R.string.game_same_as_game);
        return Tx.s(R.string.game_default_value, Tx.arr(R.array.arr_screen_scale)[DlssTune.screenOf(mode)]);
    }
    public static void screen(Context c, String titleId, Integer v) {
        Setting.SCREEN_SCALING.set(c, titleId, v);
        push(c, titleId);
    }

    /** Launch and live control use the same two stages. Without a screen override the original choice drives both. */
    static List<String> lines(Context c, String titleId) {
        int m = mode(c, titleId); float s = Setting.SHARPNESS.get(c, titleId);
        if (Prefs.dlssGame(titleId)) return DlssTune.lines(dlssMode(c, titleId), Setting.MOTION_CLARITY.get(c, titleId), Setting.DLSS_SHARPNESS.get(c, titleId), m, s, Setting.SCREEN_SCALING.chosen(c, titleId));
        List<String> lines = new java.util.ArrayList<>();
        lines.add("DM_VK_NDSR=" + NDSR[m]);
        lines.add("DM_VK_NDSR_SHARP=" + s);
        lines.addAll(DlssTune.screenLines(DlssTune.screen(Setting.SCREEN_SCALING.chosen(c, titleId), m), s));
        return lines;
    }
    public static void env(Context c, String titleId, List<String> env) {
        activeMode = mode(c, titleId);
        env.addAll(lines(c, titleId));
    }

    private static boolean liteNextStart(Context c) {
        return !(c instanceof Running game) || !game.liteReady();
    }

    private static String modeLabel(Context c, String name, boolean lite) {
        return lite && liteNextStart(c) ? name + " · " + Tx.s(R.string.game_next_start) : name;
    }

    private static void push(Context c, String titleId) {
        boolean deferred = liteNextStart(c) && fsr4(c, titleId);
        if (deferred && !(c instanceof Running)) return;
        File ext = c.getExternalFilesDir(null);   // GameActivity's DM_CTL: <app files>/ctl.txt (only the running game reads it)
        if (ext == null) return;
        try (FileWriter w = new FileWriter(new File(ext, "ctl.txt"), true)) {
            // A launch without Lite has no usable processor configuration. Never feed mode 5
            // to its one-shot initializer. Independent screen scaling still works.
            List<String> ls;
            if (deferred)
                ls = DlssTune.screenLines(screen(c, titleId), Setting.SHARPNESS.get(c, titleId));
            else ls = Prefs.dlssGame(titleId) ? DlssTune.ctlLines(dlssMode(c, titleId), Setting.MOTION_CLARITY.get(c, titleId), Setting.DLSS_SHARPNESS.get(c, titleId), mode(c, titleId), Setting.SHARPNESS.get(c, titleId), Setting.SCREEN_SCALING.chosen(c, titleId)) : lines(c, titleId);
            StringBuilder b = new StringBuilder(); for (String l : ls) b.append("env ").append(l).append('\n');
            w.write(b.toString());
            if (!deferred) activeMode = mode(c, titleId);
        } catch (IOException e) { Native.note("[RED] game upscaler: the setting could not be sent to the game (" + e.getMessage() + "); it applies at the next start"); }
    }

    /**
     * Whether the in-game panel shows the rows: only for a game whose neural upscaler network the host can replace (it says so once the network has run: Native.ndsrStatus),
     * remembered per game (ndsr_seen) so that the rows are there from the next start's first screens on, before the network's first frame. A host that cannot say: always
     */
    public static boolean shown(Context c, String titleId) {
        int st = Native.ndsrStatus();
        String k = Prefs.gameKey("ndsr_seen", titleId);
        if (st > 0 && !Prefs.of(c).getBoolean(k, false)) Prefs.of(c).edit().putBoolean(k, true).apply();
        if (st == 2) Profile.dlssSeen(titleId);   // the game's own DLSS ran: its modes and sliders from now on, as with a profile that says so
        return st != 0 || Prefs.of(c).getBoolean(k, false);
    }

    /** The in-game panel's rows: the upscaler, and FSR's sharpness while FSR 1 is the choice; applied live when prepared (the same per-game choice as Game settings › Upscaler). A game on the DLSS stand-in gets dlssRows instead */
    public static void rows(Context c, String titleId, LinearLayout box, java.util.function.IntConsumer refresh) {
        if (Prefs.dlssGame(titleId)) { dlssRows(c, titleId, box); return; }
        TextView head = new TextView(c);
        head.setText(Tx.s(R.string.common_upscaler));
        head.setPadding(0, 24, 0, 0);
        head.setAccessibilityHeading(true);
        box.addView(head);
        RadioGroup g = new RadioGroup(c);
        for (int i = 0; i < (BuildConfig.NX_FSR4 ? NDSR.length : MODES.length); i++) { RadioButton b = new RadioButton(c); b.setText(modeLabel(c, Tx.arr(R.array.arr_upscaler_modes)[i], i == MODE_FSR4)); b.setId(3100 + i); g.addView(b); if (i == mode(c, titleId)) b.setChecked(true); }
        box.addView(g);
        g.setOnCheckedChangeListener((gr, id) -> { mode(c, titleId, id - 3100); refresh.accept(id); });
    }

    /** Offer the final window scaler independently, including a way to resume following the original choice. */
    public static void screenRows(Context c, String titleId, LinearLayout box, boolean gameScaler) {
        TextView head = new TextView(c);
        head.setText(Tx.s(R.string.common_screen_scaling));
        head.setPadding(0, 24, 0, 0);
        head.setAccessibilityHeading(true);
        box.addView(head);
        RadioGroup g = new RadioGroup(c);
        String[] names = Tx.arr(R.array.arr_screen_scale);
        for (int i = -1; i < DlssTune.SCREEN_NAMES.length; i++) {
            RadioButton b = new RadioButton(c);
            b.setText(i < 0 ? screenDefaultLabel(c, titleId) : names[i]);
            b.setId(3400 + i);
            g.addView(b);
        }
        Integer choice = Setting.SCREEN_SCALING.chosen(c, titleId);
        g.check(DlssTune.screenValid(choice) ? 3400 + choice : 3399);
        box.addView(g);
        boolean gameFsr = gameScaler && !Prefs.dlssGame(titleId) && liveMode(c, titleId) == MODE_FSR;
        TextView l = new TextView(c);
        l.setText(Tx.s(gameFsr ? R.string.common_fsr_sharpness : R.string.common_screen_sharpness));
        box.addView(l);
        RadioGroup s = new RadioGroup(c);
        s.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < SHARPS.length; i++) { RadioButton b = new RadioButton(c); b.setText(Tx.arr(R.array.arr_fsr_sharp)[i]); b.setId(3500 + i); s.addView(b); if (SHARPS[i] == Setting.SHARPNESS.get(c, titleId)) b.setChecked(true); }
        s.setOnCheckedChangeListener((gr, id) -> sharp(c, titleId, SHARPS[id - 3500]));
        box.addView(s);
        Runnable shown = () -> { int v = gameFsr || DlssTune.showsScreenSharp(screen(c, titleId)) ? android.view.View.VISIBLE : android.view.View.GONE; l.setVisibility(v); s.setVisibility(v); };
        shown.run();
        g.setOnCheckedChangeListener((gr, id) -> { screen(c, titleId, id == 3399 ? null : id - 3400); shown.run(); });
    }

    /** A game on the DLSS stand-in: "Upscaler" (the stand-in's mode) with Motion clarity and Temporal sharpness under GSR 2, the sharpness alone ("FSR sharpness") under FSR 1. Each applied at once */
    private static void dlssRows(Context c, String titleId, LinearLayout box) {
        TextView head = new TextView(c);
        head.setText(Tx.s(R.string.common_game_upscaler));   // the game's own upscaler (its DLSS, the stand-in); Screen scaling follows right under it
        head.setPadding(0, 24, 0, 0);
        head.setAccessibilityHeading(true);
        box.addView(head);
        RadioGroup g = new RadioGroup(c);
        for (int i = 0; i < Tx.arr(R.array.arr_dlss_modes).length; i++) { RadioButton b = new RadioButton(c); b.setText(modeLabel(c, Tx.arr(R.array.arr_dlss_modes)[i], i == DlssTune.MODE_FSR4)); b.setId(3300 + i); g.addView(b); if (i == dlssMode(c, titleId)) b.setChecked(true); }
        box.addView(g);
        TextView clHead = new TextView(c); box.addView(clHead);
        android.view.View cl = StepSlider.view(c, Tx.s(R.string.game_motion_clarity), DlssTune.clarityNames(), Setting.MOTION_CLARITY.get(c, titleId), DlssTune.CLARITY_LEFT, DlssTune.CLARITY_RIGHT,
                                               clHead::setText, i -> clarity(c, titleId, i));
        box.addView(cl);
        TextView shHead = new TextView(c); box.addView(shHead);
        android.view.View sh = StepSlider.view(c, DlssTune.sharpTitle(dlssMode(c, titleId)), DlssTune.sharpNames(), Setting.DLSS_SHARPNESS.get(c, titleId), Tx.s(R.string.game_softer), Tx.s(R.string.game_sharper),
                                               t -> shHead.setText(DlssTune.sharpTitle(dlssMode(c, titleId)) + t.substring(t.indexOf(':'))), i -> dlssSharp(c, titleId, i));
        box.addView(sh);
        Runnable shown = () -> {
            int m = dlssMode(c, titleId), vc = DlssTune.showsClarity(m) ? android.view.View.VISIBLE : android.view.View.GONE, vs = DlssTune.showsSharp(m) ? android.view.View.VISIBLE : android.view.View.GONE;
            clHead.setVisibility(vc); cl.setVisibility(vc); shHead.setVisibility(vs); sh.setVisibility(vs);
            shHead.setText(StepSlider.title(DlssTune.sharpTitle(m), DlssTune.sharpNames(), Setting.DLSS_SHARPNESS.get(c, titleId)));
        };
        shown.run();
        g.setOnCheckedChangeListener((gr, id) -> { dlssMode(c, titleId, id - 3300); shown.run(); });
    }

    public static boolean fsr4(Context c, String id) {
        return BuildConfig.NX_FSR4 && (Prefs.dlssGame(id)
                ? dlssMode(c, id) == DlssTune.MODE_FSR4
                : mode(c, id) == MODE_FSR4);
    }
}
