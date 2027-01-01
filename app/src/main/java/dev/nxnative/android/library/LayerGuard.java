package dev.nxnative.android.library;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.HashSet;
import java.util.Set;
import java.util.TreeSet;

/**
 * The shader layer's safeguards (platform/android/SHADERS.md, "Shaders the library lacks", Safeguards), the parts that need no Android classes, so the JVM test
 * (LayerPendingJvmTest, app/tests/test_android_layer.py) runs them on the Mac:
 * <ul>
 * <li>requests a prepared library already has are dropped at a game's start ({@link #dropCovered}): a library built on a computer was moved into the pack, or Prepare finished;</li>
 * <li>a disk quota for the layer folder ({@link #quota}), of what this version's build answers for ({@link #usage(File, String)}): beyond it no more builds are asked for;</li>
 * <li>no build while the battery is low and not charging ({@link #pauseReason}), and the packer's workers by cores and backlog ({@link #procs}).</li>
 * </ul>
 */
public final class LayerGuard {
    private LayerGuard() {}

    /**
     * The layer's least quota: 2 GiB, so a game with no library can build a good part of its set; a layer whose library is already large gets room for its whole self
     * ({@link #quota}). QUOTA_MAX is the older name, the intent extra's default
     */
    public static final long QUOTA_MIN = 2L << 30, QUOTA_MAX = QUOTA_MIN;
    /** What a layer holds for each byte of its library: the library, the results it is written from (about 2.2 times its size), and the next library written beside it (.tmp) */
    static final long FULL_NUM = 9, FULL_DEN = 2;
    /** Free space the layer always leaves on its volume: 1 GiB, or a twentieth of the space it can have, whichever is more */
    static final long RESERVE_MIN = 1L << 30, RESERVE_DIV = 20;
    /** Battery percent under which a build waits while the phone is not charging */
    static final int BATTERY_MIN = 15;

    /**
     * The quota of a layer that holds used bytes ({@link #usage(File, String)}: this version's library, results and the requests) on a volume with usable bytes free, whose
     * library (lib/v-&lt;V&gt;/dmsh_vk.lib) has libBytes: room for a whole layer of that library (library, results and the next library beside it: 4.5 times it), at least 2 GiB,
     * and never so much that the volume keeps less than its reserve free (1 GiB, or a twentieth of what the layer can have). The quota grows with the library, so a game with no
     * prepared library is not stopped by the size of what it already plays from; only the phone's free space stops it, and the label and the game page then say so
     */
    public static long quota(long used, long usable, long libBytes) {
        long u = Math.max(0, used), free = Math.max(0, usable), all = u + free;
        long want = Math.max(QUOTA_MIN, Math.max(0, libBytes) / FULL_DEN * FULL_NUM);
        long room = all - Math.max(RESERVE_MIN, all / RESERVE_DIV);
        return Math.max(0, Math.min(want, room));
    }

    /** As above, with the layer's own library read from its folder */
    public static long quota(File layer, String version, long used) {
        return quota(used, layer.getUsableSpace(), new File(new File(new File(layer, "lib"), "v-" + version), "dmsh_vk.lib").length());
    }

    /**
     * Bytes the layer of this version answers for: everything in the folder (the requests, its own files) but the folders of other versions (lib/v-&lt;other&gt;: an older
     * APK's, or the other app's that shares the pack folder), which the host of this version never maps and LayerDir.tidy removes on its own rules. version null: everything
     */
    public static long usage(File layer, String version) {
        File[] l = layer.listFiles();
        if (l == null) return 0;
        long n = 0;
        for (File f : l) {
            if (version != null && f.getName().equals("lib") && f.isDirectory()) {
                File[] vs = f.listFiles();
                if (vs != null) for (File v : vs) if (!v.getName().startsWith("v-") || v.getName().equals("v-" + version)) n += v.isDirectory() ? usage(v) : v.length();
            } else n += f.isDirectory() && !java.nio.file.Files.isSymbolicLink(f.toPath()) ? usage(f) : f.length();
        }
        return n;
    }

    /** The note a layer past its quota keeps in its folder (LayerWatch writes it, the game's page reads it): "&lt;used bytes&gt;\t&lt;quota bytes&gt;" */
    static final String FULL = ".quota";

    /** Writes the note when used is past quota, removes it when not */
    public static void noteFull(File layer, long used, long quota) {
        File f = new File(layer, FULL);
        if (used <= quota) { f.delete(); return; }
        try { java.nio.file.Files.write(f.toPath(), (used + "\t" + quota + "\n").getBytes(java.nio.charset.StandardCharsets.US_ASCII)); } catch (IOException e) { /* the label says it in the game */ }
    }

    /**
     * {used, quota} of the note when the layer is still past its quota now (usable: the volume's free bytes now, negative: asked of the folder; libBytes: its library's), null
     * when there is no note or the phone has since freed space enough. No walk of the folder: the game's page calls it
     */
    public static long[] full(File layer, String version, long usable) {
        File f = new File(layer, FULL);
        if (!f.isFile()) return null;
        try {
            String[] c = new String(java.nio.file.Files.readAllBytes(f.toPath()), java.nio.charset.StandardCharsets.US_ASCII).trim().split("\t");
            long used = Long.parseLong(c[0]);
            long q = quota(used, usable >= 0 ? usable : layer.getUsableSpace(), new File(new File(new File(layer, "lib"), "v-" + version), "dmsh_vk.lib").length());
            return used > q ? new long[] {used, q} : null;
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    /** Bytes under a folder (files only; links are not followed) */
    public static long usage(File dir) {
        File[] l = dir.listFiles();
        if (l == null) return 0;
        long n = 0;
        for (File f : l) n += f.isDirectory() && !java.nio.file.Files.isSymbolicLink(f.toPath()) ? usage(f) : f.length();
        return n;
    }

    static String pauseReason(int battery, boolean charging) {
        return battery >= 0 && battery < BATTERY_MIN && !charging ? "battery low" : null;
    }

    /** The watcher's label while a build waits */
    static String pausedText(String reason) { return "Shader build paused (" + reason + ")"; }

    /** Requests waiting from which the build takes more workers. The packer moves to the middle cores at the same number (shader_layer.py BACKLOG) */
    public static final int MANY_PENDING = 32, MAX_PROCS = 3;

    /** Keep the wider CPU set through the last active build. An idle, blocked queue must not keep the packer alive. */
    static boolean holdCores(boolean held, int pending, boolean busy, boolean blocked) {
        if (!busy && (pending == 0 || blocked)) return false;
        return held || pending >= MANY_PENDING;
    }

    /** Workers and translator calls at once while the game runs beside the packer. */
    static int procs(int cores, int pending) {
        if (cores < 6) return 1;
        return pending >= MANY_PENDING ? MAX_PROCS : 2;
    }

    // ---- verifying a kept library's played shaders (platform/android/SHADERS.md "Verify what is played") ----

    // The verifier can wait. Allow a worker roughly 512 MiB (about 400 MiB observed on the Thor)
    // while keeping another 512 MiB above Android's low-memory threshold. A new start needs both.
    static String checkPause(boolean idle, boolean running, boolean screen, boolean powerSave, boolean charging,
                             boolean low, long available, long threshold) {
        if (!screen) return "screen off";
        if (powerSave) return "battery saver";
        if (idle && !charging) return "unplugged";
        if (low || available - threshold < ((running ? 512L : 1024L) << 20)) return "memory";
        return null;
    }

    // Bound each translator call so a stop leaves little work in flight. Keep the published batch large
    // enough to amortize reading the layer and rebuilding its index.
    public static final int VERIFY_BATCH_IDLE = 128, VERIFY_XLATE_IDLE = 4;

    /**
     * Why the launcher's background verify (no game open; LayerService, run after run) ends before its next run, null when it goes on: a game runs (it has the phone; its own
     * watcher builds missing shaders only), the launcher asked it to stop, a Prepare job claims the packer (PackLock), pressure (pause), the layer past its quota (full), nothing left to
     * verify, or the last run verified none (a failure: the next card evaluation asks again)
     */
    public static String idleVerifyStop(boolean gameRunning, boolean stopAsked, boolean jobAsked, String pause, boolean full, int left, boolean lastVerifiedNone) {
        if (gameRunning) return "a game runs";
        if (stopAsked) return "the launcher stopped it";
        if (jobAsked) return "a Prepare job starts";
        if (pause != null) return pause;
        if (full) return "storage";
        if (left <= 0) return "nothing left to verify";
        if (lastVerifiedNone) return "the last run verified none";
        return null;
    }

    // ---- requests a prepared library already has ----

    // Keep all the inputs of a repaired vertex, including pairs recorded before the repair.
    // The normal path needs no second scan or in-memory copy of the pair file.
    static void keepPixels(File pairs, Set<String> repaired, Set<String> keys, Set<String> keep) throws IOException {
        if (repaired.isEmpty()) return;
        try (BufferedReader r = new BufferedReader(new FileReader(pairs))) {
            for (String l; (l = r.readLine()) != null; ) {
                String[] c = l.split("\t", -1);
                if (c.length == 2 && repaired.contains(c[0]) && keys.contains(c[1])) keep.add(c[1]);
            }
        }
    }

    // A link request repairs a program even when both keys are present in the library.
    static boolean link(String[] c, Set<String> keys) {
        return c.length == 3 && "link".equals(c[2]) && keys.contains(c[0]) && keys.contains(c[1]);
    }

    /**
     * Removes the requests of the layer folder whose key the prepared library has (lib: the library the host plays, null: none), so the packer does not build them for
     * nothing. A request stays when one of its program's other stages is missing from the library (req/pairs.tsv): the host then takes that program's stages from the layer,
     * its vertex shader padded for the missing pixel shader. A pixel shader limited to mesh pipelines also lacks its vertex variant. A compute shader with an image that has no
     * place counts as missing ({@link #unplacedImage}).
     * The control file goes first (the host skips a key whose .ctl exists; LayerPending counts .ctl files).
     * pairs.tsv is left as it is (the host appends to it; shader_layer.py reads only the pairs of requests that are there). titleId: the library must be this game's.
     * → the requests removed; 0 when the library cannot be read
     */
    public static int dropCovered(File layer, File lib, String titleId) {
        if (lib == null || ShaderLibs.keptVerifies(lib)) return 0;   // (a library a sample kept: its requests are the layer's verification of what is played, LayerKept; not one of a known transition)
        File req = new File(layer, "req");
        File[] fs = req.listFiles((d, name) -> name.endsWith(".ctl") && name.length() == 20);
        if (fs == null || fs.length == 0) return 0;
        Set<String> keys = new TreeSet<>();
        for (File f : fs) keys.add(f.getName().substring(0, 16));
        Set<String> covered = new HashSet<>(), meshOnly = new HashSet<>(), mesh = new HashSet<>();
        try (RandomAccessFile f = new RandomAccessFile(lib, "r")) {
            long[] t = entries(f, titleId);
            if (t == null) return 0;
            for (String k : keys) {
                long v;
                try { v = Long.parseUnsignedLong(k, 16); } catch (NumberFormatException e) { continue; }
                byte[] e = entry(f, t[0], t[1], v);
                if (e == null || unplacedImage(f, t[2], e)) continue;
                long info = u32(e, 16);   // stage, module count, flags
                covered.add(k);
                if ((info & 255) == STAGE_MS) mesh.add(k);
                if ((info & 255) == STAGE_FS && ((info >>> 16) & F_MESH_PRIM) != 0) meshOnly.add(k);
            }
        } catch (IOException e) {
            return 0;
        }
        if (covered.isEmpty()) return 0;
        Set<String> keep = new HashSet<>(), repaired = new HashSet<>();
        File pairs = new File(req, "pairs.tsv");
        if (pairs.isFile()) {
            try (BufferedReader r = new BufferedReader(new FileReader(pairs))) {
                for (String l; (l = r.readLine()) != null; ) {
                    String[] c = l.split("\t", -1);
                    boolean repair = link(c, keys);
                    if (repair) repaired.add(c[0]);
                    if (c.length != 2 && !repair) continue;
                    boolean a = keys.contains(c[0]) && !covered.contains(c[0]), b = keys.contains(c[1]) && !covered.contains(c[1]);
                    if (repair || a || b || (keys.contains(c[0]) && !mesh.contains(c[0]) && meshOnly.contains(c[1]))) { keep.add(c[0]); keep.add(c[1]); }
                }
                keepPixels(pairs, repaired, keys, keep);
            } catch (IOException e) {
                return 0;   // (which program a stage belongs to is not known: nothing is removed)
            }
        }
        int n = 0;
        for (String k : covered) {
            if (keep.contains(k)) continue;
            if (new File(req, k + ".ctl").delete()) { n++; new File(req, k + ".code").delete(); }
        }
        return n;
    }

    /** {entry count, entry offset} of a library file of titleId (dmsh_vk_header: magic, version, game at 40, entry_count at 72, entry_off at 76), null when it is none */
    static long[] entries(RandomAccessFile f, String titleId) throws IOException {
        if (f.length() < 128) return null;
        byte[] h = new byte[128];
        f.seek(0);
        f.readFully(h);
        if (u32(h, 0) != ShaderLibs.MAGIC || u32(h, 4) != ShaderLibs.VERSION) return null;
        int e = 40;
        while (e < 56 && h[e] != 0) e++;
        if (titleId != null && !titleId.equals(new String(h, 40, e - 40, java.nio.charset.StandardCharsets.US_ASCII))) return null;
        long count = u32(h, 72), off = u32(h, 76);
        if (off < 128 || off + count * 64 > f.length()) return null;
        ShaderLibs.Header sh = new ShaderLibs.Header();   // the other tables and the blob as the host checks them: a library cut short is not the host's, its keys are not taken
        sh.entryCount = count; sh.entryOff = off; sh.bindCount = u32(h, 80); sh.bindOff = u32(h, 84); sh.modCount = u32(h, 88); sh.modOff = u32(h, 92);
        sh.blobOff = u32(h, 96) | u32(h, 100) << 32; sh.blobSize = u32(h, 104) | u32(h, 108) << 32;
        if (ShaderLibs.tableProblem(sh, f.length()) != null) return null;
        return new long[] {count, off, sh.bindOff};
    }

    /** Whether the library has an entry of key */
    static boolean has(RandomAccessFile f, long count, long off, long key) throws IOException {
        return entry(f, count, off, key) != null;
    }

    // dmsh_abi_vk.h: dmsh_vk_entry holds the stage at byte 16, its flags at 18, its first binding at 24 and their count at 28; dmsh_vk_bind its kind at 0 and its flags at 5
    private static final int STAGE_FS = 4, STAGE_CS = 5, STAGE_MS = 7, F_MESH_PRIM = 8192, ENTRY_SIZE = 64, BIND_SIZE = 24, KIND_IMG = 10, BF_NOSLOT = 8;

    /** The library's entry of key, null when it has none: a binary search of the entries, sorted by key as an unsigned number, the key first, little-endian */
    static byte[] entry(RandomAccessFile f, long count, long off, long key) throws IOException {
        long lo = 0, hi = count - 1;
        byte[] b = new byte[ENTRY_SIZE];
        while (lo <= hi) {
            long mid = (lo + hi) >>> 1;
            f.seek(off + mid * ENTRY_SIZE);
            f.readFully(b);
            int c = Long.compareUnsigned(u32(b, 0) | u32(b, 4) << 32, key);
            if (c == 0) return b;
            if (c < 0) lo = mid + 1; else hi = mid - 1;
        }
        return null;
    }

    /** Beside a library Prepare made: the converter that last tried every shader of it (BuildConfig.NX_CONVERTER) */
    static final String CONVERTER_FILE = "converter.txt";

    /**
     * Whose good shaders this app recognises by their hashes: a library with this in its inputs.tsv (dmsh_chain.py write_stamp), or one in a pack 2.0.0 to 2.0.5 made
     * (prepare_shaders.py RELEASED). The hashes of any other older one cover that app's own tool files
     */
    private static final String MATCHABLE = "(prepare/shaders/dmsh_chain.py inputs)", RELEASED = "app 2\\.0\\.[0-5]";

    /**
     * Whether the library lacks shaders, or holds some with an image that has no place, that another converter than this app's made of them: this one may do better. Not for a
     * library whose good shaders this app could not recognise: it would make them all again
     */
    public static boolean retry(File lib, String converter, String madeBy) {
        try {
            byte[] b = java.nio.file.Files.readAllBytes(new File(lib.getParentFile(), CONVERTER_FILE).toPath());
            if (converter.equals(new String(b, java.nio.charset.StandardCharsets.US_ASCII).trim())) return false;
        } catch (IOException e) { /* made before the file was written: not tried */ }
        return recognised(lib, madeBy) && (ShaderLibs.failed(lib) > 0 || anyUnplaced(lib));
    }

    /**
     * Whether shader steps over a pack take its good shaders from its library (null: it has none): only where Prepare kept their hashes (index, PackService shader-index) and
     * this app knows them. Otherwise every shader would be made again, hours for a large game: no update does that by itself, the run-time layer converts what the game asks for
     */
    public static boolean keepsGood(File lib, String madeBy, File index) {
        String[] kept = index.list();
        return lib == null || kept != null && kept.length > 0 && recognised(lib, madeBy);
    }

    /** Whether this app recognises the library's good shaders by their hashes, so a new pass over it makes only what it lacks */
    public static boolean recognised(File lib, String madeBy) {
        try {
            byte[] b = java.nio.file.Files.readAllBytes(new File(lib.getParentFile(), "inputs.tsv").toPath());
            return new String(b, java.nio.charset.StandardCharsets.UTF_8).contains(MATCHABLE) || madeBy.matches(RELEASED);
        } catch (IOException e) { return false; }
    }

    /** This app's converter tried every shader of the library */
    public static void tried(File lib, String converter) throws IOException {
        java.nio.file.Files.write(new File(lib.getParentFile(), CONVERTER_FILE).toPath(), converter.getBytes(java.nio.charset.StandardCharsets.US_ASCII));
    }

    /** Whether the library has a compute shader with an image that has no place ({@link #unplacedImage}); false when it cannot be read */
    private static boolean anyUnplaced(File lib) {
        try (RandomAccessFile f = new RandomAccessFile(lib, "r")) {
            long[] t = entries(f, null);
            if (t == null) return false;
            byte[] some = new byte[ENTRY_SIZE * 4096];
            for (long i = 0; i < t[0]; i += 4096) {
                int n = (int) Math.min(4096, t[0] - i);
                f.seek(t[1] + i * ENTRY_SIZE);
                f.readFully(some, 0, n * ENTRY_SIZE);
                for (int k = 0; k < n; k++) if (some[k * ENTRY_SIZE + 16] == STAGE_CS
                        && unplacedImage(f, t[2], java.util.Arrays.copyOfRange(some, k * ENTRY_SIZE, (k + 1) * ENTRY_SIZE))) return true;
            }
        } catch (IOException e) { /* the library's own checks say what is wrong with it */ }
        return false;
    }

    /** Whether the entry is a compute shader with an image the translator tied to no slot: the host takes the library to lack it (vka_shlib.h vka_shlib_unplaced_image) */
    static boolean unplacedImage(RandomAccessFile f, long bindOff, byte[] entry) throws IOException {
        if (entry[16] != STAGE_CS) return false;
        byte[] b = new byte[(int) (u32(entry, 28) & 0xffff) * BIND_SIZE];
        f.seek(bindOff + u32(entry, 24) * BIND_SIZE);
        f.readFully(b);
        for (int i = 0; i < b.length; i += BIND_SIZE) if (b[i] == KIND_IMG && (b[i + 5] & BF_NOSLOT) != 0) return true;
        return false;
    }

    private static long u32(byte[] h, int o) { return (h[o] & 0xffL) | (h[o + 1] & 0xffL) << 8 | (h[o + 2] & 0xffL) << 16 | (h[o + 3] & 0xffL) << 24; }
}
