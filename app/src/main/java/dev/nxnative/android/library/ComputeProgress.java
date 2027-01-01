package dev.nxnative.android.library;

import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.settings.AdvancedSettings;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.RendererEnv;

import android.content.Context;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.UUID;

/** Last complete checkpoint of the selected driver's offline pass: compute pipelines, then shader parts, then the pipelines earlier plays recorded. */
public final class ComputeProgress {
    public final int done, total, skipped;   // skipped: counted as done but not made
    public final int left, later;   // of those: left out for good (vka_leftout.h; -1 a record of before the reasons were noted), and without room in the storage, so made in play. The rest was not needed
    final boolean uncounted;  // the shader parts are still to come and nobody knows how many: total holds one step for all of them
    private final String identity;  // native cache identity for a single record, absent on combined or UI counts
    ComputeProgress(int done, int total, int skipped, boolean uncounted) { this(done, total, skipped, skipped == 0 ? 0 : -1, 0, uncounted, null); }
    ComputeProgress(int done, int total, int skipped, int left, int later, boolean uncounted, String identity) {
        this.left = left; this.later = later; this.done = done; this.total = total; this.skipped = skipped; this.uncounted = uncounted; this.identity = identity;
    }

    private ComputeProgress plus(ComputeProgress other) {
        return new ComputeProgress(done + other.done, total + other.total, skipped + other.skipped, left < 0 || other.left < 0 ? -1 : left + other.left, later + other.later, false, null);
    }

    private ComputeProgress open() { return new ComputeProgress(done, total + 1, skipped, left, later, true, null); }   // one step more, for the parts nobody has counted

    boolean finished() { return done == total; }   // a skipped item ends its turn too
    /** Whether something the game can ask for was not made */
    public boolean lacks() { return left < 0 ? skipped > 0 : left + later > 0; }
    public boolean allBuilt() { return finished() && !lacks(); }

    /** Whether a running pass can be measured by this record. Not when its count is full (what still runs is not in it) or only the uncounted parts are left */
    public boolean measures() { return done < (uncounted ? total - 1 : total); }

    /** How much is done, 0..1, or -1 while the shader parts are not counted: they are most of the work in a big game, and a share without them fell from nearly 100 to 12 % when they came */
    public float share() { return uncounted ? -1f : total == 0 ? 1f : (float) done / total; }

    public static File file(Context c, File cache, String title) {
        // One record a driver. The second line once said whether Faster shader math was on: the native side compares that now, and the name of the finished records stays
        String choice = Prefs.driverChoice(c, title) + "\nfalse";
        // Older imports compiled before the device's global descriptor layouts existed.
        // Keep the driver's cache and learned recipes, but recheck the pipelines with the gameplay layout.
        return new File(cache, "compute-v2-" + UUID.nameUUIDFromBytes(choice.getBytes(StandardCharsets.UTF_8)) + ".progress");
    }

    static ComputeProgress read(File file) {
        if (file == null || !file.isFile() || file.length() > 160) return null;
        try (BufferedReader reader = new BufferedReader(new FileReader(file))) {
            String line = reader.readLine();
            if (line == null) return null;
            String[] fields = line.split(" ");
            if (fields.length != 5 || !fields[0].equals("1") || !fields[1].matches("[0-9a-f]{16}")) return null;
            int done = Integer.parseInt(fields[2]), total = Integer.parseInt(fields[3]);
            int skipped = Integer.parseInt(fields[4]);
            return total >= 0 && done >= 0 && done <= total && skipped >= 0 && skipped <= done ? new ComputeProgress(done, total, skipped, skipped == 0 ? 0 : -1, 0, false, fields[1]) : null;
        } catch (IOException | NumberFormatException e) { return null; }
    }

    /** The compute pass's own record, with what it noted as left out */
    private static ComputeProgress compute(File file) {
        ComputeProgress p = read(file); File note = new File(file + ".left");
        if (p == null || p.skipped == 0 || !note.isFile() || note.length() > 1 << 20) return p;
        try { return new ComputeProgress(p.done, p.total, p.skipped, Math.min(p.skipped, Files.readAllLines(note.toPath(), StandardCharsets.US_ASCII).size()), 0, false, p.identity); }
        catch (IOException e) { return p; }
    }

    /** The shader parts' record: what it skips had no room */
    private static ComputeProgress parts(File file) {
        ComputeProgress p = read(new File(file + ".parts"));
        return p == null ? null : new ComputeProgress(p.done, p.total, p.skipped, 0, p.skipped, false, p.identity);
    }

    public static ComputeProgress forBuild(Context c, String title, String build) {
        File root = c.getExternalFilesDir(null);
        if (root == null) return null;
        File file = file(c, GpuCacheLease.cacheDirectory(root, title, build), title);
        ComputeProgress compute = compute(file), parts = parts(file);   // the graphics pipelines' shader parts, made after the compute pass (vka_psoparts.c)
        if (compute == null) return null;
        // The pipelines earlier plays recorded, the pass's last part (vka_pso.c). No record: made by a version that did not count them, or no pass since
        ComputeProgress logged = read(new File(file + ".logged"));
        if (logged != null) compute = compute.plus(logged);
        if (!partsWanted(c, title)) return compute;
        // No record yet: a game prepared before the parts were asked for. One step open, so its pass runs again and makes them
        return parts == null ? compute.open() : compute.plus(parts);
    }

    /** One preparation can need many memory-limited processes. Count new work saved in
     * each phase, even when the displayed percentage is unchanged or the plan is recounted. */
    public static final class Saved {
        private int compute;
        private final Plan parts = new Plan(), logged = new Plan();
        private String identity;
        private boolean sampled, replaced;

        // Parts and recorded pipelines can be rechecked without replacing the compute
        // cache. The old count can linger for several processes. Its first drop is
        // not progress. Track highs from there and never credit the old count again.
        private static final class Plan {
            private int before, high = -1;

            boolean advanced(ComputeProgress p, boolean baseline) {
                if (p == null) return false;
                int made = p.done - p.skipped;
                if (baseline) before = made;
                if (made == before) return false;
                boolean more = made > (high < 0 ? before : high);
                high = Math.max(high, made);
                return more;
            }
        }

        public boolean advanced(Context c, String title, String build) {
            File root = c.getExternalFilesDir(null);
            if (root == null) return false;
            File base = file(c, GpuCacheLease.cacheDirectory(root, title, build), title);
            ComputeProgress cursor = read(base);
            boolean baseline = !sampled;
            sampled = true;
            // A fresh pass can have no compute cursor yet. Remember any old parts
            // now so the first process to save work is measured against the right files.
            if (cursor == null && !baseline) return false;
            // Native can reject the previous library's cursor when this pass first opens
            // its cache. Only one replacement belongs to a pass. Alternation must stop.
            if (cursor != null && identity != null && !identity.equals(cursor.identity)) {
                if (replaced) return false;
                replaced = true;
                compute = 0;
            }
            if (cursor != null) identity = cursor.identity;
            int nextCompute = cursor == null ? 0 : cursor.done - cursor.skipped;
            boolean advanced = nextCompute > compute;
            compute = Math.max(compute, nextCompute);
            // Sample all phases even when another one advanced.
            if (partsWanted(c, title)) advanced |= parts.advanced(read(new File(base + ".parts")), baseline);
            advanced |= logged.advanced(read(new File(base + ".logged")), baseline);
            return advanced;
        }
    }

    /** Only the service filters out an earlier pass's counts. Follow driver installation until the first change. */
    static final class Pass {
        private File file;
        private ComputeProgress before, oldParts, oldLogged;
        private boolean started, withParts;

        Pass(Context c, String title, String build) { sample(c, title, build); }

        ComputeProgress sample(Context c, String title, String build) {
            File root = c.getExternalFilesDir(null);
            if (root == null) return null;
            File f = started ? file : file(c, GpuCacheLease.cacheDirectory(root, title, build), title);
            boolean select = !f.equals(file);
            if (select) withParts = partsWanted(c, title);
            ComputeProgress compute = compute(f), parts = withParts ? parts(f) : null, logged = read(new File(f + ".logged"));
            if (select) {
                file = f; before = compute; oldParts = parts; oldLogged = logged;
                return null;
            }
            boolean freshParts = parts != null && !parts.same(oldParts), freshLog = logged != null && !logged.same(oldLogged);
            if (compute == null || compute.same(before) && !freshParts && !freshLog) return null;
            started = true;
            // Logged opens at zero before parts and advances only after them.
            if (freshLog || logged != null && logged.done == 0) compute = compute.plus(logged);
            if (!withParts) return compute;
            if (freshParts || parts != null && freshLog && logged.done > 0) return compute.plus(parts);
            return compute.open();
        }
    }

    private boolean same(ComputeProgress p) { return p != null && p.done == done && p.total == total && p.skipped == skipped; }

    /** This record as it is now. The start itself goes on with an incomplete one (the boot hold), so what was read before it is soon old */
    public ComputeProgress now(Context c, String title, String build) {
        ComputeProgress n = done < total ? forBuild(c, title, build) : null;
        return n == null ? this : n;
    }

    /**
     * Whether everything the game draws with is built: a library of the whole set (this version's, or an older one it plays on), and every pass of the selected driver
     * (forBuild). A game prepared before a pass existed is not, until that pass ran. Reads files
     */
    public static boolean allBuilt(Context c, File pack, String title) {
        if (!wholeLibrary(pack, title)) return false;
        Profile profile = Pack.profileFor(pack, title);
        ComputeProgress all = forBuild(c, title, profile == null ? null : profile.buildKey);
        return all != null && all.allBuilt();
    }

    /**
     * Whether Play can use a pass that ended once, even during renewal. Keep the existing note for a finished pass with skips too:
     * the game plays with what is there and makes the rest in play. Ask before a pass opens the record.
     */
    public static boolean builtOnce(Context c, File pack, String title) {
        Profile profile = Pack.profileFor(pack, title);
        if (profile != null && profile.asksAll) return true;   // nothing is known to build ahead: Play never asks
        if (!wholeLibrary(pack, title)) return false;
        return profile != null && profile.noShaders || builtOnce(c, title, profile == null ? null : profile.buildKey);   // (it brings its own shaders: nothing to build)
    }

    private static boolean builtOnce(Context c, String title, String build) {
        ComputeProgress all = forBuild(c, title, build);
        if (all == null) return false;
        File record = file(c, GpuCacheLease.cacheDirectory(c.getExternalFilesDir(null), title, build), title);
        // The compute record's identity: the library, the driver and the build switches (vka_compute_cache_id). With another one little of what was made is found, and Play asks
        File note = new File(record + (partsWanted(c, title) ? ".parts.whole" : ".whole"));
        try {
            String id = identity(record);
            boolean noted = note.isFile() && note.length() == id.length() && id.equals(new String(Files.readAllBytes(note.toPath()), StandardCharsets.UTF_8));
            if (!all.finished()) return noted;
            if (!noted) Files.write(note.toPath(), id.getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) { android.util.Log.w("nxnative", title + ": the note that everything was built: " + e); }   // (then Play asks during the next renewal)
        return all.finished();
    }

    private static String identity(File record) throws IOException {   // (of a record read() took)
        return new String(Files.readAllBytes(record.toPath()), StandardCharsets.UTF_8).split(" ")[1];
    }

    private static boolean wholeLibrary(File pack, String title) {
        return Pack.libraryProblem(pack, title) == null || Pack.playableLibrary(pack, title) != null;
    }

    /** Whether both shader parts of every graphics program are made before this game's first play (DM_VK_PARTS) */
    public static boolean partsWanted(Context c, String title) {
        String v = AdvancedSettings.effective(c, "DM_VK_PARTS", title);
        // Like the pass, take the last override. With parts off it writes no .parts record for Home to find.
        for (String line : RendererEnv.extraLines(c, title))
            if (line.startsWith("DM_VK_PARTS=")) v = line.substring("DM_VK_PARTS=".length());
        return v == null ? RendererEnv.partsByDefault(c, title) : Prefs.textureNumber(v) != 0;
    }

    /** Whether they all are, or were once (builtOnce): every pipeline is then joined at its draw, and a start needs no list of an earlier play's pipelines */
    public static boolean partsBuilt(Context c, String title, String build) {
        if (!partsWanted(c, title) || !builtOnce(c, title, build)) return false;
        ComputeProgress parts = read(new File(file(c, GpuCacheLease.cacheDirectory(c.getExternalFilesDir(null), title, build), title) + ".parts"));
        return parts != null && parts.total > 0 && parts.skipped == 0;   // (0 of 0: the game's files name no pairs, nothing was made. Skipped: no room for the rest. The start keeps its other help)
    }

    // What the pass keeps free (vka_psoparts.c PT_FREE_MB), and over twice what a stored part takes (26 KB in Mario Kart World): a pass begun with this much makes them all
    private static final long PARTS_KEEP_FREE = 2048L << 20, PART_ROOM = 64 << 10;

    /** Free storage at which the pass is worth running again for the shader parts it left out because the storage was nearly full (vka_psoparts.c pt_short); 0 = it left none out for that */
    public static long partsRoom(Context c, String title, String build) {
        File root = c.getExternalFilesDir(null);
        if (root == null || !partsWanted(c, title)) return 0;
        File record = file(c, GpuCacheLease.cacheDirectory(root, title, build), title);
        ComputeProgress parts = read(new File(record + ".parts"));
        if (parts == null || parts.skipped == 0 || !new File(record + ".parts.short").isFile()) return 0;
        // pt_room needs more than PT_FREE_MB in whole MiB even for a single part.
        return PARTS_KEEP_FREE + Math.max(1L << 20, parts.skipped * PART_ROOM);
    }

    /** Whether that much is free now. A pass that ends short again leaves less than that, so it is not asked for twice in a row */
    static boolean partsFitNow(Context c, String title, String build) {
        long room = partsRoom(c, title, build);
        return room > 0 && c.getExternalFilesDir(null).getUsableSpace() >= room;
    }

    /** The share in words, or just the count until the total is known */
    public String percent() {
        if (uncounted) return java.text.NumberFormat.getIntegerInstance().format(done);
        return java.text.NumberFormat.getPercentInstance().format(total == 0 ? 1.0 : (done * 100L / total) / 100.0);
    }

    public String detail() { return detail(percent()); }

    public String detail(String progress) {
        if (total == 0) return Tx.s(R.string.compute_empty);
        java.text.NumberFormat n = java.text.NumberFormat.getIntegerInstance();
        if (skipped > 0) {
            String made = n.format(done - skipped), wait = uncounted ? "?" : n.format(total - done);
            if (left < 0) return Tx.s(R.string.compute_skipped, made, n.format(skipped), wait);
            return Tx.s(R.string.compute_not_needed, made, n.format(skipped - left - later), wait)
                    + (left > 0 ? " · " + Tx.s(R.string.compute_left_out, n.format(left)) : "") + (later > 0 ? " · " + Tx.s(R.string.compute_made_later, n.format(later)) : "");
        }
        if (uncounted) return Tx.s(R.string.compute_tile, percent());
        return Tx.s(R.string.compute_checkpoint, progress, n.format(done), n.format(total));
    }
}
