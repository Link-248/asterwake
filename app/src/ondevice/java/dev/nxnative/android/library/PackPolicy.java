package dev.nxnative.android.library;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * PackService's automatic pause (ONDEVICE.md "The service and the screen"), with no Android classes so PackPolicyJvmTest runs it:
 * <ul>
 * <li>battery below 20 % and not charging: the job waits;</li>
 * <li>one of this app's games runs: the job waits ("play") and goes on when the game ends, so the game has the memory; Android ending the job's process while a game runs
 *     does not count toward the step's failure ({@link #killCounts});</li>
 * <li>the player chose Only while charging and the phone is not on a charger: the job waits ("charger"), and goes on by itself once it is.</li>
 * </ul>
 */
public final class PackPolicy {
    private PackPolicy() {}

    private static final int STALE_CODE = 3;   // pack_android.py StaleCode.exit_code
    public static final int STALE_SURVEY = 4;   // split_android.py or pack_android.py

    public static boolean retryRewrite(String step, boolean generated, int code, boolean retried) {
        if (retried) return false;
        if (step.equals("pack")) return code == STALE_CODE || code == STALE_SURVEY;
        return generated && step.equals("split") && code == STALE_SURVEY;
    }

    /** Android 15+ checks the foreground state of the process hosting the dataSync service. A previous failed Resume may have replaced timeout with refused. */
    public static boolean resumeInPack(int sdk, boolean automatic, String state, String reason) {
        return sdk >= 35 && !automatic && "paused".equals(state) && ("timeout".equals(reason) || "refused".equals(reason));
    }

    /** Whether a charging job may go on with it (ChargingPrepare): the limit stopped it, or Android ended the process while such a job ran it */
    public static boolean goOnInJob(int sdk, String state, String reason) {
        return sdk >= 35 && "running".equals(state) || resumeInPack(sdk, false, state, reason);
    }

    /** An explicit Resume after a storage stop or an older timeout stays ahead of the waiting jobs. */
    public static boolean queueManual(boolean busy, boolean waiting, String active, String requested, String resuming) {
        if (busy) return true;
        if (active != null) return !requested.equals(active);   // interrupted, even if nothing else waits yet
        return waiting && !requested.equals(resuming);
    }

    /** Whether an update that starts by itself waits in the line: something runs, waits, or was cut off and goes on first */
    public static boolean queueAutomatic(boolean busy, boolean waiting, String active, String requested) {
        return !requested.equals(active) && (busy || waiting || active != null);
    }

    /** PowerManager.THERMAL_STATUS_* (API 29) */
    static final int NONE = 0, LIGHT = 1, MODERATE = 2, SEVERE = 3, CRITICAL = 4, EMERGENCY = 5, SHUTDOWN = 6;
    public static final int BATTERY_MIN = 20;

    public static String reason(int batteryPct, boolean charging, boolean gameRunning, boolean onlyCharging) {
        return batteryPct < BATTERY_MIN && !charging ? "battery" : gameRunning ? "play" : onlyCharging && !charging ? "charger" : null;
    }

    /** Whether the job waits for something that ends by itself, including a thermal pause saved by an older version */
    public static boolean waits(String reason) { return "battery".equals(reason) || "play".equals(reason) || "charger".equals(reason) || "thermal".equals(reason); }

    /** A step that a game interrupted leaves up to 1.8 GB in this process (Metroid Prime 4's shaders on the Thor; whose it is was not found), against 50 to 100 MB of one that only waits */
    static final long LEFT_KB = 400 << 10;

    /** Whether the job's process ends itself instead of waiting for the game with that memory: started again (sticky), it waits with little. Before, Android ended it while the game loaded */
    public static boolean endsForPlay(String reason, long privateKb, boolean layerRunning) { return "play".equals(reason) && privateKb > LEFT_KB && !layerRunning; }

    /** Whether a process of this app still holds memory a starting game needs (GpuSetup). The driver's memory is not in privateKb, so the shader compiler has to be gone */
    public static boolean holdsForPlay(String process, long privateKb) {
        if (process.endsWith(":gpu_prepare")) return true;
        return (process.endsWith(":pack") || process.endsWith(":oodle") || process.endsWith(":nx_convert")) && privateKb > LEFT_KB;
    }

    private static final long CACHED_BYTES = 16L << 20;

    /**
     * The app's large files that a starting game does not read: other games, their packs and shader caches. A job that ran just before leaves gigabytes of them in Android's file cache,
     * and Android clears that too slowly for a loading game: it closed Home, the paused job and other apps with 7 GB of it left (GpuSetup)
     */
    public static List<File> cachedByJobs(File files, List<File> played) {
        List<File> out = new ArrayList<>(), dirs = new ArrayList<>();
        for (String dir : new String[] {"games", "packs", "temp"}) dirs.add(new File(files, dir));
        while (!dirs.isEmpty()) {
            File[] entries = dirs.remove(dirs.size() - 1).listFiles();
            if (entries != null) for (File f : entries) {
                if (played.contains(f)) continue;
                if (f.isDirectory()) dirs.add(f);
                else if (f.length() >= CACHED_BYTES) out.add(f);
            }
        }
        return out;
    }

    /** The process's own memory in kB, also what is in swap: RssAnon + VmSwap of /proc/self/status */
    public static long privateKb(Iterable<String> status) {
        long kb = 0;
        for (String l : status) if (l.startsWith("RssAnon:") || l.startsWith("VmSwap:")) kb += Long.parseLong(l.replaceAll("\\D", ""));
        return kb;
    }

    /** Whether Android ending the job's process counts toward the step's failure (PackService.MAX_STARTS): not while a game of this app runs, which is what needs the memory */
    public static boolean killCounts(boolean gameRunning) { return !gameRunning; }
    /** Whether an end of the process (ApplicationExitInfo's reason) speaks against the step when Home goes on with it: not one the player or an app update caused */
    public static boolean exitCounts(int reason) {
        switch (reason) {
            case 8: case 10: case 11: case 15: case 16: return false;   // PERMISSION_CHANGE, USER_REQUESTED, USER_STOPPED, PACKAGE_STATE_CHANGE, PACKAGE_UPDATED
            default: return true;
        }
    }

    /**
     * Whether a step whose results are kept got further than any run of it before, so that the ends of the process until then no longer count toward its failure: a search
     * or translation of hours may be ended many times and still be finished. left: what the best run before had still to do of this count (-1: this count was never
     * reached). A fiftieth of it is a step further, so a step that ends at about the same place each time still stops
     */
    static boolean further(long left, long done, long total) {
        return total > 0 && done <= total && (left < 0 || left - (total - done) >= Math.max(1, total / 50));
    }

    // Settings uses requested=0 for Auto. Leave a CPU for the launcher and system, a GiB
    // above the system reserve for the packer, and budget 512 MiB per shader interpreter.
    public static int shaderWorkers(int requested, int cores, long available, long threshold, boolean low) {
        if (low) return 1;
        int cpu = Math.max(1, cores - 1);
        long room = available - threshold - (1L << 30);
        int limit = (int) Math.max(1L, Math.min(cpu, room / (512L << 20)));
        return requested <= 0 ? limit : Math.min(requested, limit);
    }

    /** One reading per step. Keep the serial search's 2 GiB and allow 512 MiB per extra
     * interpreter. Four windows of archive read-ahead get at most an eighth of the room
     * above Android's reserve. Neither this nor the translator batch limits a single file. */
    public static final class Budget {
        public final int windowMiB, shaders, batch, split, rewrite;
        public final long roomMiB;
        public final boolean reduced;

        public Budget(int cores, int requested, long available, long threshold, boolean low, boolean reduced) {
            this.reduced = reduced;
            roomMiB = Math.max(0, (available - threshold) >> 20);
            windowMiB = reduced ? 4 : low ? 8 : (int) Math.max(8, Math.min(64, roomMiB / 32));
            shaders = reduced ? 1 : shaderWorkers(requested, cores, available, threshold, low);
            // A full batch of 64 belongs to a worker with its whole 512 MiB share.
            batch = reduced ? 4 : low ? 8 : (int) Math.max(8, Math.min(64, (roomMiB - 1024) / shaders / 8));
            split = reduced || low ? 1 : (int) Math.max(1, Math.min(Math.min(4, cores - 2), 1 + (roomMiB - 2048) / 512));
            rewrite = reduced || low ? 1 : (int) Math.max(1, Math.min(Math.min(4, cores), roomMiB / 512));
        }

        public String reading(String step) {
            return "memory: " + roomMiB + " MiB above Android reserve, " + windowMiB + " MiB window"
                    + (step.equals("shaders") ? ", " + shaders + " workers, " + batch + " per batch"
                    : step.equals("split") ? ", at most " + split + " workers" : step.equals("rewrite") ? ", " + rewrite + " scan threads" : "")
                    + (reduced ? ", reduced after low memory" : "") + "\n";
        }
    }

    static String thermalName(int s) {
        switch (s) {
            case NONE: return "none";
            case LIGHT: return "light";
            case MODERATE: return "moderate";
            case SEVERE: return "severe";
            case CRITICAL: return "critical";
            case EMERGENCY: return "emergency";
            case SHUTDOWN: return "shutdown";
            default: return "unknown";
        }
    }

    /** The readings behind a decision, for the step's log and the card: "thermal status 3 (severe), headroom 0.62, battery 80 %, charging" */
    public static String readings(int batteryPct, boolean charging, int thermal, float headroom) {
        return "thermal status " + thermal + " (" + thermalName(thermal) + "), headroom " + (Float.isNaN(headroom) ? "not known" : String.format(Locale.ROOT, "%.2f", headroom))
                + ", battery " + batteryPct + " %" + (charging ? ", charging" : "");
    }
}
