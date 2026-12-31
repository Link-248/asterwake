package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.formats.Npdm;
import dev.nxnative.android.base.Words;
import dev.nxnative.android.formats.Nsp;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.DumpLayout;
import dev.nxnative.android.library.ShaderLibs;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/** A pack folder made by prepare/pack/pack_android.py (its pack.tsv) and what it says about a game folder. */
public final class Pack {
    static final int FORMAT = 1;

    public final File dir;
    public final String titleId, name, version;
    public final String romfsRel;
    final String shadersRel;   // the shader library's path in the pack (its "shaders" row), null when the pack has none
    public final boolean simulated;   // made by the on-device flow's simulated engine (FakeEngine): a placeholder, never started
    public final Map<Integer, String> aoc = new LinkedHashMap<>();   // DLC index → its RomFS folder inside the game folder (a .nup game: <name>.nup:addon/<tid>/romfs beside it)
    public final String[] modules;   // the profile's modules, rewritten in the pack
    public final List<String> builds;   // "main=<build ID>" rows: the NSO builds the code was rewritten from (PackCheck.build)
    public final Map<String, String> sourceBuilds = new LinkedHashMap<>();
    final String packer;   // the commit of the tools that made it ("" when not recorded)
    final String madeBy;   // its made_by row: "app <version>" when this app's pack step made it, "" for a pack from other tools (or from before the row)
    public final Map<String, String> scenes = new LinkedHashMap<>();   // its scene_res rows: Scene resolution preset → its RomFS overlay folder in the pack (SceneRes; none from older packs)
    // A pack of program n > 0 of a dump folder (pack_android.py --program; a Switch 2 Edition's program 1, updates/<v>/program/1/): which program, its application (the save and the add-ons
    // are the application's) and each program index's RomFS (the host's DM_ROMFS_PROGRAM_<i>: 0 is the game's, the edition mounts it as "conorig"). 0 / "" / empty otherwise
    public final int program;
    final String application;
    public final Map<Integer, String> romfsProgram = new LinkedHashMap<>();

    private Pack(File dir, Map<String, List<String>> rows) throws IOException {
        this.dir = dir;
        String format = one(rows, "format");
        if (!String.valueOf(FORMAT).equals(format)) throw new IOException("pack format " + format + ", this launcher reads " + FORMAT + ": pack again with this commit's prepare/pack/pack_android.py");
        if (!"android".equals(one(rows, "target"))) throw new IOException("not an Android pack (target " + one(rows, "target") + ")");
        titleId = one(rows, "title_id").toUpperCase(Locale.ROOT);
        name = one(rows, "name");
        version = one(rows, "version");
        romfsRel = one(rows, "romfs");
        List<String> sh = rows.get("shaders");
        shadersRel = sh == null || sh.isEmpty() || sh.get(0).isEmpty() ? null : sh.get(0);
        simulated = rows.containsKey("simulated");
        for (String v : rows.getOrDefault("aoc", List.of())) {
            String[] c = v.split("\t", 2);
            if (c.length == 2) aoc.put(Integer.parseInt(c[0]), c[1]);
        }
        modules = one(rows, "modules").split(" ");
        for (String m : modules)
            if (!new File(dir, m + ".patched.bin").isFile()) throw new IOException("the pack has no " + m + ".patched.bin");
        builds = rows.getOrDefault("build", List.of());
        for (String row : rows.getOrDefault("source_build", List.of())) {
            String[] parts = row.split("=", -1);
            if (parts.length != 2 || !parts[0].matches("rtld|main|sdk|subsdk[0-9]") || !parts[1].matches("[0-9a-f]{32}")
                    || sourceBuilds.put(parts[0], parts[1]) != null) throw new IOException("Invalid source_build row in pack.tsv");
        }
        List<String> pk = rows.get("packer");
        packer = pk == null || pk.isEmpty() ? "" : pk.get(0);
        List<String> mb = rows.get("made_by");
        madeBy = mb == null || mb.isEmpty() ? "" : mb.get(0);
        for (String v : rows.getOrDefault("scene_res", List.of())) {
            String[] c = v.split("\t", 2);
            if (c.length == 2) scenes.put(c[0], c[1]);
        }
        List<String> pg = rows.get("program"), ap = rows.get("application");
        program = pg == null || pg.isEmpty() ? 0 : Integer.parseInt(pg.get(0).trim());
        application = ap == null || ap.isEmpty() ? "" : ap.get(0).trim().toUpperCase(Locale.ROOT);
        for (String v : rows.getOrDefault("romfs_program", List.of())) {
            String[] c = v.split("\t", 2);
            if (c.length == 2) romfsProgram.put(Integer.parseInt(c[0]), c[1]);
        }
    }

    /** A program pack's code: "program/&lt;n&gt;" (BuildCheck.module reads it from DumpLayout.programDir), null for the game's own (program 0) */
    String programSelector() { return program > 0 ? "program/" + program : null; }

    /** A program may share only its own application's save. An edition can change the platform byte. */
    private static boolean sharesSave(String id, int program, String application) {
        return program > 0 && program == Profile.program(id) && application.matches("(01|04)[0-9A-F]{12}00")
                && application.regionMatches(2, id, 2, 12);
    }

    public String saveId(String selected) throws IOException {
        if (!titleId.equals(selected)) throw new IOException("the pack title differs from the selected game");
        if (program == 0 && application.isEmpty()) return titleId;
        if (!sharesSave(titleId, program, application)) throw new IOException("the pack names an unrelated save application");
        return application;
    }

    /** A card's save while its pack is missing or being rebuilt. A dump of the program alone owns its save. */
    public static String saveId(File game, File pack, String id) {
        int n = Profile.program(id);
        if (n == 0) return id;
        try {
            return read(pack).saveId(id);
        } catch (IOException e) {
            // The pack may also have been replaced by one for a different game.
        }
        try {
            String app = titleIdOf(game);
            if (id.equals(app)) return id;
            if (sharesSave(id, n, app) && id.equals(DumpLayout.programId(game, n))) return app;
        } catch (IOException e) {
            // Neither source can identify the save. Do not guess from the card ID.
        }
        return null;
    }

    /**
     * The RomFS of each program for the indexed mounts: a program pack's own and the game's, and every other program's in the dump
     */
    public Map<Integer, String> romfsProgramPaths(File game) throws IOException {
        Map<Integer, String> out = program == 0 ? new LinkedHashMap<>() : ownProgramPaths(game);
        for (int n : DumpLayout.programs(game)) {
            String romfs = out.containsKey(n) ? null : DumpLayout.programRomfs(game, n);
            if (romfs != null) out.put(n, romfs);
        }
        return out;
    }

    /** A program pack's indexed mounts. Resolve NUP selectors against the current dump so renaming the file keeps both mounts together. */
    private Map<Integer, String> ownProgramPaths(File game) throws IOException {
        Map<Integer, String> out = new LinkedHashMap<>();
        if (Nup.isNup(game)) {
            Nup nup = Nup.open(game);
            Nup.Pkg ownBase = nup.find(programSelector());
            if (ownBase == null || !titleId.equals(ownBase.titleIdHex()) || !application.equals(nup.programId()))
                throw new IOException("This program pack does not match the programs in " + game.getName());
            Nup.Ref original, edition;
            try {
                original = Nup.parse(romfsProgram.get(0));
                edition = Nup.parse(romfsProgram.get(program));
            } catch (IllegalArgumentException e) { throw new IOException(e.getMessage(), e); }
            if (original == null || original.selector == null || !(original.selector.equals("base") || original.selector.startsWith("update/"))
                    || !original.sub.equals("romfs") || edition == null || !programSelector().equals(edition.selector) || !edition.sub.equals("romfs"))
                throw new IOException("This program pack needs both RomFS paths from the NUP file. Prepare the edition from this file.");
            File holder = Nup.holder(game, original.selector);
            Nup.Pkg p = Nup.open(holder).find(original.selector);
            String own = romfsPath(game);
            if (p == null || p.romfsDir == Nup.NONE || own == null) throw new IOException("Missing program RomFS in " + game.getName());
            out.put(0, Nup.spec(holder, original.selector, "romfs"));
            out.put(program, own);
            return out;
        }
        for (Map.Entry<Integer, String> e : romfsProgram.entrySet()) {
            File d = new File(game, e.getValue());
            if (d.isDirectory()) out.put(e.getKey(), d.getPath());
        }
        return out;
    }

    /** Whether this app made the pack (its made_by row), so its code can be updated without asking when only the tools changed */
    public boolean madeByApp() { return madeBy.startsWith("app "); }

    /** The shader library this APK's host loads from the pack: shaders/v-<DMSH_VK_CHAIN>/dmsh_vk.lib (vka_shader.c makes the path itself; pack.tsv's row is not read), null when missing */
    File library() { return libraryOf(dir); }

    public static File libraryOf(File dir) {
        File f = new File(dir, "shaders/v-" + BuildConfig.NX_DMSH_VK_CHAIN + "/dmsh_vk.lib");
        return f.isFile() ? f : null;
    }

    public String generatedKey() {
        Map<String, String> loaded = BuildCheck.builds(this);
        if (!loaded.keySet().equals(new java.util.HashSet<>(java.util.Arrays.asList(modules)))
                || !sourceBuilds.entrySet().containsAll(loaded.entrySet()) || !loaded.containsKey("main")) return null;
        try { return Profile.buildKey(Long.parseLong(version), sourceBuilds); }
        catch (NumberFormatException e) { return null; }
    }

    public static Profile profileFor(File dir, String id) {
        Profile p = Profile.of(id);
        if (p == null || !p.generated) return p;
        try {
            Pack pack = read(dir);
            if (!id.equals(pack.titleId)) return null;
            return Profile.forBuild(id, pack.generatedKey());
        } catch (IOException | NumberFormatException e) { return null; }
    }

    /** The layer can check played entries of a complete generated fallback when idle. The caller
     * supplies hostLibrary's whole selection. A queued job must still target this exact build. */
    public static String verifyScan(File dir, String id, File host, boolean enabled, String queuedKey) {
        if (!enabled || host == null || libraryOf(dir) != null) return null;
        Profile p = profileFor(dir, id);
        if (p == null || !p.generated || p.buildKey == null || (queuedKey != null && !queuedKey.equals(p.buildKey))) return null;
        return ShaderLibs.scanToken(host, id, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI, p.shaderInputs, p.shaderTotal);
    }

    /**
     * A library of another version the host plays while the shader update makes this APK's (ShaderLibs.playable: the game's, with this APK's library version), null when none; only asked when {@link #libraryProblem} finds this version's missing
     */
    public static File playableLibrary(File dir, String titleId) {
        Profile p = Profile.of(titleId);
        if (p != null && p.generated) {
            Profile scan = profileFor(dir, titleId);
            if (scan == null) return null;
            File lib = libraryOf(dir);
            ShaderLibs.Header header = lib == null ? null : ShaderLibs.header(lib);
            if (header != null && header.inputs.equals(scan.shaderInputs) && header.entryCount + ShaderLibs.failed(lib) >= scan.shaderTotal) return null;
            // The pack folder is this build's alone and only a finished Prepare puts a library there, so the game plays on it until the next one is done, also when a later
            // search found more shaders or that Prepare stops or fails (Mario Kart World could not start any more, 2026-12-22)
            File own = lib;
            lib = ShaderLibs.hostLibrary(dir, titleId, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI);
            header = lib == null ? null : ShaderLibs.header(lib);
            if (header == null || header.abi.isEmpty()) return null;   // no ABI: hostLibrary's last resort, never offered here
            if (!header.inputs.equals(scan.shaderInputs) || lib.equals(own)) return lib;
            return ShaderLibs.playableScan(dir, titleId, BuildConfig.NX_DMSH_VK_CHAIN,
                    BuildConfig.NX_DMSH_VK_ABI, scan.shaderInputs, scan.shaderTotal);
        }
        return ShaderLibs.playable(dir, titleId, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI);
    }

    /**
     * An optional shader update: this APK's shader library is missing, and an older one plays (ShaderLibs.playable), so the card says an update
     * is available and the game's page offers it. The game plays as before until the player asks
     */
    public static boolean shaderUpdateAvailable(File dir, String titleId) {
        return libraryProblem(dir, titleId) != null && playableLibrary(dir, titleId) != null;
    }

    /** The current library is missing and this version's sample declined the older library the game plays. This takes priority over the ordinary layer row on the game page. */
    public static boolean shadersKnownStale(File dir, String titleId) {
        return libraryOf(dir) == null && ShaderLibs.sampleDeclined(dir, playableLibrary(dir, titleId), BuildConfig.NX_DMSH_VK_CHAIN);
    }

    /**
     * The shader update is optional (ShaderLibs.optionalUpdate): this APK's library is missing (not present with other tables: the host would load that one), an older
     * library of this APK's own ABI and inputs plays, and the shader layer builds what it lacks while the game runs. gameEnv: the player's own lines for the game (Prefs.gameEnv)
     */
    public static boolean shaderUpdateOptional(File dir, String titleId, String gameEnv) {
        Profile p = profileFor(dir, titleId);
        return p != null && !p.generated && libraryOf(dir) == null && ShaderLibs.optionalUpdate(dir, titleId, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI, p.shaderInputs, gameEnv) != null
                && ShaderLibs.layerWritable(dir, ShaderLibs.tempOf(titleId));   // (no folder to build in: the layer cannot fill what the older library lacks)
    }

    /**
     * The older library a sampled keep (shader_sample.py, ShaderLibs.sampleCandidate) may take over as this version's, null when there is none or one was asked about already: this
     * APK's library is missing, an older one of its ABI and the profile's inputs plays, the layer covers the game (it verifies what is played afterwards) and the sample size is not 0
     */
    public static File sampledKeepCandidate(File dir, String titleId, String gameEnv) {
        Profile p = profileFor(dir, titleId);
        return p == null || p.generated || libraryOf(dir) != null ? null
                : ShaderLibs.sampleCandidate(dir, titleId, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI, p.shaderInputs, gameEnv);
    }

    /**
     * The game plays on an older library (this APK's is missing, the host plays the older one: {@link #playableLibrary}) and the shader layer builds what that library lacks while it
     * runs ({@link ShaderLibs#layerCovers}, a folder it can be built in): whatever the older library's ABI or inputs digest, which only decide whether its own shaders are as
     * this version makes them. The game's page then shows the small row "Shaders: older, built while playing" and never blocks Play; the full update card is for a game the layer
     * does not cover
     */
    public static boolean shaderLayerFills(File dir, String titleId, String gameEnv) {
        return Profile.of(titleId) != null && libraryOf(dir) == null && playableLibrary(dir, titleId) != null && ShaderLibs.layerCovers(titleId, gameEnv)
                && ShaderLibs.layerWritable(dir, ShaderLibs.tempOf(titleId));
    }

    /**
     * The game plays with no shader library of this APK's version or one it can play on, and builds its shaders while it runs (ShaderLibs.onDemand): the shader layer covers
     * it (a Switch 2 title, DM_VK_LAYER not switched off in gameEnv: Prefs.gameEnv) and the pack has no library of this version, none of a playable ABI and none from before
     * the ABI field. Then {@link #libraryProblem} does not block Play; a game the layer does not cover keeps it. A game the app has no profile for never qualifies, nor
     * a generated profile before its shader scan is published (ShaderLibs.layerInputs), nor
     * one whose layer has no folder it can be built in (ShaderLibs.layerWritable: the host would have no layer and an empty library, so nothing would be drawn)
     */
    public static boolean shadersOnDemand(File dir, String titleId, String gameEnv) {
        Profile p = profileFor(dir, titleId);
        return p != null && ShaderLibs.layerInputs(p.generated, p.shaderInputs) && ShaderLibs.onDemand(dir, titleId, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI, gameEnv)
                && ShaderLibs.layerWritable(dir, ShaderLibs.tempOf(titleId));
    }

    /** {@link #libraryProblem} as Play sees it: null also when the shaders are built while the game runs ({@link #shadersOnDemand}) */
    public static String libraryBlock(File dir, String titleId, String gameEnv) {
        String lp = libraryProblem(dir, titleId);
        return lp != null && shadersOnDemand(dir, titleId, gameEnv) ? null : lp;
    }

    /**
     * What keeps a finished pack step from being done, null when nothing does: this APK's shader library is missing ({@link #libraryProblem}). A code-only job makes none, so
     * it is done as long as the game plays without it: on demand, or on the older library of the pack (the code update by itself after an app update that has a new shader
     * translator; it was refused and the game's card said "Could not prepare", 2026-12-23)
     */
    public static String finishProblem(File dir, String titleId, boolean codeOnly, String gameEnv) {
        String lp = codeOnly ? libraryBlock(dir, titleId, gameEnv) : libraryProblem(dir, titleId);
        return lp != null && codeOnly && playableLibrary(dir, titleId) != null ? null : lp;
    }

    /** The whole library of another version the host can play although this version's is there too (PackCheck.olderWhileBuilding), null when none */
    public static File olderLibrary(File dir, String titleId) {
        return ShaderLibs.playable(dir, titleId, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI, true);
    }

    /** In the pack while prepare/pack/pack_android.py replaces its code (swap_in: only renames, once every module is rewritten beside the old code) */
    static final String SWAPPING = ".swapping";

    public static boolean swapping(File dir) { return new File(dir, SWAPPING).exists(); }

    /**
     * The first module whose code is unfinished: the code is being replaced now or was cut short in it (SWAPPING), or its &lt;module&gt;.android.key is missing
     * (removed before its files go in and written last), so its patched.bin and tables may be of two rewrites. null when every module is whole: also while a new
     * rewrite is made, which leaves this code alone until it is complete
     */
    public String unfinishedModule() {
        if (modules.length > 0 && swapping(dir)) return modules[0];
        for (String m : modules) if (!new File(dir, m + ".android.key").isFile()) return m;
        return null;
    }

    /** Whether the pack's code is a 32-bit game's: the translator says so in the first line of its tables (arm32_xlate.c) */
    static boolean is32Bit(File dir) {
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(new File(dir, "main.fixups.tsv")))) {
            return "# ARCH\t32".equals(r.readLine());
        } catch (IOException e) {
            return false;   // no code there: other checks say so
        }
    }

    /**
     * What the game is known to start without, for the player: files its scan could not read, whose shaders the layer builds if the game hands them over, and shaders that could
     * not be translated, which stay missing; and that a 32-bit game may not work. null when there is nothing to say
     */
    public static String incomplete(File dir, String titleId) {
        Profile p = profileFor(dir, titleId);
        File lib = libraryOf(dir) != null ? libraryOf(dir) : playableLibrary(dir, titleId);
        int files = p == null ? 0 : p.unreadable, shaders = lib == null ? 0 : ShaderLibs.failed(lib);
        String missing = files == 0 ? null : Words.s("prepare_unread_files", "Files setup couldn't read: %1$d. Their graphics may still be built as you play.", files);
        if (shaders > 0) {
            String failed = Words.s("prepare_incomplete", "Shaders that couldn't be converted: %1$d. Parts of the picture may be missing.", shaders);
            missing = missing == null ? failed : missing + " " + failed;
        }
        if (!is32Bit(dir)) return missing;
        return Words.s("prepare_32bit", "This is a 32-bit game. Support for these is new and experimental: it may not start, look wrong or stop.") + (missing == null ? "" : " " + missing);
    }

    /** Why the shaders {@link #incomplete} counts were not converted, for the log ({@link ShaderFailures}) */
    public static List<String> notConverted(File dir, String titleId) {
        File lib = libraryOf(dir) != null ? libraryOf(dir) : playableLibrary(dir, titleId);
        return lib == null ? new ArrayList<>() : ShaderFailures.lines(new File(lib.getParentFile(), "failed.tsv"));
    }

    /** Whether the search left files of this game out: it plays, but is not called ready */
    public static boolean filesMissing(File dir, String titleId) {
        Profile p = profileFor(dir, titleId);
        return p != null && p.unreadable > 0;
    }

    /** The library versions a pack folder holds (shaders/v-<V>/dmsh_vk.lib) */
    public static List<String> libraryVersions(File dir) {
        List<String> out = new ArrayList<>();
        File[] l = new File(dir, "shaders").listFiles(f -> f.getName().startsWith("v-") && new File(f, "dmsh_vk.lib").isFile());
        if (l != null) for (File f : l) out.add(f.getName().substring(2));
        return out;
    }

    /** Why the game (titleId) would draw nothing with this pack folder, in one sentence; null when it has this APK's shader library built from that game's profile */
    public static String libraryProblem(File dir, String titleId) {
        Profile prof = profileFor(dir, titleId);
        Profile title = Profile.of(titleId);
        if (title != null && title.generated && (prof == null || prof.shaderInputs.isEmpty()))
            return Words.s("prepare_generated_split_missing", "Preparing this version is not complete. Prepare the game again.");
        if (prof != null && prof.noShaders) return null;
        String inputs = prof == null ? "unknown" : prof.shaderInputs;
        File lib = libraryOf(dir);
        if (lib != null && prof != null && prof.generated) {
            ShaderLibs.Header header = ShaderLibs.header(lib);
            String error = ShaderLibs.importProblem(header, lib.length(), titleId, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI, prof.shaderInputs);
            if (error != null) return error;
            if (!BuildConfig.NX_DMSH_VK_CHAIN.equals(header.vkChain)) return "The shader library belongs to another tool version.";
            if (header.entryCount + ShaderLibs.failed(lib) < prof.shaderTotal) return "The shader library is missing entries from this build's scan.";
            return null;
        }
        if (lib != null) {
            // Current only with the stamp of this APK's profile inputs, as pack_android.py's library_current asks: a library built from other shader tables
            // loads but lacks or misplaces shaders, and the pack step would refuse to take it
            if ("unknown".equals(inputs)) return null;
            Map<String, String> st = new LinkedHashMap<>();
            try {
                for (String l : Files.readAllLines(new File(lib.getParentFile(), "inputs.tsv").toPath(), StandardCharsets.UTF_8)) {
                    int t = l.indexOf('\t');
                    if (t > 0 && !l.startsWith("#")) st.put(l.substring(0, t), l.substring(t + 1).trim());
                }
            } catch (IOException e) {
                // no inputs.tsv (a library copied by hand): the library's own header carries the game and the inputs (dmsh_abi_vk.h: 16 bytes at 40 and 56)
                try (java.io.RandomAccessFile r = new java.io.RandomAccessFile(lib, "r")) {
                    byte[] h = new byte[72];
                    r.readFully(h);
                    st.put("inputs", new String(h, 56, 16, StandardCharsets.US_ASCII).replace("\0", "").trim());
                } catch (IOException e2) {
                    return "The pack's shader library (" + lib + ") cannot be read: " + e2.getMessage();
                }
            }
            if (inputs.equals(st.get("inputs"))) return null;
            return "The pack's shader library was built from other shader tables (inputs " + st.get("inputs") + ") than this app's (" + inputs
                    + "): its shaders need making again.";
        }
        List<String> have = libraryVersions(dir);
        String need = BuildConfig.NX_DMSH_VK_CHAIN;
        if (have.isEmpty()) return "The pack folder " + dir + " has no shader library: this app needs shaders/v-" + need + "/dmsh_vk.lib in it.";
        return "The pack folder " + dir + " has the shader library version " + String.join(", ", have) + ", but this app needs version " + need + " (shaders/v-" + need + "/dmsh_vk.lib).";
    }

    private static String one(Map<String, List<String>> rows, String key) throws IOException {
        List<String> v = rows.get(key);
        if (v == null || v.isEmpty()) throw new IOException("pack.tsv has no " + key);
        return v.get(0);
    }

    public static Pack read(File dir) throws IOException {
        File f = new File(dir, "pack.tsv");
        if (!f.isFile()) throw new IOException(dir + " has no pack.tsv");
        Map<String, List<String>> rows = new LinkedHashMap<>();
        for (String line : Files.readAllLines(f.toPath(), StandardCharsets.UTF_8)) {
            int t = line.indexOf('\t');
            if (t > 0) rows.computeIfAbsent(line.substring(0, t), k -> new ArrayList<>()).add(line.substring(t + 1));
        }
        try { return new Pack(dir, rows); }
        catch (IllegalArgumentException e) { throw new IOException(f + " is damaged: " + e.getMessage(), e); }   // (a number that is none)
    }

    /**
     * Whether a game folder or .nup is a whole dump Prepare can start from (DumpCheck then checks it fully against the profile's builds): a version with its own
     * exefs/main and main.npdm and a RomFS with files (its own or the base's), in any of the three layouts (DumpLayout: the base alone, such as Mario Kart World
     * 1.8.0, an update alone that carries the whole game, or both). One version's folder (exefs/, romfs/ at its top) is not one: it needs a pack made elsewhere.
     */
    public static boolean isDump(File dir) { return DumpLayout.preparable(dir); }

    /** The title ID of a game: a folder's main.npdm (npdmOf), or a .nup's (Nup.programId). The IOException's message says what is wrong in a sentence */
    public static String titleIdOf(File game) throws IOException {
        if (Nup.isNup(game)) {
            try {
                Nup n = Nup.open(game);
                if (n.base() == null && n.newest() == null && game.getName().endsWith(Nup.EXT_NSP))
                    throw new Nsp.Refused(Nsp.DLC_ONLY, game.getName() + " has neither a base package nor an update");
                return n.programId();
            } catch (Nsp.Refused e) {
                throw new Nsp.Refused(e.plain, game.getName() + " cannot be used: " + e.getMessage(), e);
            } catch (IOException e) {
                throw new IOException(game.getName() + " cannot be used: " + e.getMessage(), e);
            }
        }
        DumpLayout.Split pair = DumpLayout.Split.from(game);
        if (pair != null) {
            DumpLayout.Found found = DumpLayout.find(game, false);
            if (found.error != null) throw new IOException(found.error);
            return found.titleId;
        }
        File npdm = npdmOf(game);
        if (npdm == null) throw new IOException(game + " has no main.npdm (base/exefs/, updates/<version>/exefs/ or exefs/).");
        return Npdm.programId(npdm);
    }

    /**
     * The title a game's card is for: the dump's own (program 0, titleIdOf) when this APK runs it, else the first program n &gt; 0 of the dump this APK runs (a
     * Switch 2 Edition's program 1 beside a game the APK does not have: DumpLayout.programDir, its main.npdm's ID matching the profile), else the dump's own, so
     * Profile.missing says what is wrong (a Switch 1-only dump of a game whose Edition this APK runs: the dump lacks program 1). A card of program n plays it
     * with its own pack and the application's save (pack.tsv's application row), and has no edition switch (Edition.offered)
     */
    public static String playableIdOf(File game) throws IOException {
        String id = titleIdOf(game);
        // A registered generic Switch base must not displace a named Switch 2 Edition in another dump.
        Profile base = Profile.of(id);
        if (base != null && (!base.generated || Profile.switch2(id))) return id;
        for (Profile p : Profile.otherPrograms(id)) {
            // Keep both editions on the original's card when the generic host can run the Switch base of a paired NUP.
            if (p.titleId.equals(DumpLayout.programId(game, Profile.program(p.titleId))))
                return Nup.isNup(game) && Profile.canGenerate(id) ? id : p.titleId;
        }
        return id;
    }

    /** The game folder's main.npdm: a dump's (base/exefs, else the newest update's: an update-only dump) or one version's files' (exefs/). null when it is none of these */
    public static File npdmOf(File game) {
        for (File f : new File[] {new File(DumpLayout.root(new File(game, "base")), "exefs/main.npdm"), new File(game, "exefs/main.npdm")}) if (f.isFile()) return f;
        long v = DumpLayout.newest(game);   // an update-only dump: the newest update's (an update's NPDM carries the base's program ID)
        File f = v > 0 ? new File(DumpLayout.dir(game, v), "exefs/main.npdm") : null;
        return f != null && f.isFile() ? f : null;
    }

    /** Where a pack for this game folder usually is: <game>/../<id>-work/android-pack, or a pack folder inside the game folder. null when none is found */
    public static File find(File game, String titleId) {
        List<File> c = new ArrayList<>();
        File parent = game.getParentFile();
        if (parent != null) c.add(new File(parent, titleId + "-work/android-pack"));
        c.add(new File(game, "android-pack"));
        c.add(new File(game, titleId + "-work/android-pack"));
        File[] subs = game.listFiles(File::isDirectory);
        if (subs != null) for (File s : subs) c.add(s);
        for (File d : c) if (new File(d, "pack.tsv").isFile()) return d;
        return null;
    }

    /** The RomFS folder the host mounts: the one pack.tsv names, else the same program's of the pack's version, else the game folder's romfs/, else the newest updates/<version>/romfs */
    public File romfs(File game) {
        DumpLayout.Split pair = DumpLayout.Split.from(game);
        if (pair != null) {
            File index = new File(dir, "split.romfs");
            return program == 0 && titleId.equals(pair.title) && version.equals(String.valueOf(pair.version))
                    && romfsRel.equals(pair.first.getName() + "/romfs") && index.isFile() ? index : null;
        }
        File f = new File(game, romfsRel);
        if (f.isDirectory()) return f;
        File own = program > 0 ? DumpLayout.programDir(game, program) : null;   // moved into another layout: a newer update's data can hold modules this pack has no code for
        f = program == 0 ? new File(DumpLayout.path(game, BuildCheck.parse(version), "romfs")) : own == null ? f : new File(own, "romfs");
        if (f.isDirectory()) return f;
        f = new File(game, "romfs");
        if (f.isDirectory()) return f;
        File[] ups = new File(game, "updates").listFiles(File::isDirectory);
        File best = null;
        if (ups != null) for (File u : ups) {
            if (!u.getName().matches("\\d+") || !new File(DumpLayout.root(u), "romfs").isDirectory()) continue;
            if (best == null || Long.parseLong(u.getName()) > Long.parseLong(best.getName())) best = u;
        }
        if (best != null) return new File(DumpLayout.root(best), "romfs");
        f = new File(DumpLayout.root(new File(game, "base")), "romfs");   // an update without a RomFS of its own: the base's (DumpLayout)
        return f.isDirectory() ? f : null;
    }

    /**
     * The host's DM_ROMFS for a game: a folder's RomFS folder (romfs), or for a .nup the package pack.tsv's romfs names, applied to this .nup:
     * &lt;the .nup's absolute path&gt;:&lt;selector&gt;/romfs (NUP.md). The selector is pack.tsv's ({@code <name>.nup:update/<v>/romfs}; its file name is not used,
     * so a renamed .nup still plays), or, for a pack made from a folder, the pack's version's package (update/&lt;version&gt;, base for 0). null when the .nup has
     * no such package or it has no RomFS; IOException when the .nup cannot be read
     */
    public String romfsPath(File game) throws IOException {
        String gv = gameVersion(game);
        if (program == 0 && !gv.equals(version)) {   // (a program pack's RomFS is its own program/<n> folder's, whatever program 0's versions are) the pack's build under another version of this dump: that version's RomFS (its own, else the base's), as Prepare would pack it
            long v = Long.parseLong(gv);
            if (!DumpLayout.hasRomfs(game, v)) return null;
            return DumpLayout.path(game, v, "romfs");
        }
        if (!Nup.isNup(game)) {
            File f = romfs(game);
            return f == null ? null : f.getPath();
        }
        String sel = romfsSelector();
        File holder = Nup.holder(game, sel);   // the version may be an NSP of its own beside the game's
        Nup n = Nup.open(holder);
        Nup.Pkg p = n.find(sel);
        if (p != null && p.romfsDir == Nup.NONE && sel.startsWith("update/")) {   // an update without a RomFS of its own: the base's (DumpLayout)
            sel = DumpLayout.selector(game, p.version, true);
            holder = Nup.holder(game, sel);
            n = Nup.open(holder);
            p = n.find(sel);
        }
        if (p == null || p.romfsDir == Nup.NONE) return null;
        return Nup.spec(holder, sel, "romfs");
    }

    /**
     * The version of a game (folder or .nup) that holds this pack's build: the newest whose modules have the pack's build IDs (DumpLayout.versionWith), else the
     * pack's own version. A dump may keep the same build under another version number (Mario Kart World "1.8.1" with 1.8.0's code): identical build IDs are
     * identical code, so the pack plays it as it is; another build is not found here, and BuildCheck refuses it
     */
    public String gameVersion(File game) {
        if (program > 0) return programSelector();   // a program pack: its program/<n> folder (BuildCheck.module reads it), not one of program 0's versions
        // A pack made from its game's own files stays with its version while the dump has it: a newer one with the same build IDs can load other modules from its RomFS
        if (!sourceBuilds.isEmpty() && DumpLayout.ids(game, BuildCheck.parse(version), BuildCheck.builds(this)) != null) return version;
        long v = DumpLayout.versionWith(game, BuildCheck.builds(this));
        return v >= 0 ? String.valueOf(v) : version;
    }

    /** The package of a .nup game's RomFS: pack.tsv's romfs selector when it names a .nup package, else the pack's version's */
    public String romfsSelector() {
        if (program > 0) return programSelector();
        Nup.Ref r;
        try {
            r = Nup.parse(romfsRel);
        } catch (IllegalArgumentException e) {
            r = null;
        }
        if (r != null && r.selector != null) return r.selector;
        long v;
        try { v = Long.parseLong(version); } catch (NumberFormatException e) { v = 0; }
        return Nup.versionSelector(v);
    }

    /** Whether a .nup has the addon the host would pick for an index: the low 12 bits of its title ID (NUP.md), with a RomFS (nup_image.h skips one without) */
    static boolean hasAddon(File nup, int index) {
        try {
            for (Nup.Pkg p : Nup.open(nup).of(Nup.ADDON)) if ((p.titleId & 0xFFF) == index && p.romfsDir != Nup.NONE) return true;
        } catch (IOException e) {
            // unreadable: not this .nup
        }
        return false;
    }

    /**
     * The links GameActivity makes in DM_AOC_DIR (hle_fs.c aoc_dir), link name → target. A folder game: &lt;index&gt; → its DLC's RomFS folder in the game
     * folder, for each aoc row whose folder is there (as before). A .nup game: &lt;index&gt;.nup → a .nup file (the host picks the addon package by the index,
     * NUP.md), for each aoc row: the game's own .nup when it has that addon, else the .nup the row names (relative to the folder holding the game) when it is
     * there and has it, else no link: the game runs without that DLC, and skipped (when not null) gets a line naming it. The game's own .nup used to be linked
     * for a row it had no addon for (a pack made from a folder, or from another .nup with the DLC): the host reported the DLC as owned and stopped at its
     * mount (Forgejo #30, docs/reference/packing.md)
     */
    /** Makes a symbolic link (GameActivity: Os.symlink, its errno in the message; the JVM tests: Files.createSymbolicLink) */
    public interface Linker { void link(String target, String path) throws IOException; }

    /**
     * Makes the links of aocLinks in dir, after removing what an earlier run left there. Each target goes through target (a .nup used where it is: fd:&lt;n&gt;/&lt;name&gt;).
     * Returns one line for each link that could not be made (the game then runs without that DLC): the launcher logs each one as a [RED] line
     */
    public static List<String> makeAocLinks(File dir, Map<String, String> links, java.util.function.UnaryOperator<String> target, Linker linker) {
        List<String> failed = new ArrayList<>();
        File[] old = dir.listFiles();
        if (old != null) for (File f : old) if (!f.delete()) failed.add("cannot remove " + f + " (left from an earlier run)");
        for (Map.Entry<String, String> e : links.entrySet()) {
            String to = target.apply(e.getValue()), at = new File(dir, e.getKey()).getPath();
            try { linker.link(to, at); } catch (IOException ex) { failed.add("cannot link " + at + " -> " + to + ": " + ex.getMessage()); }
        }
        return failed;
    }

    /** Removes a folder of links (its entries, never what they point to; it holds no subfolders), then the folder; nothing when it is not there */
    public static void removeDir(File dir) {
        File[] l = dir.listFiles();
        if (l != null) for (File f : l) f.delete();
        dir.delete();
    }

    Map<String, String> aocLinks(File game) { return aocLinks(game, null); }

    public Map<String, String> aocLinks(File game, List<String> skipped) {
        Map<String, String> out = new LinkedHashMap<>();
        boolean nup = Nup.isNup(game);
        for (Map.Entry<Integer, String> e : aoc.entrySet()) {
            if (!nup) {
                File target = new File(game, e.getValue());
                if (target.isDirectory()) out.put(String.valueOf(e.getKey()), target.getPath());
                else if (skipped != null) skipped.add("add-on " + e.getKey() + ": no folder " + e.getValue() + " in " + game.getName() + ": the game runs without it");
                continue;
            }
            File target = hasAddon(game, e.getKey()) ? game.getAbsoluteFile() : null;
            if (target == null) {   // an NSP game's DLC are NSPs beside it: any of them that holds the add-on
                for (Nup c : Nup.companions(game)) if (hasAddon(c.file, e.getKey())) { target = c.file.getAbsoluteFile(); break; }
            }
            if (target == null) {
                try {
                    Nup.Ref r = Nup.parse(e.getValue());
                    File parent = game.getAbsoluteFile().getParentFile(), other = r == null || parent == null ? null : new File(parent, r.path);
                    if (other != null && Nup.isNup(other) && other.isFile() && hasAddon(other, e.getKey())) target = other;
                } catch (IllegalArgumentException ex) {
                    // not a .nup name: only the game's own, which has not got it
                }
            }
            if (target != null) out.put(e.getKey() + (target.getName().endsWith(Nup.EXT_NSP) ? Nup.EXT_NSP : Nup.EXT), target.getPath());
            else if (skipped != null) skipped.add("add-on " + e.getKey() + " (pack.tsv aoc row " + e.getValue() + ") is in neither " + game.getName() + " nor the .nup the row names: the game runs without it");
        }
        if (nup) addedAfter(game, out);
        return out;
    }

    /**
     * The add-ons the game's .nup or the .nup / NSP files beside it hold that pack.tsv has no aoc row for (Prepare writes the rows from what it finds, once: a DLC put
     * beside the game after Prepare had a Storage entry, and no link, so the game saw no DLC until Prepare ran again, Forgejo #410). Linked as the rows' are (the game's
     * own .nup first, else the first companion that holds the index); an index with a row is left to its row. Add-ons of this game only (title ID = the game's + 0x1000 + index)
     */
    private void addedAfter(File game, Map<String, String> out) {
        long app;
        try { app = Long.parseUnsignedLong(Nup.open(game).programId(), 16); } catch (IOException | RuntimeException e) { return; }
        List<File> files = new ArrayList<>();
        files.add(game.getAbsoluteFile());
        for (Nup c : Nup.companions(game)) files.add(c.file.getAbsoluteFile());
        for (File f : files) {
            try {
                for (Nup.Pkg p : Nup.open(f).of(Nup.ADDON)) {
                    long idx = p.titleId - app - 0x1000;
                    if (idx <= 0 || idx > 2000 || p.romfsDir == Nup.NONE || aoc.containsKey((int) idx)) continue;
                    String key = idx + (f.getName().endsWith(Nup.EXT_NSP) ? Nup.EXT_NSP : Nup.EXT);
                    if (!out.containsKey(idx + Nup.EXT) && !out.containsKey(idx + Nup.EXT_NSP)) out.put(key, f.getPath());
                }
            } catch (IOException | RuntimeException e) {
                // unreadable: not this game's add-on
            }
        }
    }
}
