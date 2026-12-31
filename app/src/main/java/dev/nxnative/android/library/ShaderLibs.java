package dev.nxnative.android.library;

import dev.nxnative.android.base.Words;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.TreeSet;

/**
 * The shader libraries of a pack folder (shaders/v-&lt;V&gt;/dmsh_vk.lib) as the launcher sees them (platform/android/SHADERS.md):
 * <ul>
 * <li>{@link #playable}: a library of another version the host plays while this version's library is being made: its header names the game and carries this APK's
 * library version (DM_LIBRARY_VERSION), the rule of the host's own choice (vka_shader.c lib_load, vka_shlib_check); the newest such one, as the host takes it.</li>
 * <li>{@link #minutes}: the time a shader update takes on the phone.</li>
 * <li>{@link #selection}: the shaders Prepare builds for a profile with a selected set (shader_seen.tsv), not every shader of its map.</li>
 * </ul>
 * No Android classes: the JVM test (app/src/jvmtest ShaderLibsJvmTest, app/tests/test_shader_library.py) runs it on the Mac.
 */
public final class ShaderLibs {
    private ShaderLibs() {}

    static final int MAGIC = 0x4B56534D;   // dmsh_abi_vk.h DMSH_VK_LIB_MAGIC, DMSH_VK_LIB_VERSION
    static final int VERSION = 1;

    /** What the launcher reads of a library's header (dmsh_vk_header: shaders at 24, game at 40, inputs at 56, abi at 116, 12 characters) */
    public static final class Header {
        public String vkChain, game, inputs, abi;
        public long entryCount, entryOff, blobOff, blobSize;   // dmsh_vk_header at 72, 76, 96, 104: where the entries and the blob end (importProblem: a file cut short)
        long bindCount, bindOff, modCount, modOff;      // at 80, 84, 88, 92: the binding and module tables (structureProblem)
    }

    private static long u32(byte[] h, int o) { return (h[o] & 0xffL) | (h[o + 1] & 0xffL) << 8 | (h[o + 2] & 0xffL) << 16 | (h[o + 3] & 0xffL) << 24; }
    private static long u64(byte[] h, int o) { return u32(h, o) | u32(h, o + 4) << 32; }

    private static String text(byte[] h, int off, int n) {
        int e = off;
        while (e < off + n && h[e] != 0) e++;
        return new String(h, off, e - off, StandardCharsets.US_ASCII);
    }

    /** The header of a library file; null when it is not one this app reads (short, another magic or format) */
    public static Header header(File lib) {
        byte[] h = new byte[128];
        try (RandomAccessFile f = new RandomAccessFile(lib, "r")) {
            f.readFully(h);
        } catch (IOException e) {
            return null;
        }
        int magic = (h[0] & 0xff) | (h[1] & 0xff) << 8 | (h[2] & 0xff) << 16 | (h[3] & 0xff) << 24, version = (h[4] & 0xff) | (h[5] & 0xff) << 8 | (h[6] & 0xff) << 16 | (h[7] & 0xff) << 24;
        if (magic != MAGIC || version != VERSION) return null;
        Header r = new Header();
        r.vkChain = text(h, 24, 16);
        r.game = text(h, 40, 16);
        r.inputs = text(h, 56, 16);
        r.entryCount = u32(h, 72);
        r.entryOff = u32(h, 76);
        r.bindCount = u32(h, 80);
        r.bindOff = u32(h, 84);
        r.modCount = u32(h, 88);
        r.modOff = u32(h, 92);
        r.blobOff = u64(h, 96);
        r.blobSize = u64(h, 104);
        String a = text(h, 116, 12);
        r.abi = a.matches("[0-9a-f]{12}") ? a : "";   // zero in a library made before the field: played by its own version only
        return r;
    }

    // Android can report whole seconds. Match lib_load even when directory order differs.
    private static boolean newer(File lib, File best) {
        if (best == null) return true;
        long a = Math.floorDiv(lib.lastModified(), 1000L), b = Math.floorDiv(best.lastModified(), 1000L);
        return a > b || (a == b && lib.getPath().compareTo(best.getPath()) > 0);
    }

    /** The v-&lt;V&gt; folders of a pack folder that hold a library */
    private static File[] libraries(File packDir) {
        File[] l = new File(packDir, "shaders").listFiles(f -> f.getName().startsWith("v-") && new File(f, "dmsh_vk.lib").isFile());
        return l == null ? new File[0] : l;
    }

    /**
     * The library of another version than current the host plays (the newest one whose header names titleId and carries abi), null when none. current: this APK's shaders version
     * (its own library is the launcher's usual check, not this one); abi: its library version
     */
    public static File playable(File packDir, String titleId, String current, String abi) { return playable(packDir, titleId, current, abi, false); }

    /** A generated profile names the exact scan for this build. Only accept the library the host
     * will actually select, and never another update's scan, a partial set or a sampled copy. */
    public static File playableScan(File packDir, String titleId, String current, String abi, String inputs, int total) {
        if (total <= 0 || inputs == null || !inputs.matches("[0-9a-f]{12}")) return null;
        File lib = playable(packDir, titleId, current, abi, true);
        return scanToken(lib, titleId, current, abi, inputs, total) == null ? null : lib;
    }

    /** Only for a whole library already selected by playable or hostLibrary. Never stamps the library. */
    public static String scanToken(File lib, String titleId, String current, String abi, String inputs, int total) {
        if (lib == null || total <= 0 || inputs == null || !inputs.matches("[0-9a-f]{12}")
                || new File(lib.getParentFile(), KEEP_FILE).exists()) return null;
        Header h = header(lib);
        if (h == null || current.equals(h.vkChain) || !inputs.equals(h.inputs) || h.entryCount + failed(lib) != total
                || !lib.getParentFile().getName().equals("v-" + h.vkChain)) return null;
        return importProblem(h, lib.length(), titleId, current, abi, inputs) == null
                ? h.vkChain + ":" + inputs + ":" + h.entryCount : null;
    }

    /** The shaders a library was written without because they did not build (vk_android_build.py DMSH_VK_PARTIAL): the rows of failed.tsv beside it, 0 when it has none */
    public static int failed(File lib) {
        try { return Files.readAllLines(new File(lib.getParentFile(), "failed.tsv").toPath(), StandardCharsets.UTF_8).size(); }
        catch (IOException e) { return 0; }
    }

    /**
     * Whether the pack holds this version's library with every one of total shaders, made from these shader tables: translating them again gives the same. Told by the library's
     * own header, so also for a pack whose pack.tsv a sudden restart took
     */
    public static boolean current(File packDir, String titleId, String chain, String abi, String inputs, int total) {
        File lib = new File(packDir, "shaders/v-" + chain + "/dmsh_vk.lib");
        if (inputs == null || !inputs.matches("[0-9a-f]{12}") || total <= 0 || !lib.isFile()) return false;
        Header h = header(lib);
        return importProblem(h, lib.length(), titleId, chain, abi, inputs) == null && chain.equals(h.vkChain) && h.entryCount >= total && failed(lib) == 0;
    }

    /** whole: only libraries the host takes as whole ({@link #structureProblem}), as lib_load goes past a damaged one */
    public static File playable(File packDir, String titleId, String current, String abi, boolean whole) {
        if (abi == null || !abi.matches("[0-9a-f]{12}")) return null;
        File best = null;
        for (File d : libraries(packDir)) {
            if (d.getName().equals("v-" + current)) continue;
            File lib = new File(d, "dmsh_vk.lib");
            Header h = header(lib);
            if (h == null || !titleId.equals(h.game) || whole && structureProblem(lib) != null) continue;
            if (abi.equals(h.abi) && newer(lib, best)) best = lib;
        }
        return best;
    }

    private static final java.util.regex.Pattern LAYER_TITLE = java.util.regex.Pattern.compile("(?:01|04)[0-9a-fA-F]{14}");

    /** The largest set a first Prepare translates whole before the game may start: minutes on a phone. Metroid Prime 4's 259,989 would take more than ten hours on a Thor */
    static final int WHOLE_SET_MAX = 3000;

    /** A first Prepare of a game with no bundled profile ends after its shader scan when the set is larger than that: the layer then builds what the game asks for */
    public static boolean startsBeforeWholeSet(boolean covered, boolean firstPrepare, int total) { return covered && firstPrepare && total > WHOLE_SET_MAX; }

    /** Whether the layer has the tables it builds with: a bundled profile's, or the ones a generated profile's scan published (LayerService) */
    public static boolean layerInputs(boolean generated, String inputs) { return !generated || inputs != null && !inputs.isEmpty(); }

    /** The host captures NVN1 and NVN2 programs. The platform byte is available before the first program is submitted. */
    public static boolean layerCovers(String titleId, String gameEnv) {
        if (titleId == null || !LAYER_TITLE.matcher(titleId).matches()) return false;
        return gameEnv == null || !java.util.regex.Pattern.compile("(^|[\\s;,])DM_VK_LAYER\\s*=\\s*0\\s*($|[\\s;,])").matcher(gameEnv).find();
    }

    /**
     * The older library whose missing update is optional, null when it is not (the card with its button): the
     * library the host plays ({@link #playable}) made from the profile's own inputs
     * (inputs: Profile.shaderInputs; other tables change what a key's entry holds, which the layer cannot see), and a layer that covers what it lacks ({@link #layerCovers}).
     * What the older library holds plays as it did; only a shader it lacks is built, while the game runs
     */
    public static File optionalUpdate(File packDir, String titleId, String current, String abi, String inputs, String gameEnv) {
        if (inputs == null || !layerCovers(titleId, gameEnv)) return null;
        File f = playable(packDir, titleId, current, abi);
        Header h = f == null ? null : header(f);
        return h != null && inputs.equals(h.inputs) ? f : null;
    }

    /**
     * Whether the game starts with no shader library to play on and builds its shaders as it plays: this version's library is not in the pack (one made from other tables
     * is, and the host loads that one), and no older library of the host's library version plays ({@link #playable}), and the shader
     * layer covers the game ({@link #layerCovers}). The launcher then does not hold Play back: the card says "Ready" and Prepare shaders is an
     * optional second action (platform/android/SHADERS.md "Shaders the library lacks"). A game the layer does not cover keeps the blocking "Shaders needed". abi: as {@link #playable}
     */
    public static boolean onDemand(File packDir, String titleId, String current, String abi, String gameEnv) {
        if (!layerCovers(titleId, gameEnv) || new File(packDir, "shaders/v-" + current + "/dmsh_vk.lib").isFile()) return false;
        return playable(packDir, titleId, current, abi) == null;
    }

    /**
     * The library the host plays for a game (vka_shader.c lib_load's order): this version's, else the newest older one of the host's library version ({@link #playable}); null when there is none (the game plays on the shader layer alone). LayerGuard.dropCovered reads its keys, so a
     * library is taken only when the host would take it: its header of this game and its tables and blob inside the file ({@link #structureProblem}, vka_shlib_check). A library
     * cut short is refused by the host, which then goes on to the next one or plays an empty one with the layer: trusting it here would drop requests nothing builds
     */
    public static File hostLibrary(File packDir, String titleId, String current, String abi) {
        File own = new File(packDir, "shaders/v-" + current + "/dmsh_vk.lib");
        if (own.isFile() && whole(own, titleId)) return own;
        return playable(packDir, titleId, current, abi, true);
    }

    /** Whether a library file is of titleId and whole as the host checks it ({@link #structureProblem}) */
    static boolean whole(File lib, String titleId) {
        Header h = header(lib);
        return h != null && (titleId == null || titleId.equals(h.game)) && structureProblem(lib) == null;
    }

    /**
     * What makes the host refuse a library file as damaged (vka_shlib_check's structural checks, after the version and game: dmsh_abi_vk.h), null when it has none: the entry,
     * binding and module tables inside the file and 8-byte aligned, the blob inside the file, then each entry (sorted by key, its bindings and modules inside their tables, at
     * least one module, its c1 bytes inside the blob, a known stage) and each module (inside the blob, a known codec, a SPIR-V size the host takes). Reads the tables once,
     * front to back (a few MB for the biggest libraries)
     */
    static String structureProblem(File lib) { return structureProblem(lib, null); }

    private static String structureProblem(File lib, boolean[] stages) {
        Header h = header(lib);
        if (h == null) return "not a shader library this app reads";
        long size = lib.length();
        String t = tableProblem(h, size);
        if (t != null) return t;
        try (RandomAccessFile f = new RandomAccessFile(lib, "r")) {
            byte[] e = new byte[64];
            java.io.DataInput in = new java.io.DataInputStream(new java.io.BufferedInputStream(new FileInputStream(f.getFD()), 1 << 16));
            f.seek(h.entryOff);
            long prev = 0;
            for (long i = 0; i < h.entryCount; i++) {
                in.readFully(e);
                long key = u64(e, 0);
                if (i > 0 && Long.compareUnsigned(key, prev) <= 0) return "entry " + i + " out of order";
                prev = key;
                int stage = e[16] & 0xff, mods = e[17] & 0xff;
                long mod = u32(e, 20), bind = u32(e, 24), binds = (e[28] & 0xff) | (e[29] & 0xff) << 8;
                long c1 = u32(e, 44) | u32(e, 56) << 32, c1len = u32(e, 48);
                if (bind + binds > h.bindCount) return "entry " + i + ": bindings past the table";
                if (mod + mods > h.modCount || mods == 0) return "entry " + i + ": modules past the table";
                if (c1 + c1len > h.blobSize || c1 < 0) return "entry " + i + ": c1 bytes past the blob";
                if (stage > STAGE_MS) return "entry " + i + ": stage " + stage;
                if (stages != null && stage >= 1 && stage <= 3) stages[0] = true;   // TCS, TES or GS
            }
            byte[] m = new byte[16];
            f.seek(h.modOff);
            in = new java.io.DataInputStream(new java.io.BufferedInputStream(new FileInputStream(f.getFD()), 1 << 16));
            for (long i = 0; i < h.modCount; i++) {
                in.readFully(m);
                long off = u32(m, 0) | ((m[14] & 0xffL) | (m[15] & 0xffL) << 8) << 32, n = u32(m, 4), stored = u32(m, 8);
                int codec = m[13] & 0xff;
                if (off + stored > h.blobSize) return "module " + i + " past the blob";
                if (codec != CODEC_RAW && codec != CODEC_ZSTD) return "module " + i + ": codec " + codec;
                if ((n & 3) != 0 || n < 20 || codec == CODEC_RAW && stored != n) return "module " + i + ": " + n + " bytes of SPIR-V, " + stored + " stored";
            }
        } catch (IOException e) {
            return "cannot be read whole (" + e.getMessage() + ")";
        }
        return null;
    }

    /** dmsh_abi_vk.h DMSH_VK_STAGE_MS, DMSH_VK_CODEC_RAW, DMSH_VK_CODEC_ZSTD */
    static final int STAGE_MS = 7, CODEC_RAW = 0, CODEC_ZSTD = 1;

    /** The header's tables and blob against the file's size (vka_shlib_check): null when they are inside it */
    static String tableProblem(Header h, long size) {
        if (size < 128) return "shorter than the header";
        if (h.entryOff + h.entryCount * 64 > size || (h.entryOff & 7) != 0) return "entry table out of the file";
        if (h.bindOff + h.bindCount * 24 > size || (h.bindOff & 7) != 0) return "binding table out of the file";
        if (h.modOff + h.modCount * 16 > size || (h.modOff & 7) != 0) return "module table out of the file";
        if (h.blobOff < 0 || h.blobSize < 0 || h.blobOff > size || h.blobSize > size - h.blobOff) return "blob out of the file";
        return null;
    }

    /**
     * Why a file picked with Import a library (PackUi.importLibraryPick) cannot go into the game's pack, in a sentence; null when it can, into shaders/v-&lt;its vk_chain&gt;/.
     * It must be a library this app reads (h: {@link #header}, null when it is not one), of this game, of this APK's library version, with a version in its header, as long as its header says (size: the file's bytes), and, when it is of this APK's own version, made from the
     * profile's shader tables (inputs: Profile.shaderInputs; such a library would be loaded and draw wrong). A library without a library version is refused
     */
    public static String importProblem(Header h, long size, String titleId, String current, String abi, String inputs) {
        if (h == null || size < 128) return "That file is not a shader library this app reads (a dmsh_vk.lib).";
        if (!titleId.equals(h.game)) return "That shader library is for another game (" + (h.game.isEmpty() ? "none named" : h.game) + "), not this one (" + titleId + ").";
        if (!h.vkChain.matches("[0-9a-f]{12}")) return "That shader library has no version in its header.";
        if (h.abi.isEmpty()) return "That shader library was made before versioned shader libraries, so this app version cannot tell whether it draws right. Build it again with this app version's tools (library version " + current + ").";
        if (!h.abi.equals(abi)) return "That shader library was made by tools whose shaders this app version cannot play (ABI " + h.abi + "). Build it again with this app version's tools (library version " + current + ").";
        if (h.vkChain.equals(current) && inputs != null && !inputs.equals(h.inputs))
            return "That shader library was built from other shader tables (inputs " + h.inputs + ") than this app's (" + inputs + "). Build it again with this app version's tools.";
        if (h.entryCount == 0) return "That shader library has no shaders in it.";
        if (tableProblem(h, size) != null || h.blobOff < 128) return "That shader library is cut short or damaged (" + size + " bytes, its header says more).";
        return null;
    }

    /**
     * The app's external files folder (getExternalFilesDir, set by NxApp in every process): the games' temporary folders are its temp/&lt;title ID&gt; (DM_TEMP, as GameActivity
     * gives it to the host). null before NxApp ran (the JVM tests): the temporary folder is then not known
     */
    public static volatile File appFiles;

    /** A game's temporary folder (DM_TEMP), null when {@link #appFiles} is not known */
    public static File tempOf(String titleId) { File f = appFiles; return f == null ? null : new File(f, "temp/" + titleId); }

    /**
     * Whether the shader layer has a folder it can be built in, as LayerDir.resolve picks it and the host falls back: the pack's shaders/layer (LayerDir.NAME), else
     * &lt;temp&gt;/shader_layer (LayerDir.TEMP_NAME; temp null: not known, taken as writable, the host's own fallback). Nothing is made: a folder that is not there counts
     * when its nearest existing parent can be written. Without one the host has no layer, and a game with no library would draw nothing: the launcher then does not
     * treat it as one that builds its shaders as it plays (Pack.shadersOnDemand) and says why (ShaderState.Off.UNWRITABLE)
     */
    public static boolean layerWritable(File packDir, File temp) {
        if (canMake(new File(new File(packDir, "shaders"), "layer"))) return true;
        return temp == null || canMake(new File(temp, "shader_layer"));
    }

    /** Whether a folder is there and writable, or can be made: its nearest existing parent is a writable folder */
    static boolean canMake(File d) {
        File f = d.getAbsoluteFile();
        while (f != null && !f.exists()) f = f.getParentFile();
        return f != null && f.isDirectory() && f.canWrite();
    }

    private static final String UNKNOWN_TIME = "from a few minutes to over an hour";

    /**
     * The phone's time for a shaders step that translates n shaders, as "a-b" minutes. The whole step (files searched, shaders translated, graphics parts built) took 25 ms
     * a shader or less for small games and 55 ms for Mario Kart World (11,609 shaders, 10.7 min), but 147 ms for Ocarina of Time (42,850, 105 min: long compute shaders),
     * all on the Thor in Dev 740 to 750. The count alone cannot tell which kind a game is, so the range is wide
     */
    static int[] minutes(int n) {
        int lo = Math.max(1, (int) Math.round(n * 0.025 / 60)), hi = 1 + (int) Math.ceil(n * 0.150 / 60);
        return new int[] {lo, Math.max(hi, lo + 1)};
    }

    // ---- Sampled keep (platform/android/SHADERS.md "Sampled keep"; prepare/shaders/shader_sample.py decides, this class says when to ask and what it left) ----

    /** The marker a sample's acceptance leaves in the kept library's folder (shader_sample.py KEEP_FILE); the host reads it as "a kept library" (vka_shader.c lib_load) */
    static final String KEEP_FILE = "sampled-keep.json";
    public static final int SAMPLE_DEFAULT = 300;
    /** The quick check is ON unless the player's lines for the game switch it off (DM_SHADER_SAMPLE=0): a player's pack holds the whole library (some 40,000 shaders), so 300 sampled ones are cheap next to a full build or a layer that fills it again.
     *  (Its phone "hang" of 2026-11-16 was Android freezing a plain started service: it runs as a foreground service now, LayerService) */
    static final boolean SAMPLE_ON_BY_DEFAULT = true;

    /** Whether a library is one a sample kept (its folder holds the marker): its played shaders are verified by the layer, and requests it covers are not dropped (LayerGuard.dropCovered) */
    /** How this app's search finds the pairs of source-programs.tsv (shader_split.py SOURCE_PAIRS_RULE, the same number) */
    static final int PAIRS_RULE = 5;

    /** Whether the pairs beside the library were found by an older rule: its number is in source-programs.rule, which packs made before rule 3 lack */
    public static boolean pairsOld(File lib) {
        int rule;
        try { rule = Integer.parseInt(new String(Files.readAllBytes(new File(lib.getParentFile(), "source-programs.rule").toPath()), StandardCharsets.US_ASCII).trim()); }
        catch (IOException | NumberFormatException e) { return true; }
        if (rule != 4) return rule < PAIRS_RULE;
        // Rule 5 adds only programs with geometry or tessellation. Check the library before searching a dump again.
        boolean[] stages = {false};
        return structureProblem(lib, stages) == null && stages[0];
    }

    static boolean kept(File lib) { return lib != null && lib.getParentFile() != null && new File(lib.getParentFile(), KEEP_FILE).isFile(); }
    /**
     * Whether the layer verifies a kept library's played shaders: a sampled keep's, since a sample can miss a difference. A library kept through a known transition (the
     * marker's kind, {@link #knownRecord}) is this version's by the table's contract (differences with no visible effect that mix safely): the host plays its entries
     * whatever the layer holds and asks for none (vka_shader.c vka_prog_shaders, vka_layerreq.h vka_kept_layer_wins), so there is nothing to verify and the requests it
     * covers are dropped as a prepared library's are. Until 2026-11-21 it was verified too: in Kirby Air Riders the packer started in the game about once a minute from the
     * second minute on and was ended by the low-memory killer each time (some 400 MB each), so it verified nothing there
     * (docs/reference/memory.md "Shader modules kept after their pipelines"). A marker that cannot be read counts as a sampled keep's
     */
    public static boolean keptVerifies(File lib) {
        if (!kept(lib)) return false;
        try { return !new String(Files.readAllBytes(new File(lib.getParentFile(), KEEP_FILE).toPath()), StandardCharsets.UTF_8).contains("\"known-transition\""); }
        catch (IOException e) { return true; }
    }

    /** The sample size the player's lines for the game give (DM_SHADER_SAMPLE=&lt;n&gt;, 0 = no sampled keep), SAMPLE_DEFAULT without one */
    public static int sampleSize(String gameEnv) { return envInt(gameEnv, "DM_SHADER_SAMPLE", SAMPLE_ON_BY_DEFAULT ? SAMPLE_DEFAULT : 0); }

    /** How many of the sample come from the game's starter set (shader_sample.py --first; DM_SHADER_SAMPLE_FIRST=&lt;n&gt; in the game's lines), SAMPLE_FIRST_DEFAULT without one */
    public static final int SAMPLE_FIRST_DEFAULT = 200;
    public static int sampleFirst(String gameEnv) { return envInt(gameEnv, "DM_SHADER_SAMPLE_FIRST", SAMPLE_FIRST_DEFAULT); }

    /** The last NAME=&lt;digits&gt; of the lines, dflt without one */
    private static int envInt(String gameEnv, String name, int dflt) {
        if (gameEnv == null) return dflt;
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("(^|[\\s;,])" + name + "\\s*=\\s*(\\d{1,9})\\s*($|[\\s;,])").matcher(gameEnv);
        int n = dflt;
        while (m.find()) n = Integer.parseInt(m.group(2));
        return n;
    }

    /** The result file of a sample for this version (shader_sample.py result_path): shaders/.sample-&lt;current&gt;.json */
    public static File sampleResultFile(File packDir, String current) { return new File(packDir, "shaders/.sample-" + current + ".json"); }

    /** What the last sample for this version concluded about which older library: {"accepted"|"declined", the older version}, null when none ran. Plain reading of the small JSON file */
    static String[] sampleResult(File packDir, String current) {
        File f = sampleResultFile(packDir, current);
        if (!f.isFile() || f.length() > 4096) return null;
        try {
            String t = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
            java.util.regex.Matcher o = java.util.regex.Pattern.compile("\"old\"\\s*:\\s*\"([0-9a-f]{12})\"").matcher(t);
            if (!o.find()) return null;
            return new String[] {t.matches("(?s).*\"accepted\"\\s*:\\s*true.*") ? "accepted" : "declined", o.group(1)};
        } catch (IOException e) {
            return null;
        }
    }

    /**
     * Whether the library the host plays from the pack is this version's and one kept for it from an older chain (a known transition or a sampled keep): shaders/v-&lt;current&gt;/
     * dmsh_vk.lib, whole and of titleId as the host takes it ({@link #hostLibrary}'s first choice), its header of this version, its {@link #KEEP_FILE}, and this version's
     * sample result accepted ({@link #sampleResult}). Prepare's job counts its shader step as settled by it (Job.keptLibrarySettles). Reads the library's tables: not for every frame
     */
    static boolean keptFor(File packDir, String titleId, String current) {
        File own = new File(packDir, "shaders/v-" + current + "/dmsh_vk.lib");
        if (!own.isFile() || !kept(own)) return false;
        String[] r = sampleResult(packDir, current);
        if (r == null || !r[0].equals("accepted")) return false;
        Header h = header(own);
        return h != null && current.equals(h.vkChain) && whole(own, titleId);
    }

    /** Whether the library the game plays (playing: an older one, ShaderLibs.playable) is one this version's sample declined: its folder is v-&lt;old&gt; of a declined result, so its shaders are known to differ from this version's */
    public static boolean sampleDeclined(File packDir, File playing, String current) {
        String[] r = playing == null ? null : sampleResult(packDir, current);
        return r != null && r[0].equals("declined") && playing.getParentFile().getName().equals("v-" + r[1]);
    }

    /**
     * The older library a sample may keep as this version's, null when none (the update goes on as it did): the pack has no library of this version, the game's layer covers it
     * and an older library of this APK's own ABI and inputs plays ({@link #optionalUpdate}: the layer is what verifies the shaders played afterwards), the sample size is not 0
     * and no sample for this version has concluded about that older library yet (one that declined it is not asked again: the pack updates the other ways)
     */
    public static File sampleCandidate(File packDir, String titleId, String current, String abi, String inputs, String gameEnv) {
        if (sampleSize(gameEnv) <= 0 || new File(packDir, "shaders/v-" + current + "/dmsh_vk.lib").isFile()) return null;
        File old = optionalUpdate(packDir, titleId, current, abi, inputs, gameEnv);
        if (old == null) return null;
        String[] r = sampleResult(packDir, current);
        return r != null && old.getParentFile().getName().equals("v-" + r[1]) ? null : old;
    }

    /**
     * A game card's state while a background shader update runs (MainActivity's card, from the update's job): "You can play now · updating shaders 1,234 / 22,852 · about 12 min
     * left", "You can play now · shader update paused 1,234 / 22,852", or without the count while the job has none yet. eta: Job.etaText ("" while unknown)
     */
    static String updatingText(Locale l, long done, long total, String eta, boolean paused) {
        String count = total > 0 ? String.format(l, " %,d / %,d", Math.min(done, total), total) : "";
        return (paused ? Words.s("home_ready_shader_update_paused", "You can play now · shader update paused") : Words.s("home_ready_updating_shaders", "You can play now · Converting graphics")) + count + (!paused && eta != null && !eta.isEmpty() ? " · " + eta : "");
    }

    /** {@link #minutes} in words; n 0: the game's shader count is not known yet, so no number is promised */
    public static String minutesText(int n) {
        if (n <= 0) return UNKNOWN_TIME;
        int[] m = minutes(n);
        return String.format(Locale.ROOT, "about %d-%d minutes", m[0], m[1]);
    }

    /**
     * A whole Prepare (the code rewritten, then every shader of the game's map, n: Profile.shaderTotal) as "a-b" minutes: the rewrite's 1-3 minutes on the phone
     * (Mario Kart World 61 s, Ocarina of Time 2 min) and the shaders step as {@link #minutes}
     */
    public static String jobMinutesText(int n) {
        if (n <= 0) return UNKNOWN_TIME;
        int[] m = minutes(n);
        return String.format(Locale.ROOT, "about %d-%d minutes", m[0] + 1, m[1] + 3);
    }

    /** The profile's selected shader set: its file in titles/&lt;title ID&gt;/ (rows "key&lt;TAB&gt;stage"; platform/android/SHADERS.md "Selected shaders") */
    public static final String SELECTED = "shader_seen.tsv";

    /**
     * The shader keys the shaders step passes to vk_android_build.py for a profile with a selected set ({@link #SELECTED}): its keys that the profile's shader_map.tsv
     * has (column 4), sorted, each once; the tool adds the pixel shaders paired with them (shader_job.py build_keys). null when the profile has no selected set: the
     * step then builds every shader of the map.
     */
    public static List<String> selection(File profile) throws IOException {
        File seen = new File(profile, SELECTED);
        if (!seen.isFile()) return null;
        Set<String> map = new HashSet<>();
        for (String l : Files.readAllLines(new File(profile, "shader_map.tsv").toPath(), StandardCharsets.UTF_8)) {
            if (l.isEmpty() || l.startsWith("#") || l.startsWith("package\t")) continue;
            String[] c = l.split("\t", 5);
            if (c.length > 3) map.add(c[3]);
        }
        TreeSet<String> keys = new TreeSet<>();
        for (String l : Files.readAllLines(seen.toPath(), StandardCharsets.UTF_8)) {
            if (l.length() < 16 || !l.substring(0, 16).matches("[0-9a-f]{16}")) continue;
            String k = l.substring(0, 16);
            if (map.contains(k)) keys.add(k);
        }
        return new ArrayList<>(keys);
    }

    /** The profile's keys that a dump of one of its registered builds may lack: column 1 of titles/&lt;title ID&gt;/shader_optional.tsv (prepare/pack/pack_android.py optional_keys) */
    public static final String OPTIONAL = "shader_optional.tsv";

    /** The keys of a shader_map.tsv (column 4 of its package rows, as pack_android.py map_keys reads them) */
    public static Set<String> mapKeys(File map) throws IOException {
        Set<String> keys = new HashSet<>();
        for (String l : Files.readAllLines(map.toPath(), StandardCharsets.UTF_8)) {
            String[] c = l.split("\t", 6);
            if (c.length > 4 && c[0].endsWith(".bin")) keys.add(c[3]);
        }
        return keys;
    }

    /** A table's rows without its comment lines ("#"): the header prose is the tool's wording at the time, not the dump's (shader_split.py's changed to "no PC shader
     *  pairing supplied", and the profiles split before still carry the older line), so two maps of the same shaders differ only there */
    static List<String> tableRows(File f) throws IOException {
        List<String> out = new ArrayList<>();
        for (String l : Files.readAllLines(f.toPath(), StandardCharsets.UTF_8)) if (!l.startsWith("#")) out.add(l);
        return out;
    }

    /** Whether a split's shader_map.tsv lists the shaders of the profile's: the same rows in the same order, comment lines left out ({@link #tableRows}) */
    public static boolean sameMap(File profileMap, File splitMap) throws IOException { return tableRows(profileMap).equals(tableRows(splitMap)); }

    /**
     * The keys of the profile's shader_map.tsv that a split's map (splitMap) lacks, sorted, when the split is the profile's but for keys its {@link #OPTIONAL} names
     * (a registered build of the game without a few of its shaders: Mario Kart World's 1.8.0 as an update, docs/reference/packing.md "A game with several registered
     * builds", or another of the versions its shader_versions lists: {@link #otherVersionKeys}); null when the split has a key the profile's map does not, lacks one that is
     * not optional, or lacks none. The shaders step then builds the map's other keys.
     */
    public static List<String> absentOptional(File profile, File splitMap) throws IOException { return absentOptional(profile, splitMap, -1); }

    // A profile whose shader tables are the union of several versions of the game (game.tsv shader_versions), prepared from a dump of one of them. shader_split.py
    // prefixes the source of a shader that first appears in a later version with that version (/v1507328/Common/..., main@v1507328; the first version's rows carry
    // none), so a dump of one listed version may lack exactly the rows tagged with the other listed versions: they count as optional (absentOptional below), with no
    // failure and no Try anyway. Mario Kart 8 Deluxe's tables are 4.0.0's and 4.0.1's: 135 of 29,785 rows are 4.0.1's own, and a dump of 4.0.0 was refused for them.
    // The tags do not say which untagged rows a later version dropped: such a dump is refused as before, unless shader_optional.tsv names them.
    // prepare/pack/pack_android.py may_lack is the same rule on the PC
    /** game.tsv's shader_versions ("v0", "v327680"): the versions the profile's shader tables are the union of; empty when it names none or cannot be read */
    static List<String> shaderVersions(File profile) {
        List<String> out = new ArrayList<>();
        try {
            for (String l : Files.readAllLines(new File(profile, "game.tsv").toPath(), StandardCharsets.UTF_8)) {
                String[] c = l.split("\t", 2);
                if (c.length == 2 && c[0].trim().equals("shader_versions")) for (String v : c[1].trim().split("\\s+")) if (v.matches("v[0-9]+")) out.add(v);
            }
        } catch (IOException e) {
            out.clear();
        }
        return out;
    }

    /** The listed versions other than the dump's, when the dump's version is listed; else none (a single-version profile, a version the tables were not made from) */
    public static List<String> otherVersions(File profile, long version) {
        List<String> listed = shaderVersions(profile);
        if (!listed.contains("v" + version)) return new ArrayList<>();
        listed.removeIf(v -> v.equals("v" + version));
        return listed;
    }

    /** The keys of the profile's map whose source is tagged with a listed version other than the dump's: shaders only those versions have */
    public static Set<String> otherVersionKeys(File profile, long version) throws IOException {
        Set<String> keys = new HashSet<>();
        List<String> others = otherVersions(profile, version);
        if (others.isEmpty()) return keys;
        for (String l : Files.readAllLines(new File(profile, "shader_map.tsv").toPath(), StandardCharsets.UTF_8)) {
            String[] c = l.split("\t", 6);
            if (c.length <= 4 || !c[0].endsWith(".bin")) continue;
            for (String v : others) {
                int at = c[4].indexOf("@" + v), end = at + v.length() + 1;
                if (c[4].startsWith("/" + v + "/") || at >= 0 && (end >= c[4].length() || !Character.isDigit(c[4].charAt(end)))) { keys.add(c[3]); break; }
            }
        }
        return keys;
    }

    /** The one line for the log when a dump lacks only what other listed versions have (PackService), as prepare/pack/pack_android.py prints it */
    public static String otherVersionsLine(int theirs, int total, List<String> others, long version) {
        return String.format(Locale.US, "%,d of %,d shaders in this app's table belong to other versions of the game (%s): not needed for v%d", theirs, total,
                String.join(", ", others), version);
    }

    /** version: the dump's (-1: not given); the keys only another listed version has (otherVersionKeys) may be lacking too, with or without the optional file */
    public static List<String> absentOptional(File profile, File splitMap, long version) throws IOException {
        File opt = new File(profile, OPTIONAL);
        Set<String> optional = otherVersionKeys(profile, version);
        if (!opt.isFile() && optional.isEmpty()) return null;
        Set<String> want = mapKeys(new File(profile, "shader_map.tsv")), have = mapKeys(splitMap);
        if (!want.containsAll(have)) return null;
        if (opt.isFile())
            for (String l : Files.readAllLines(opt.toPath(), StandardCharsets.UTF_8)) if (!l.isEmpty() && !l.startsWith("#")) optional.add(l.split("\t", 2)[0]);
        TreeSet<String> absent = new TreeSet<>(want);
        absent.removeAll(have);
        return !absent.isEmpty() && optional.containsAll(absent) ? new ArrayList<>(absent) : null;
    }
}
