package dev.nxnative.android.settings;


import java.nio.file.Files;
import java.nio.charset.StandardCharsets;
import java.io.IOException;
import android.content.Context;
import java.io.File;
import java.util.ArrayList;
import java.util.List;

/**
 * A game's settings that reach its shaders and pipelines, read in one place: its start (GameActivity) and the pass that builds them before play (GpuPrepareService) must
 * agree, or play never finds what was built. The renderer compares them too (vka_buildset.h) and says so in the log.
 */
public final class RendererEnv {
    private RendererEnv() {}

    /** Environment keys only the launcher sets: a line of env.txt, env-<id>.txt or the game's own lines that names one is refused (DM_SAVE: see allowSave) */
    // The locker opt-in belongs to this title. A shared env.txt cannot enable it.
    public static final java.util.Set<String> PROTECTED = new java.util.HashSet<>(java.util.Arrays.asList("DM_SAVE", "DM_ROMFS", "DM_SPLIT_VOLUME", "DM_TEMP", "DM_ROOT", "DM_AOC_DIR", "DM_AUTO_FILE", "DM_VK_LAYER_DIR", "DM_VK_VERIFY_SCAN", "DM_GLSLC_CAPTURE", "HOME", "DM_LAUNCH_PARAM", "DM_PREV_PROGRAM", "DM_OPEN_USERS", "DM_FPSLOCKER", "DM_FSR4_DIR", "DM_FSR4_NPU_UNAVAILABLE", "DM_LSFG_NPU", "DM_FG_ENGINE", "DM_VK_FSR4_NPU", "ADSP_LIBRARY_PATH", "DSP_LIBRARY_PATH"));

    /** The Game settings, with the profile's options */
    public static void settings(Context c, String id, List<String> env) {
        Profile prof = Profile.of(id);
        if (prof != null) {
            if (prof.vegetationDetail) Setting.VEGETATION.env(c, id, env);
            List<String> options = prof.optionsEnv(optEnv -> Prefs.gameOption(c, id, optEnv));
            if (options.contains("DM_VK_OCCLUSION=0") && GpuDriver.turnip8xx(c, GpuDriver.selected(c, id)))
                Readiness.keepOcclusionCounts(options);
            env.addAll(options);
        }
        Setting.INSTANCED_DRAWS.env(c, id, env);   // Game settings › Instanced draws
        Setting.CLASSIC_PASSES.env(c, id, env);   // Game settings › Classic render passes
        if (Prefs.skipLayersGame(id) && Setting.SKIP_LAYERS.get(c, id)) env.add("DM_VK_SKIP_FS=" + Prefs.skipLayersKeys(id));   // Game settings › Skip hidden layers
        if (partsByDefault(c, id)) { env.add("DM_VK_PARTS=1"); env.add("DM_VK_CLIP_CONTROL=1"); }   // (without depth clip control: two versions of a vertex shader)
        if (partsByDefault(c, id) && Readiness.turnip(facts(c, id), bundled(c, id))) env.add("DM_VK_VIN_RAW=1");   // right only where vertex fetch goes by the format alone
        String tu = Readiness.tuDebug(Setting.FP16.get(c, id), Setting.DRIVER_FEATURES.get(c, id));   // Game settings › Fast FP16 shader math, GPU driver features
        if (!tu.isEmpty()) env.add(tu);
        if (Setting.FP16.get(c, id)) env.add("FD_MESA_DEBUG=fp16");
    }

    /**
     * Both shader parts of every pair in the game's files are made before its first play, and a vertex shader has one version for every depth range and vertex format, so
     * they are the ones play asks for. With every driver that can make and join them (Readiness.shaderParts). A line of the player's wins
     */
    public static boolean partsByDefault(Context c, String id) {
        return Readiness.shaderParts(facts(c, id), bundled(c, id));
    }

    private static String folder(Context c, String id) {
        GpuDriver.Info driver = GpuDriver.selected(c, id);
        return driver == null ? GpuDriver.SYSTEM : driver.dir.getName();
    }

    private static boolean bundled(Context c, String id) { return ThorProfile.DRIVER.equals(folder(c, id)); }

    /** What the game's driver reported at its last readiness check: empty before its first start, whose pass runs again once it is known */
    private static java.util.Map<String, String> facts(Context c, String id) { return Prefs.facts(c, folder(c, id)); }

    /** The player's own lines, the later one wins: Advanced, env.txt, the game's own lines, env-<title ID>.txt. A file that cannot be read gives none (the start logs why) */
    public static List<String> lines(Context c, String id) {
        List<String> out = new ArrayList<>(AdvancedSettings.lines(c, id, PROTECTED));
        out.addAll(extraLines(c, id));
        return out;
    }

    /** The lines after Advanced, also read when checking a single switch without walking the whole Advanced table. */
    public static List<String> extraLines(Context c, String id) {
        File files = c.getExternalFilesDir(null);
        List<String> out = new ArrayList<>();
        out.addAll(quietEnv(new File(files, "env.txt")));
        out.addAll(envLines(Setting.EXTRA_LINES.get(c, id)));
        out.addAll(quietEnv(new File(files, "env-" + id + ".txt")));
        return out;
    }

    /** What the pass before play takes of both: the renderer's and the driver's variables */
    public static List<String> forPass(Context c, String id) {
        List<String> all = new ArrayList<>(), out = new ArrayList<>();
        settings(c, id, all);
        all.addAll(lines(c, id));
        for (String line : all) if (line.startsWith("DM_VK_") || line.startsWith("TU_DEBUG=") || line.startsWith("FD_MESA_DEBUG=")) out.add(line);
        return out;
    }

    /** KEY=VALUE lines; blank lines and # comments skipped */
    public static List<String> envLines(String text) {
        List<String> out = new ArrayList<>();
        for (String l : text.split("\n")) {
            l = l.trim();
            if (!l.isEmpty() && !l.startsWith("#") && l.indexOf('=') > 0) out.add(l);
        }
        return out;
    }

    /** A file of such lines; one that is missing or cannot be read gives none */
    public static List<String> quietEnv(File f) {
        try { return f.isFile() ? envLines(new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8)) : new ArrayList<>(); }
        catch (IOException | SecurityException e) { return new ArrayList<>(); }
    }
}
