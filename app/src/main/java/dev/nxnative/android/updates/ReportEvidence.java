package dev.nxnative.android.updates;

import dev.nxnative.android.base.ExitNotice;
import dev.nxnative.android.base.LogDigest;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Read facts from the actual run. A later change in the launcher must not rewrite its history. */
public final class ReportEvidence {
    private ReportEvidence() {}

    /** Stable diagnostic names for the resolved launch choices, independent of the launcher's language. */
    public static String textureDetail(int detail, String soft, int saver) {
        String name = detail == 0 ? "Full" : detail == 1 ? "Softer" : "Softest";
        String mode = saver >= 2 ? "strong" : saver == 1 ? "on" : "off";
        return "texture detail " + name + (soft == null || soft.isEmpty() ? " (automatic at launch)" : " (override at launch)")
                + ", RAM saver " + mode + " (DM_VK_RAM_SAVER=" + saver + ")";
    }

    /** A few effective launch choices. Last assignment wins. Never dump arbitrary environment values. */
    public static String options(List<String> env) {
        Map<String, String> settings = new LinkedHashMap<>();
        for (String entry : env) {
            int eq = entry.indexOf('=');
            if (eq < 4 || !entry.startsWith("DM_")) continue;
            String key = entry.substring(3, eq);
            String value = entry.substring(eq + 1).trim();
            switch (key) {
                case "ROMFS_OVERLAY": case "CHEATS": case "VK_DRIVER":
                    settings.put(key, value.isEmpty() ? "off" : "set");
                    break;
                case "FPS_TARGET": case "FPS_LIMIT": case "FPS_DECOUPLE": case "FPSLOCKER": case "FPS_HOLD60":
                case "PRESENT_HZ": case "PRESENT_INTERVAL": case "VK_LAYER": case "VK_PSO_ASYNC":
                case "AUTO_MODE": case "DRS": case "SCENE_HOLD": case "OPMODE": case "VK_RAM_SAVER":
                case "VK_RAM_BUDGET_MB": case "VK_TEX_SOFT_AUTO":
                case "VK_TEX_SOFT": case "VK_TEX_SOFT_LEVELS": case "VK_STRETCH": case "VK_PICTURE_SIZE":
                    settings.put(key, value.matches("-?\\d{1,5}(?:[.,]\\d{1,5})?|auto|display|sharp|fast|on|off")
                            ? value : "custom");
                    break;
            }
        }
        StringBuilder out = new StringBuilder();
        for (Map.Entry<String, String> e : settings.entrySet()) out.append(' ').append(e.getKey()).append('=').append(e.getValue());
        return out.toString();
    }

    static String last(String log, String marker) {
        return last(log, marker, log.length());
    }

    private static String last(String log, String marker, int before) {
        int i = log.lastIndexOf(marker, before - 1);
        if (i < 0) return "";
        int end = log.indexOf('\n', i);
        return log.substring(i + marker.length(), end < 0 ? log.length() : end).trim();
    }

    static String driver(String log) {
        String actual = last(log, "[vk] driver: ");
        if (!actual.isEmpty()) return actual;
        String picked = last(log, "[nxlaunch] GPU driver: ");
        if (picked.isEmpty()) return "";
        return "Selected at launch: " + picked.split(" \\((?:picked in the launcher|\\[path\\])", 2)[0];
    }

    // Android's most recent sample can predate the exit. Zero means Android never sampled this process.
    static String sampledRss(long kb) {
        return kb > 0 ? " androidSampleRssMiB=" + (kb >> 10) : "";
    }

    static String gpuExit(int reason, int status, long rssKb) {
        String kind = switch (reason) {
            case ExitNotice.NONE -> "unavailable";
            case ExitNotice.SIGNALED -> "signaled";
            case ExitNotice.LOW_MEMORY -> "low-memory";
            case ExitNotice.CRASH -> "java-crash";
            case ExitNotice.CRASH_NATIVE -> "native-crash";
            case ExitNotice.ANR -> "anr";
            case ExitNotice.EXIT_SELF -> "self";
            default -> "other";
        };
        return "\n[report] last GPU compiler disconnect exit=" + kind
                + (reason == ExitNotice.NONE ? "" : " androidReason=" + reason + " status=" + status)
                + (reason == ExitNotice.SIGNALED && status > 0 && status <= 64 ? " signal=" + status : "")
                + sampledRss(rssKb);
    }

    private static void fact(StringBuilder out, String log, String marker) {
        fact(out, log, marker, log.length());
    }

    private static void fact(StringBuilder out, String log, String marker, int before) {
        String value = last(log, marker, before);
        if (!value.isEmpty()) out.append(ReportLog.limit(marker + value, 300)).append('\n');
    }

    // A stripped host or driver prints an absolute address followed by (library.so+offset).
    // Use just the stable offsets. A fault address or heuristic stack scan is not a frame.
    private static void frames(StringBuilder out, LogDigest.Crash crash) {
        if (crash == null) return;
        int pc = crash.text.indexOf(" pc=");
        String registers = pc < 0 ? "" : crash.text.substring(pc);
        Matcher m = ReportLog.MODULE.matcher(registers + " " + crash.backtrace);
        LinkedHashSet<String> frames = new LinkedHashSet<>();
        while (frames.size() < 5 && m.find()) frames.add(m.group());
        if (!frames.isEmpty()) out.append("Native frames: ").append(String.join(" ", frames)).append('\n');
    }

    public enum Source {
        IN_GAME("in-game snapshot"), PREVIOUS("previous run"), EXIT_PROMPT("exit prompt"),
        START_ERROR("startup error"), AUTOMATIC("automatic crash");

        final String label;
        Source(String label) { this.label = label; }
    }

    static final class Game {
        final String digest, end;
        Game(String digest, String end) { this.digest = digest; this.end = end; }
    }

    /** The exit record belongs to just one run. Never pair its crash or consent with an older log. */
    static boolean matches(Map<String, String> record, File log) {
        if (log == null || !log.getName().equals(record.get("log"))
                || !log.getName().startsWith(record.get("title") + "-")) return false;
        try {
            long start = Long.parseLong(record.get("start"));
            return Integer.parseInt(record.get("pid")) > 0 && start > 0 && log.lastModified() >= start;
        } catch (NumberFormatException e) { return false; }
    }

    /** Why a report comes without a log */
    static String noLog(Map<String, String> record, File log) {
        if (!record.containsKey("start")) return "no record of this start";
        if (!record.containsKey("log")) return "the start ended before its log was named";
        return log == null ? "the log file is gone or was never made" : log.length() == 0 ? "the log file is empty" : "the log file belongs to another start";
    }

    static final String[] GAME_PROBLEMS = {"closed by itself", "froze", "black screen", "picture wrong or parts missing", "slow or stuttering", "sound", "controls", "saves", "other"};
    static final String[] PREPARE_PROBLEMS = {"stuck or very slow", "starts over again", "stops or closes", "other"};

    /** The end alone does not say what the player saw */
    static boolean asks(String what, String end) { return what.equals("game") ? needsContext(end) || end.equals("start failed") : !end.endsWith(" failed"); }

    static boolean needsContext(String end) {
        return switch (end) {
            case "in-game snapshot", "unknown", "stopped", "normal exit", "killed" -> true;
            default -> false;
        };
    }

    private static String end(LogDigest.Verdict v) {
        if (v.crash) return "crash";
        return switch (v.kind) {
            case "snapshot" -> v.label;
            case "driver_lost" -> "GPU loss";
            case "out_of_memory" -> "low memory";
            case "anr" -> "ANR";
            case "normal_exit" -> "normal exit";
            case "host_fatal" -> "host fatal";
            case "host_error" -> "host error";
            case "hang", "killed", "stopped" -> v.kind;
            default -> "unknown";
        };
    }

    // The regular post-exit digest assumes the process ended. No such claim for a snapshot.
    private static LogDigest.Verdict snapshot(String label) {
        LogDigest.Verdict v = new LogDigest.Verdict();
        v.kind = "snapshot";
        v.label = label;
        return v;
    }

    // crash_off prints either an address or a module/symbol with its offset, including 0 at the base.
    private static final Pattern FRAME = Pattern.compile("(?:[A-Za-z0-9_.$-]{1,256}\\+)?(?:0|0x[0-9a-fA-F]{1,16})");

    private static boolean hasFrame(LogDigest.Crash crash) {
        if (crash == null) return false;
        if (crash.pc != null && FRAME.matcher(crash.pc).matches()) return true;
        for (String frame : crash.bt) if (FRAME.matcher(frame).matches()) return true;
        return false;
    }

    // Rule out known stops before starting a log scan, especially after a low-memory kill.
    // The host can write a full crash block before the process dies, leaving state=running.
    public static boolean automaticCandidate(Map<String, String> record, int reason, int status, String description) {
        String state = record.get("state");
        if (ExitNotice.stopRequested(record) || !("running".equals(state) || "native".equals(state) || "java".equals(state))
                || ExitNotice.memoryKill(reason, status, description)) return false;
        return switch (reason) {
            case ExitNotice.CRASH, ExitNotice.CRASH_NATIVE, ExitNotice.NONE, ExitNotice.UNKNOWN -> true;
            case ExitNotice.SIGNALED -> faultSignal(status);
            case ExitNotice.EXIT_SELF -> faultSignal(status - 128);
            default -> false;
        };
    }

    private static boolean faultSignal(int signal) {
        // Only the fault signals handled in nxlaunch.c, never a watchdog or a process kill.
        return switch (signal) {
            case 4, 5, 6, 7, 8, 11 -> true;
            default -> false;
        };
    }

    // A signal alone is not evidence of a crash. Match the handler's signal or _exit(128 + signal).
    private static boolean confirmed(LogDigest d, Map<String, String> record, int reason, int status, String description) {
        if (!automaticCandidate(record, reason, status, description)) return false;
        int signal;
        switch (reason) {
            case ExitNotice.CRASH, ExitNotice.CRASH_NATIVE -> { return true; }
            case ExitNotice.NONE, ExitNotice.UNKNOWN -> {
                if (ExitNotice.selfExplained(record) || d.java != null && !d.java.trace.isEmpty()) return true;
                if (!hasFrame(d.crash)) return false;
                signal = d.crash.sig;
            }
            case ExitNotice.SIGNALED -> signal = status;
            case ExitNotice.EXIT_SELF -> signal = status - 128;
            default -> { return false; }
        }
        return faultSignal(signal) && (d.crash != null ? d.crash.sig == signal
                : "native".equals(record.get("state")) && Integer.toString(signal).equals(record.get("sig")));
    }

    static Game game(LogDigest d, String title, String log, Map<String, String> record,
                     int reason, int status, String description, boolean background, Source source) throws IOException {
        d.name = title;
        d.bytes = log.getBytes(StandardCharsets.UTF_8).length;
        d.feedText(log);
        LogDigest.Verdict v = switch (source) {
            case IN_GAME -> snapshot(source.label);
            case START_ERROR -> snapshot("start failed");
            default -> d.verdict(record, reason, status, description, background);
        };
        if (v.kind.equals("cut_short")) v = snapshot("unknown");
        if (source == Source.AUTOMATIC && (!v.crash || !confirmed(d, record, reason, status, description)))
            throw new IOException();
        return new Game(summary(d, v, log, source), end(v));
    }

    private static String summary(LogDigest d, LogDigest.Verdict v, String log, Source source) {
        String rendered = d.render(v);
        StringBuilder out = new StringBuilder("[report] source ").append(source.label).append('\n');
        fact(out, log, "[report] Asterwake ");
        fact(out, log, "[nxlaunch] build ");
        fact(out, log, "[nxlaunch] nxnative ");
        fact(out, log, "[nxlaunch] run ");
        fact(out, log, "[report] exit ");
        fact(out, log, "[report] Start failed: ");
        frames(out, d.crash);
        for (String sample : d.memory) out.append(sample).append('\n');
        // Put the verdict and crash ahead of long override lists. Keep the full settings in the log.
        int at = rendered.indexOf("-- verdict");
        if (at < 0) return out + rendered;
        int before = LogDigest.firstCrash(log);
        int reset = ReportLog.gpuReset(log, before);
        String verdict = ReportLog.limit(rendered.substring(at), 1850);
        out.append(verdict).append('\n');
        if (reset >= 0) {
            int end = log.indexOf('\n', reset);
            String fault = ReportLog.limit(log.substring(reset, end < 0 ? log.length() : end), 300);
            if (!verdict.contains(fault)) out.append(fault).append('\n');
        }
        if (d.ramSaver != null) out.append(d.ramSaver).append('\n');
        for (String metric : ReportLog.RUN_METRICS) fact(out, log, metric, before);
        fact(out, log, "[nxlaunch] texture detail ");
        fact(out, log, "[nxlaunch] settings:");
        fact(out, log, "[nxlaunch] resolution ");
        fact(out, log, "[nxlaunch] frame generation: ");
        return out.append(rendered, 0, at).toString();
    }

    // The small exit record may be the only evidence when a signal arrives before
    // the host can write its crash block. Do not copy the raw record or exception message.
    static String exitDetails(Map<String, String> record) {
        StringBuilder result = new StringBuilder();
        if (ExitNotice.stopRequested(record)) result.append(" stopRequested=true");
        if ("native".equals(record.get("state"))) {
            for (String key : new String[]{"sig", "addr", "pc"}) {
                String value = record.get(key);
                if (value != null && value.matches(key.equals("sig") ? "\\d{1,2}" : "0x[0-9a-fA-F]{1,16}"))
                    result.append(' ').append(key).append('=').append(value);
            }
        } else if ("java".equals(record.get("state"))) {
            String cls = record.getOrDefault("exception", "").split(":", 2)[0];
            if (cls.matches("[\\w.$]{1,200}")) result.append(" exception=").append(cls);
        }
        return result.toString();
    }

    private static final List<String> PREPARE_MARKERS = List.of("[prepare] ", "[vk] driver: ", "[vk] prepare limit: ");

    static String prepare(String log) {
        if (log.length() <= 4096) return log;
        // Keep the checkpoint as well as the first error and the end of the tool output.
        String excerpt = ReportLog.compact(log, 4096);
        // Long driver descriptions can push the stopping condition out of the excerpt.
        StringBuilder missed = new StringBuilder();
        for (String marker : PREPARE_MARKERS)
            if (!last(log, marker).equals(last(excerpt, marker))) fact(missed, log, marker);
        return ReportLog.limit(missed.append(excerpt).toString(), 4096);
    }
}
