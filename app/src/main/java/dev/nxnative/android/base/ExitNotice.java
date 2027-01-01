package dev.nxnative.android.base;

import java.util.HashMap;
import java.util.Map;
import java.util.regex.Pattern;

/**
 * Why the game's process (":game") ended, in one plain sentence for the launcher's notice (ExitWatch; pure Java: app/tests/test_android_exitnotice.py runs it on
 * the JVM). Three sources are combined: the run's exit record (last-exit.txt in the app's files: GameActivity writes "state=running" at the start and "state=stopped"
 * on Stop; the uncaught-exception handler appends "state=java", nxlaunch.c's signal handler "state=native", the host's return "state=host_exit"), Android's
 * ApplicationExitInfo for that process, and the end of the run's log (the host's "CRASH sig=", "FATAL" and "GPU hang" lines). Keys are "key=value" lines, the last of a
 * key wins (the record is only appended to).
 */
public final class ExitNotice {
    private ExitNotice() {}

    // ApplicationExitInfo.REASON_* (the values Android documents), mirrored so this class needs no Android
    public static final int UNKNOWN = 0, EXIT_SELF = 1, SIGNALED = 2, LOW_MEMORY = 3, CRASH = 4, CRASH_NATIVE = 5, ANR = 6, INITIALIZATION_FAILURE = 7, PERMISSION_CHANGE = 8,
            EXCESSIVE_RESOURCE_USAGE = 9, USER_REQUESTED = 10, USER_STOPPED = 11, DEPENDENCY_DIED = 12, OTHER = 13, FREEZER = 14, PACKAGE_STATE_CHANGE = 15, PACKAGE_UPDATED = 16;
    /** No ApplicationExitInfo was found for the run's process */
    public static final int NONE = -1;

    public static String TITLE() { return Words.s("err_the_game_stopped_unexpectedly", "The game stopped unexpectedly"); }
    public static String MEANING_TITLE() { return Words.s("err_what_it_means", "What it means"); }

    static String JAVA() { return Words.s("err_the_app_ran_into_an", "The app ran into an error and had to close the game."); }
    static String NATIVE() { return Words.s("err_the_game_ran_into_an", "The game ran into an error and crashed."); }
    static String DAMAGED() { return Words.s("err_the_game_files_are_damaged", "The game crashed after some of its files could not be read. The game file is probably damaged: copy it again and prepare the game again."); }
    static String FATAL() { return Words.s("err_the_game_reached_something_the", "The game reached something the app cannot handle yet, so it was stopped."); }
    static String GPU() { return Words.s("err_the_gpu_driver_stopped_responding", "The graphics driver stopped responding, so the game had to close."); }
    static String MEMORY() { return Words.s("err_android_closed_it_the_phone", "Android closed it: the phone ran out of memory. Closing other apps before playing can help."); }
    static String MEMORY_BG() { return Words.s("err_android_closed_it_while_it", "Android closed it while it was in the background: the phone ran out of memory. Unsaved progress is lost."); }
    static String KILLED() { return Words.s("err_android_closed_it_without_saying", "Android closed it without saying why. This is often for memory: closing other apps before playing can help."); }
    static String ANR_TEXT() { return Words.s("err_android_closed_it_because_it", "Android closed it because it stopped responding."); }
    static String RESOURCES() { return Words.s("err_android_closed_it_for_using", "Android closed it for using too much of the phone's resources."); }
    static String PERMISSION() { return Words.s("err_android_closed_it_because_one", "Android closed it because one of the app's permissions changed."); }
    static String HOST_ERROR() { return Words.s("err_the_game_ended_with_an", "The game ended with an error."); }
    static String UNKNOWN_TEXT() { return Words.s("err_it_closed_without_saying_why", "It closed without saying why."); }

    /** The record's last values, retaining the player's Stop if teardown itself later crashes. */
    public static Map<String, String> parse(String text) {
        Map<String, String> m = new HashMap<>();
        if (text == null) return m;
        for (String l : text.split("\n")) {
            int eq = l.indexOf('=');
            if (eq <= 0) continue;
            String key = l.substring(0, eq).trim(), value = l.substring(eq + 1).trim();
            m.put(key, value);
            if (key.equals("state") && value.equals("stopped")) m.put("stopRequested", "1");
        }
        return m;
    }

    public static boolean stopRequested(Map<String, String> rec) {
        return "1".equals(rec.get("stopRequested")) || "stopped".equals(rec.get("state"));
    }

    public static String runKey(String pid, String start) { return pid + "." + start; }

    /** The saved task's exit record, or just its title when another run has replaced the record. */
    public static Map<String, String> restored(Map<String, String> rec, String title, String savedRun) {
        return title.equals(rec.get("title")) && runKey(rec.get("pid"), rec.get("start")).equals(savedRun)
                ? rec : Map.of("title", title);
    }

    // A late digest can append after another game has replaced the record.
    public static String shownKey(Map<String, String> rec) {
        return "shown." + runKey(rec.get("pid"), rec.get("start"));
    }

    /** The record has an end to tell about: a run that was not stopped by the player, not yet shown */
    public static boolean pending(Map<String, String> rec) {
        String st = rec.get("state");
        return st != null && !st.equals("stopped") && !"1".equals(rec.get("shown"))
                && !"1".equals(rec.get(shownKey(rec)));
    }

    /** The pid of the game the record says runs now when it is title (the game the launcher started last), else -1: another title, a run that was stopped or
     *  ended, no pid (GameReturn: the app's icon goes back only to the game that was started) */
    public static int runningPid(Map<String, String> rec, String title) {
        if (title == null || !title.equalsIgnoreCase(rec.get("title")) || !"running".equals(rec.get("state"))) return -1;
        try { int pid = Integer.parseInt(rec.getOrDefault("pid", "")); return pid > 0 ? pid : -1; }
        catch (NumberFormatException e) { return -1; }
    }

    /** Whether the record's own state says enough without Android's exit reason (a crash the app saw itself) */
    public static boolean selfExplained(Map<String, String> rec) {
        String st = rec.get("state");
        return "java".equals(st) || "native".equals(st) || "host_exit".equals(st);
    }

    // Match Android's kill reason, not a substring of an exception message or an oom_score_adj field.
    // Keep the same vocabulary as MEMORY_KILL in log_digest.py.
    private static final Pattern MEMORY_KILL = Pattern.compile(
            "(?i)\\b(?:(?:lmkd?|low[ _-]?mem(?:ory)?|oom)(?:[ _-]?kill(?:er|ed)?)?|out[ _-]of[ _-]memory)\\b");

    public static boolean memoryKill(int reason, int status, String desc) {
        if (reason == LOW_MEMORY) return true;
        // A signal other than SIGKILL, a crash, or an ANR can mention memory without being a kill.
        boolean ambiguous = reason == UNKNOWN || reason == OTHER || reason == SIGNALED && status == 9;
        return ambiguous && desc != null && MEMORY_KILL.matcher(desc).find();
    }

    /** What the host measured of a game's memory on this device (Prefs.memoryNote; vka_lowram.h vklr_need): nothing yet, it reached 70 % of RAM, or it stayed under half */
    public static final int UNMEASURED = 0, NEEDS = 1, FITS = 2;
    /** RAM saver's level while the player chose none: 0 Off, 1 On, 2 Strong. A device over 12 GB has room: On only once Android stopped the game there for memory. On a smaller one
     *  a game that needs it (measured, or stopped for memory) gets Strong at 8 GB or less (MemTotal at most 9 GiB) and On at 12 GB; so does a Switch 2 game, made for 12 GB,
     *  and one whose profile asks, until it was measured to fit. Stopped with RAM saver on already (killed 2; 1: without it), it gets Strong on any device */
    public static int ramSaverStart(boolean asked, int killed, boolean switch2, int measured, long totalMem) {
        if (killed > 1) return 2;
        if (totalMem > (12L << 30)) return killed;
        if (killed == 0 && measured != NEEDS && (measured == FITS || !asked && !switch2)) return 0;
        return totalMem <= (9L << 30) ? 2 : 1;
    }

    // Keep these clues in large report excerpts even if the first warning was unrelated.
    public static final Pattern GPU_LOSS = Pattern.compile("GPU hang|VK_ERROR_DEVICE_LOST|[Dd]evice lost|the device is lost");
    public static final Pattern OUT_OF_MEMORY = Pattern.compile(
            "(?i:out of memory)|scudo::reportMapError|terminating due to uncaught exception .{0,256}bad_alloc");

    /** How much of a log's end holds a crash and what led to it: the crash dump alone is 30 to 110 KB */
    public static final int LOG_TAIL = 512 * 1024;
    private static final int BEFORE_END = 32 * 1024;

    /** The log from shortly before the run's end: before its last crash when there is one, whose dump would push the cause out */
    public static String lastWords(String tail) {
        int crash = tail.lastIndexOf("CRASH sig=");
        return tail.substring(Math.max(0, (crash < 0 ? tail.length() : crash) - BEFORE_END));
    }

    // The host's lines for a game file it could not serve as it should be (runtime/files/hle_fs.c); a game often crashes on the missing one
    private static final Pattern DAMAGED_FILE = Pattern.compile("\\[RED\\] fs .*(?:; damaged\\): answered|: cannot decompress |is marked damaged in its image)");

    /**
     * The sentence for a run's end, or null when there is nothing to tell (the player stopped it, swiped it away, the app was updated, the game ended by itself).
     * reason / status / desc: the process's ApplicationExitInfo (reason NONE without one); background: Android's importance for it was below visible; logTail: the
     * end of the run's log ("" without one)
     */
    public static String cause(Map<String, String> rec, int reason, int status, String desc, boolean background, String logTail) {
        if (!pending(rec)) return null;
        String st = rec.get("state"), log = logTail == null ? "" : lastWords(logTail);
        boolean gpu = GPU_LOSS.matcher(log).find();
        boolean crashLine = log.contains("CRASH sig="), fatal = log.contains("FATAL ");
        boolean oomLine = OUT_OF_MEMORY.matcher(log).find();
        // What the player did or an update: no notice
        if (reason == USER_REQUESTED || reason == USER_STOPPED || reason == PACKAGE_UPDATED || reason == PACKAGE_STATE_CHANGE) return null;
        if (gpu) return GPU();
        if ("java".equals(st) || reason == CRASH) return JAVA();
        if ("native".equals(st) || reason == CRASH_NATIVE || crashLine) {
            if (oomLine) return MEMORY();
            if (!fatal && DAMAGED_FILE.matcher(log).find()) return DAMAGED();
            return fatal ? FATAL() : NATIVE();   // die(): a FATAL() line, then abort
        }
        if ("host_exit".equals(st)) {
            String rc = rec.get("rc");
            return rc == null || rc.equals("0") ? null : HOST_ERROR();
        }
        // state=running: the process ended without the app seeing it
        if (memoryKill(reason, status, desc)) return background ? MEMORY_BG() : MEMORY();
        switch (reason) {
            case ANR: return ANR_TEXT();
            case EXCESSIVE_RESOURCE_USAGE: return RESOURCES();
            case PERMISSION_CHANGE: return PERMISSION();
            case SIGNALED: return status == 9 ? (background ? MEMORY_BG() : KILLED()) : NATIVE();   // SIGKILL from the system, else a crash signal
            case EXIT_SELF:
                if (status >= 128 + 1 && status < 128 + 32) return NATIVE();   // the host's crash path ends with _exit(128 + signal)
                if (fatal) return FATAL();
                if (status != 0) return HOST_ERROR();
                return log.contains("graceful exit") ? null : UNKNOWN_TEXT();   // the game's own exit (dm_host_shutdown) ends with 0 after "graceful exit"
            case NONE: case UNKNOWN: case OTHER: case FREEZER: case DEPENDENCY_DIED: case INITIALIZATION_FAILURE: default:
                return fatal ? FATAL() : UNKNOWN_TEXT();
        }
    }

    /** What to try after a crash of a game played without an update ("base_only" in the record): early builds of some games stop at the start. "" when it does not apply */
    public static String updateTip(Map<String, String> rec, String cause) {
        boolean crashed = NATIVE().equals(cause) || FATAL().equals(cause) || HOST_ERROR().equals(cause);
        return crashed && "1".equals(rec.get("base_only"))
                ? "\n\n" + Words.s("err_try_the_update", "This game runs without an update. If it has one, add it: some games only start with their update.") : "";
    }

    /** The notice's text: the game's name and the sentence, then where to find the details */
    public static String message(String name, String cause) { return message(name, cause, null); }

    /** The same with the log's likely cause (LogDigest.likely: what a line of the log means, from tools/log_rules.tsv), when one was found */
    public static String message(String name, String cause, String likely) { return message(name, cause, likely, true); }

    public static String message(String name, String cause, String likely, boolean hasLog) {
        String n = name == null || name.isEmpty() || name.equals("null") ? "The game" : name;
        return n + ": " + cause + (likely == null || likely.isEmpty() ? "" : "\n\nLikely cause: " + likely) + (hasLog ? Words.s("err_n_nshare_log_sends_the", "\n\nShare a log sends the log of that run, which says more.") : "");
    }

    /** The "What it means" dialog text: the plain-words meaning, with the technical cause below it */
    public static String meaningMessage(String meaning, String cause) {
        if (meaning == null || meaning.isEmpty()) return cause == null ? "" : cause;
        if (cause == null || cause.isEmpty() || cause.equals(meaning)) return meaning;
        return meaning + "\n\n" + cause;
    }

    public static String meaningMessage(String meaning) { return meaningMessage(meaning, null); }
    static String meaning(String meaning, String cause) { return meaningMessage(meaning, cause); }

    static final String JAVA_CRASH = "[RED] crash: uncaught exception on thread ";

    /** The log's block for an uncaught Java exception: "[RED] crash: " before every line of the trace, at most maxLines lines */
    public static String crashBlock(String thread, String trace, int maxLines) {
        StringBuilder b = new StringBuilder(JAVA_CRASH).append(thread).append(Words.s("err_the_game_process_ends_n", ", the game process ends\n"));
        String[] l = trace == null ? new String[0] : trace.replace("\r", "").split("\n");
        int n = 0;
        for (String s : l) {
            if (s.trim().isEmpty()) continue;
            if (n++ == maxLines) { b.append("[RED] crash: ... ").append(l.length - maxLines).append(" more lines\n"); break; }
            b.append("[RED] crash: ").append(s).append('\n');
        }
        return b.toString();
    }

    /** The record's line for an uncaught exception: its class and message on one line, no line breaks */
    public static String exceptionLine(String cls, String msg) {
        String s = msg == null ? cls : cls + ": " + msg;
        return s.replace('\n', ' ').replace('\r', ' ');
    }
}
