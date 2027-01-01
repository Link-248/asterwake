package dev.nxnative.android.settings;

import dev.nxnative.android.BuildConfig;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.*;

public class ProfileTest {
    public static final List<String> GENERAL = Profile.GENERAL;

    static void check(boolean ok, String message) { assert ok : message; }

    public static void main(String[] args) throws Exception {
        BuildConfig.NX_PROFILES = "040074A01BF12000\tDonkey Kong Bananza\t22852\tabcdef012345\t458752 main=aa";
        profiles();
    }

    static void profiles() throws IOException {
        List<Profile> l = Profile.parse("040074A01BF12000\tDonkey Kong Bananza\t22852\tabcdef012345\t458752 main=aa sdk=BB;0 main=cc\nbad line\n"
                + "0400C3F00006E000\t\t0\tunknown\t");
        check(l.get(0).gpuTs.equals("segment"), "default GPU timing");
        check(l.size() == 2, "two profiles, the bad line skipped");
        check(l.get(0).name.equals("Donkey Kong Bananza") && l.get(0).shaderTotal == 22852 && l.get(0).shaderInputs.equals("abcdef012345"), "the first profile's fields");
        check(l.get(1).name.equals("0400C3F00006E000"), "a profile without a name is named by its title ID");
        Map<Long, Map<String, String>> b = l.get(0).buildMap();
        check(b.size() == 2 && b.get(458752L).get("sdk").equals("bb") && b.get(0L).get("main").equals("cc"), "the builds, lower case");
        check(l.get(1).buildMap().isEmpty(), "no builds");
        // The versions a refused dump is told about (DumpCheck): version 0 is the base game itself, whose supported build needs no update (Mario Kart World 1.8.0)
        check(l.get(0).supported().equals("This app supports Donkey Kong Bananza (040074A01BF12000) update 458752 (main aa…) or the base game (main cc…) only."),
                "supported, base and an update: " + l.get(0).supported());
        // with the display version build.gradle passes from game.tsv's build row ("@1.8.0"), which buildMap ignores
        Profile mkw = Profile.parse("0400C3F00006E000\tMario Kart World\t11604\tabcdef012345\t0 @1.8.0 main=d00e4f399e411d0613aa8d26b1c02fef").get(0);
        check(mkw.supported().equals("This app supports Mario Kart World (0400C3F00006E000) 1.8.0 (the base game, version 0, main d00e4f399e411d06…) only."),
                "supported, the base only: " + mkw.supported());
        check(mkw.buildMap().get(0L).size() == 1 && "1.8.0".equals(mkw.display(0)) && mkw.display(1) == null, "display version: " + mkw.buildMap());
        // Game resolution (build.gradle resolutionOf, the 10th column): the window size for a window_fn game, the graphics scale and operation mode for a graphics_scale one
        check(!l.get(0).hasResolution() && l.get(0).resolutionEnv("1920x1080").isEmpty(), "no column: no Game resolution");
        Profile win = Profile.parse("040074A01BF12000\tD\t0\tx\t\t\t\t\t\twindow").get(0);
        check(win.hasResolution() && win.resolutionEnv("1280x720").equals(List.of("DM_WINDOW_SIZE=1280x720"))
                && win.resolutionEnv("original").equals(List.of("DM_WINDOW_SIZE=original")), "window_fn: DM_WINDOW_SIZE as before: " + win.resolutionEnv("original"));
        Profile sc = Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:1920x1080=0/handheld,1280x720=2/handheld").get(0);
        check(sc.hasResolution() && sc.resolutionEnv("1920x1080").equals(List.of("DM_GRAPHICS_SCALE=0", "DM_OPMODE=0"))
                && sc.resolutionEnv("1280x720").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")), "graphics_scale rows: " + sc.resolutionEnv("1280x720"));
        check(sc.resolutionEnv("original").isEmpty(), "Original without a row: the game's own");
        check(sc.resolutionEnv("2560x1440").equals(List.of("DM_GRAPHICS_SCALE=0", "DM_OPMODE=0")), "a size without a row: the largest row that fits (1080p): " + sc.resolutionEnv("2560x1440"));
        check(sc.resolutionEnv("960x540").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")) && sc.resolutionEnv("848x480").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")),
                "a size below every row: the smallest row (720p): " + sc.resolutionEnv("848x480"));
        Profile sc4 = Profile.parse("0400486024DEC000\tO\t0\tx\t\t\t\t\t\tscale:original=1/console,2560x1440=1/console,1920x1080=0/handheld,1280x720=2/handheld").get(0);
        check(sc4.resolutionEnv("2560x1440").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1")) && sc4.resolutionEnv("original").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1"))
                && sc4.resolutionEnv("960x540").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")), "four rows: " + sc4.resolutionEnv("960x540"));
        check(Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:original=1/console").get(0).resolutionEnv("original").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1")), "console");
        // While the game runs (the in-game panel, Native.graphicsModeSet): the same row as {scale, mode}; Original without a row {-1, -1}, the game's own; none for window games
        check(sc.resolutionLive() && java.util.Arrays.equals(sc.resolutionLive("1280x720"), new int[] {2, 0, 0, 0}) && java.util.Arrays.equals(sc.resolutionLive("2560x1440"), new int[] {0, 0, 0, 0})
                && java.util.Arrays.equals(sc.resolutionLive("848x480"), new int[] {2, 0, 0, 0}) && java.util.Arrays.equals(sc.resolutionLive("original"), new int[] {-1, -1, 0, 0}),
                "live graphics_scale rows: " + java.util.Arrays.toString(sc.resolutionLive("original")));
        check(java.util.Arrays.equals(sc4.resolutionLive("original"), new int[] {1, 1, 0, 0}) && java.util.Arrays.equals(sc4.resolutionLive("1920x1080"), new int[] {0, 0, 0, 0}), "live, four rows");
        // A row whose scale and mode a larger row also has: a size the scales do not give, passed as DM_GRAPHICS_SIZE for the game's size gate (Mario Tennis Fever's 960x540)
        Profile mtf = Profile.parse("0400D4201C6EA000\tT\t0\tx\t\t\t\t\t\tscale:original=1/console,2560x1440=1/console,1920x1080=0/handheld,1280x720=2/handheld,960x540=2/handheld").get(0);
        check(mtf.resolutionEnv("960x540").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0", "DM_GRAPHICS_SIZE=960x540"))
                && mtf.resolutionEnv("848x480").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0", "DM_GRAPHICS_SIZE=960x540")), "540p's size: " + mtf.resolutionEnv("960x540"));
        check(mtf.resolutionEnv("1280x720").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")) && mtf.resolutionEnv("2560x1440").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1"))
                && mtf.resolutionEnv("original").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1")), "the larger rows pass no size: " + mtf.resolutionEnv("1280x720"));
        check(java.util.Arrays.equals(mtf.resolutionLive("960x540"), new int[] {2, 0, 960, 540}) && java.util.Arrays.equals(mtf.resolutionLive("1280x720"), new int[] {2, 0, 0, 0}),
                "live 540p: " + java.util.Arrays.toString(mtf.resolutionLive("960x540")));
        // Console mode on graphics_scale rows (Profile.inMode): a choice already in the mode stays; else Docked takes the smallest console row, Handheld the largest handheld row
        check(sc4.inMode("1920x1080", 0).equals("1920x1080") && sc4.inMode("1920x1080", 1).equals("2560x1440") && sc4.inMode("original", 0).equals("1920x1080")
                && sc4.inMode("1280x720", -1).equals("1280x720") && mtf.inMode("960x540", 1).equals("2560x1440") && mtf.inMode("2560x1440", 0).equals("1920x1080"),
                "Console mode's rows: " + sc4.inMode("1920x1080", 1) + " " + sc4.inMode("original", 0));
        Profile hh = Profile.parse("0400486024DEC000\tO\t0\tx\t\t\t\t\t\tscale:1920x1080=0/handheld\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t1").get(0);
        check(hh.handheld && hh.startMode("original") == 0 && sc4.startMode("original") == 1 && sc4.startMode("1280x720") == 0 && hh.inMode("1920x1080", 1).equals("1920x1080"),
                "op_mode handheld (column 31) is the start mode without a row; no console row keeps the choice: " + hh.handheld);
        // The two-choice form (Profile.modes): one console row and one handheld row, both sizes, give Docked and Handheld; any other set of rows keeps the phone sizes
        Profile fe = Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\tscale:2048x1152=1/console,1920x1080=0/handheld").get(0);
        check(java.util.Arrays.equals(fe.modes(), new String[] {"2048x1152", "1920x1080"}) && fe.modeLabel(0).equals("Docked (1152p)") && fe.modeLabel(1).equals("Handheld (1080p)"),
                "two rows, docked and handheld: " + java.util.Arrays.toString(fe.modes()));
        check(fe.resolutionEnv(fe.modes()[0]).equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1")) && fe.resolutionEnv(fe.modes()[1]).equals(List.of("DM_GRAPHICS_SCALE=0", "DM_OPMODE=0"))
                && java.util.Arrays.equals(fe.resolutionLive(fe.modes()[0]), new int[] {1, 1, 0, 0}) && java.util.Arrays.equals(fe.resolutionLive(fe.modes()[1]), new int[] {0, 0, 0, 0}),
                "each choice takes its own row, at start and live: " + fe.resolutionEnv(fe.modes()[0]));
        check(fe.modeOf("2048x1152") == 0 && fe.modeOf("2560x1440") == 0 && fe.modeOf("1920x1080") == 1 && fe.modeOf("1280x720") == 1 && fe.modeOf("original") == 0,
                "an older phone-size choice shows the row it takes; Original shows as Docked: " + fe.modeOf("original"));
        // Original stored, then Docked, Handheld and Docked again: each pick stores its row's size, shows as that choice and takes that row at start and live
        String stored = "original";
        check(fe.resolutionEnv(stored).isEmpty() && java.util.Arrays.equals(fe.resolutionLive(stored), new int[] {-1, -1, 0, 0}), "Original itself still sets nothing (the profile's op_mode)");
        int[][] live = {{1, 1, 0, 0}, {0, 0, 0, 0}, {1, 1, 0, 0}};
        int[] picks = {0, 1, 0};
        for (int k = 0; k < picks.length; k++) {
            stored = fe.modes()[picks[k]];
            check(fe.modeOf(stored) == picks[k] && java.util.Arrays.equals(fe.resolutionLive(stored), live[k])
                    && fe.resolutionEnv(stored).equals(List.of("DM_GRAPHICS_SCALE=" + live[k][0], "DM_OPMODE=" + live[k][1])), "pick " + k + ": " + stored);
        }
        check(Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\tscale:1920x1080=0/handheld,2048x1152=1/console").get(0).modeOf("2048x1152") == 0, "the rows in either order");
        check(sc.modes() == null && sc4.modes() == null && win.modes() == null && l.get(0).modes() == null && sc.modeLabel(0) == null && sc.modeOf("1920x1080") == -1
                && Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:2560x1440=1/console,1920x1080=0/handheld,1280x720=2/handheld").get(0).modes() == null
                && Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:original=1/console,1920x1080=0/handheld").get(0).modes() == null
                && Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:2560x1440=1/handheld,1920x1080=0/handheld").get(0).modes() == null,
                "three rows, an original row, two handheld rows, window_fn and none: the phone sizes");
        check(!win.resolutionLive() && win.resolutionLive("1280x720") == null && !l.get(0).resolutionLive(), "window_fn / res_levels and none: not live (the next start)");
        render(win, sc, sc4, fe, l.get(0));
        // The default frame limit (build.gradle fpsLimitOf, the 16th column): game.tsv fps_limit, 0 without the column, an empty one or a bad value
        Profile lim = Profile.parse("0400486024DEC000\tO\t0\tx\t\t\t\t\t\t\t\t\t\t\t\t30").get(0);
        check(lim.fpsLimit == 30 && !lim.decoupled && !lim.drs, "fps_limit column: " + lim.fpsLimit);
        check(l.get(0).fpsLimit == 0 && Profile.parse("0400486024DEC000\tO\t0\tx\t\t\t\t\t\t\t\t\t\t1\t\t").get(0).fpsLimit == 0
                && Profile.parse("0400486024DEC000\tO\t0\tx\t\t\t\t\t\t\t\t\t\t\t\tx").get(0).fpsLimit == 0, "no fps_limit: 0");
        // The DLSS stand-in's Upscaler row (build.gradle dlssOf, the 17th column, after fps_limit): only with "1"
        check(!l.get(0).dlss && !lim.dlss && Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\t\t\t\t\t\t\t\t1").get(0).dlss
                && !Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\t\t\t\t\t\t\t1\t").get(0).dlss, "dlss column");
        check(Profile.versionName(0).equals("the base game") && Profile.versionName(458752).equals("update 458752"), "versionName");
        check(Profile.of("040074A01BF12000") != null && Profile.of("0100000000010000") == null, "Profile.of over BuildConfig.NX_PROFILES");
        check(Profile.missing("0100000000010000", "Mario").startsWith("This app version does not include Mario (0100000000010000).") && Profile.missing("040074A01BF12000", null) == null, "Profile.missing");
    }

    /** The app's string resources (res/values/strings.xml, the path in the system property nx.res): string name → text, string-array name → items joined by '\n' */
    static Map<String, String> strings() throws IOException {
        String x = new String(Files.readAllBytes(new File(System.getProperty("launcher.res"), "values/strings.xml").toPath()), StandardCharsets.UTF_8);
        Map<String, String> m = new java.util.HashMap<>();
        java.util.regex.Matcher s = java.util.regex.Pattern.compile("<string name=\"([^\"]+)\">([^<]*)</string>").matcher(x);
        while (s.find()) m.put(s.group(1), s.group(2));
        java.util.regex.Matcher a = java.util.regex.Pattern.compile("<string-array name=\"([^\"]+)\">(.*?)</string-array>", java.util.regex.Pattern.DOTALL).matcher(x);
        while (a.find()) {
            List<String> items = new java.util.ArrayList<>();
            java.util.regex.Matcher i = java.util.regex.Pattern.compile("<item>([^<]*)</item>").matcher(a.group(2));
            while (i.find()) items.add(i.group(1));
            m.put(a.group(1), String.join("\n", items));
        }
        return m;
    }

    /**
     * Resolution, Upscaling quality and Graphics quality (build.gradle resolutionOf "render:…", Profile.renderCfg): shown only for a profile with a render_cfg row; the labels from
     * the string resources; the host's lines for each choice; the lazy migration of an older Game resolution value; the render target pool each setting needs (the host's
     * rt_pool.h table); and when the one restart line shows
     */
    static void render(Profile... others) throws IOException {
        String col = "render:720:2048x1152:1280x720:1008:1536=1920x1080/2048=2560x1440:1440";
        Profile fe = Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\t" + col + "\t\tsubmission\t1920x1080").get(0);
        check(fe.renderCfg() && !fe.hasResolution() && fe.resolutionEnv("1920x1080").isEmpty() && fe.modes() == null, "a render_cfg row: the three rows, not Game resolution");
        for (Profile o : others) check(!o.renderCfg(), "no render_cfg row: no render rows (" + o.resolution + ")");
        // the labels, from the string resources
        Map<String, String> r = strings();
        String h = r.get("render_res_height"), og = r.get("render_res_original"), hv = r.get("render_heavy");
        String[] up = r.get("render_upscale").split("\n"), gfx = r.get("render_gfx").split("\n");
        check("Resolution".equals(r.get("render_res_title")) && "Upscaling quality".equals(r.get("render_upscale_title")) && "Graphics quality".equals(r.get("render_gfx_title")), "row titles");
        String[] outs = fe.renderOutputs();
        check(java.util.Arrays.equals(outs, new String[] {"2560x1440", "original", "1920x1080", "1280x720"}), "Resolution: from 720p up, largest first: " + java.util.Arrays.toString(outs));
        String[] ol = new String[outs.length];
        for (int i = 0; i < outs.length; i++) ol[i] = fe.renderOutLabel(outs[i], h, og, hv);
        check(java.util.Arrays.equals(ol, new String[] {"1440p (heavy)", "1152p (original docked)", "1080p", "720p"}), "Resolution labels: " + java.util.Arrays.toString(ol));
        String[] pl = new String[Profile.RENDER_PCTS.length];
        for (int i = 0; i < pl.length; i++) pl[i] = Profile.renderPctLabel(Profile.RENDER_PCTS[i], up, hv);
        check(java.util.Arrays.equals(pl, new String[] {"Native (heavy)", "Quality", "Balanced", "Performance", "Ultra performance"}), "Upscaling labels: " + java.util.Arrays.toString(pl));
        check(java.util.Arrays.equals(Profile.RENDER_PCTS, new int[] {100, 67, 59, 50, 33}), "Upscaling: 100, 67, 59, 50, 33 %");
        check(java.util.Arrays.equals(gfx, new String[] {"Quality", "Performance"}), "Graphics quality labels");
        check("This change will apply on game restart.".equals(r.get("render_restart_note")), "the restart line");
        // the host's lines for each choice
        for (String o : outs) for (int p : Profile.RENDER_PCTS) for (boolean q : new boolean[] {true, false})
            check(Profile.renderEnv(new Profile.Render(o, p, q)).equals(List.of("DM_WINDOW_SIZE=" + o, "DM_RENDER_PCT=" + p, "DM_GFX_QUALITY=" + (q ? "quality" : "performance"))), "env " + o + " " + p);
        check(fe.renderOutH(new Profile.Render("original", 50, false)) == 0 && fe.renderOutH(new Profile.Render("2560x1440", 50, false)) == 1440, "the panel's output height");
        // the in-game panel's live call (Native.renderSet): each of the three at once, -1 for the ones the pick leaves as they were
        Profile.Render was = new Profile.Render("1920x1080", 50, false);
        check(fe.renderLive(was, was) == null, "live: nothing changed, no call");
        check(java.util.Arrays.equals(fe.renderLive(was, new Profile.Render("1920x1080", 50, true)), new int[] {-1, -1, 1})
                && java.util.Arrays.equals(fe.renderLive(new Profile.Render("1920x1080", 50, true), was), new int[] {-1, -1, 0}), "live: Graphics quality alone, both ways");
        check(java.util.Arrays.equals(fe.renderLive(was, new Profile.Render("original", 50, false)), new int[] {0, -1, -1})
                && java.util.Arrays.equals(fe.renderLive(was, new Profile.Render("1920x1080", 67, false)), new int[] {-1, 67, -1})
                && java.util.Arrays.equals(fe.renderLive(was, new Profile.Render("2560x1440", 100, true)), new int[] {1440, 100, 1}), "live: Resolution, Upscaling quality, all three");
        // the lazy migration (Prefs.render: the stored Game resolution value, then render_pct and gfx_quality, -1 when not stored)
        Object[][] mig = {
            {"2048x1152", -1, -1, "original", 50, true}, {"original", -1, -1, "original", 50, true}, {"1920x1080", -1, -1, "1920x1080", 50, false},
            {null, -1, -1, "1920x1080", 50, false}, {"960x540", -1, -1, "1280x720", 50, false}, {"848x480", -1, -1, "1280x720", 50, false},
            {"2560x1440", -1, -1, "2560x1440", 50, false}, {"1280x720", -1, -1, "1280x720", 50, false}, {"3840x2160", -1, -1, "1920x1080", 50, false},
            {"original", 67, 0, "original", 67, false}, {"2560x1440", 100, 1, "2560x1440", 100, true}, {"1920x1080", 40, 7, "1920x1080", 50, false}};
        for (Object[] m : mig) {
            Profile.Render got = fe.renderSetting((String) m[0], (Integer) m[1], (Integer) m[2]);
            check(got.equals(new Profile.Render((String) m[3], (Integer) m[4], (Boolean) m[5])), "migration of " + java.util.Arrays.toString(m) + ": " + got);
        }
        // the render target pool each setting needs (rt_pool.h, the host's unit test has the same table): 12 GB or less, and more (1536 at least)
        String[] ws = {"1280x720", "1920x1080", "original", "2560x1440"};
        int[] ps = {33, 50, 59, 67, 100};
        int[][] small = {{1008, 1008, 1008, 1008, 1008}, {1008, 1008, 1008, 1008, 1536}, {1008, 1008, 1008, 1536, 2048}, {1536, 1536, 1536, 1536, 2048}};
        for (int o = 0; o < 4; o++) for (int k = 0; k < 5; k++) {
            Profile.Render s = new Profile.Render(ws[o], ps[k], k % 2 == 0);
            check(fe.renderPool(s, true) == small[o][k] && fe.renderPool(s, false) == Math.max(1536, small[o][k]), "pool " + s + ": " + fe.renderPool(s, true));
        }
        check(java.util.Arrays.equals(fe.renderSize(new Profile.Render("2560x1440", 67, false)), new int[] {1706, 960})
                && java.util.Arrays.equals(fe.renderSize(new Profile.Render("1920x1080", 59, false)), new int[] {1132, 638})
                && java.util.Arrays.equals(fe.renderSize(new Profile.Render("original", 33, false)), new int[] {682, 384}), "render sizes as the host's");
        check(java.util.Arrays.equals(fe.renderPoolCap(1008), new int[] {1280, 720}) && java.util.Arrays.equals(fe.renderPoolCap(1536), new int[] {1920, 1080})
                && java.util.Arrays.equals(fe.renderPoolCap(2048), new int[] {2560, 1440}), "caps");
        // when "This change will apply on game restart." shows. The in-game panel: the pick's render size is above the started pool's cap (the host clamps it)
        Profile.Render s1080 = new Profile.Render("1920x1080", 50, false);
        check(fe.renderRestartNote(new Profile.Render("2560x1440", 67, false), s1080, null, true), "panel, 12 GB: 1440p 67 % after a 1008 MiB start");
        check(fe.renderRestartNote(new Profile.Render("1920x1080", 100, false), s1080, null, true), "panel, 12 GB: Native at 1080p after a 1008 MiB start");
        check(!fe.renderRestartNote(new Profile.Render("2560x1440", 50, false), s1080, null, true), "panel, 12 GB: 1440p 50 % fits 1280x720 (the host does not clamp)");
        check(!fe.renderRestartNote(new Profile.Render("1920x1080", 67, true), s1080, null, true) && !fe.renderRestartNote(s1080, s1080, null, true), "panel: within the cap, quality alone");
        // Graphics quality alone never changes the pool, so it never shows the line (in the panel or in Game settings), on any setting and either device class
        for (String o : outs) for (int p : Profile.RENDER_PCTS) for (boolean low : new boolean[] {true, false}) {
            Profile.Render a = new Profile.Render(o, p, false), b = new Profile.Render(o, p, true);
            check(fe.renderPool(a, low) == fe.renderPool(b, low) && fe.renderRestartNote(b, a, null, low) == fe.renderRestartNote(a, a, null, low)
                    && fe.renderRestartNote(a, b, null, low) == fe.renderRestartNote(b, b, null, low) && !fe.renderRestartNote(b, null, a, low) && !fe.renderRestartNote(a, null, b, low),
                    "quality alone, no line: " + a + (low ? " 12 GB" : " more"));
        }
        check(!fe.renderRestartNote(new Profile.Render("2560x1440", 67, false), s1080, null, false), "panel, more than 12 GB: 1440p 67 % fits the 1536 MiB start");
        check(fe.renderRestartNote(new Profile.Render("2560x1440", 100, false), s1080, null, false), "panel, more than 12 GB: 1440p Native needs 2048 MiB");
        check(!fe.renderRestartNote(new Profile.Render("1920x1080", 50, false), new Profile.Render("2560x1440", 100, false), null, true), "panel: a smaller pick after a 2048 MiB start");
        // Game settings (no game running): the pick needs another pool size than the setting stored before it
        check(fe.renderRestartNote(new Profile.Render("2560x1440", 50, false), null, s1080, true), "settings, 12 GB: 1080p to 1440p (1008 to 1536 MiB)");
        check(fe.renderRestartNote(s1080, null, new Profile.Render("2560x1440", 50, false), true), "settings, 12 GB: 1440p to 1080p (1536 to 1008 MiB)");
        check(!fe.renderRestartNote(new Profile.Render("1280x720", 100, true), null, s1080, true), "settings: the same pool");
        check(!fe.renderRestartNote(new Profile.Render("2560x1440", 67, false), null, s1080, false), "settings, more than 12 GB: 1536 both");
        check(fe.renderRestartNote(new Profile.Render("original", 100, false), null, s1080, false), "settings, more than 12 GB: 1152p Native needs 2048 MiB");
        check(!fe.renderRestartNote(new Profile.Render("2560x1440", 50, false), null, null, true), "settings: nothing stored before");
        // without an rt_pool row: no pool, never the line
        Profile np = Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\trender:720:2048x1152:1280x720:::\t\tsubmission\t1920x1080").get(0);
        check(np.renderCfg() && np.renderPool(s1080, true) == 0 && !np.renderRestartNote(new Profile.Render("2560x1440", 100, false), s1080, null, true)
                && !np.renderRestartNote(new Profile.Render("2560x1440", 100, false), null, s1080, true), "no rt_pool row: no restart line");
    }
}
