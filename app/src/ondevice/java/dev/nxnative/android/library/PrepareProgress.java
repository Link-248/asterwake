package dev.nxnative.android.library;

import dev.nxnative.android.base.Words;

import java.text.NumberFormat;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** The tools' progress lines and the current run's rate. */
public final class PrepareProgress {
    private static final Pattern LINE = Pattern.compile("^progress:? (\\d+)(?: |/)(\\d+)(?: (\\S+)(?: (.+))?)?$");
    private static final Pattern ARCHIVE = Pattern.compile("(\\d+) (\\d+) (.+)");
    private static final Pattern MODULE = Pattern.compile("rewriting ([^/\\\\]+) \\((\\d+) of (\\d+)\\)");
    private static final Pattern COPY = Pattern.compile("copying the shader library into the pack: ([\\d,]+) of ([\\d,]+) MB");
    static final long STALL_MS = 15_000, MAX_GAP_MS = 60_000;

    public static final class Line {
        final long done, total;
        public final String kind, detail;

        Line(long done, long total, String kind, String detail) {
            this.done = done;
            this.total = total;
            this.kind = kind;
            this.detail = detail;
        }
    }

    public static Line parse(String text) {
        Matcher m = LINE.matcher(text);
        if (!m.matches()) return null;
        try {
            return new Line(Long.parseLong(m.group(1)), Long.parseLong(m.group(2)),
                    m.group(3) == null ? "" : m.group(3), m.group(4) == null ? "" : m.group(4));
        } catch (NumberFormatException e) {
            return null;
        }
    }

    static Line pack(String note) {
        Matcher m = COPY.matcher(note);
        if (m.matches()) {
            long total = Long.parseLong(m.group(2).replace(",", ""));
            if (total == 0) return new Line(1, 3, "pack-tasks", "copy");
            return new Line(Long.parseLong(m.group(1).replace(",", "")), total, "pack-mb", "");
        }
        switch (note) {
            case "checking the rewritten code": return new Line(0, 3, "pack-tasks", "");
            case "checking the shader library": return new Line(1, 3, "pack-tasks", "");
            case "writing the pack's list of files": return new Line(2, 3, "pack-tasks", "");
            default: return null;
        }
    }

    public static String module(String note) {
        Matcher m = MODULE.matcher(note);
        return m.matches() ? m.group(1) : null;
    }

    static String moduleText(String note) {
        Matcher m = MODULE.matcher(note);
        return m.matches() ? m.group(1) + " (" + of(m.group(2), m.group(3)) + ")" : note;
    }

    public static String rewritePhase(String log) {
        int end = log.lastIndexOf('\n');
        while (end >= 0) {
            int start = log.lastIndexOf('\n', end - 1);
            Line p = parse(log.substring(start + 1, end).trim());
            if (p != null && !rewriteText(p.kind).isEmpty()) return p.kind;
            end = start;
        }
        return "";
    }

    static String rewriteText(String phase) {
        switch (phase) {
            case "load": return Words.s("prepare_rewrite_load", "Loading code");
            case "x18": return Words.s("prepare_rewrite_registers", "Adjusting register use");
            case "scan": return Words.s("prepare_rewrite_scan", "Scanning instructions");
            case "functions": return Words.s("prepare_rewrite_functions", "Analyzing functions");
            case "sites": return Words.s("prepare_rewrite_sites", "Finding patch locations");
            case "spin": return Words.s("prepare_rewrite_spin", "Checking wait loops");
            case "write": return Words.s("prepare_rewrite_write", "Writing patched code");
            default: return "";
        }
    }

    static String archiveText(String detail) {
        Matcher m = ARCHIVE.matcher(detail);
        return m.matches() ? Words.s("prepare_progress_archive", "%1$s (%2$s of %3$s archives)", m.group(3), m.group(1), m.group(2)) : "";
    }

    static String byteText(long done, long total) {
        boolean gb = total >= 1_000_000_000L;
        double unit = gb ? 1_000_000_000.0 : 1_000_000.0;
        NumberFormat n = NumberFormat.getNumberInstance();
        n.setMaximumFractionDigits(2);
        String d = n.format(done / unit), t = n.format(total / unit);
        return gb ? Words.s("prepare_progress_gb", "%1$s of %2$s GB", d, t)
                  : Words.s("prepare_progress_mb", "%1$s of %2$s MB", d, t);
    }

    static String of(String done, String total) {
        return Words.s("settings_mb_of_mb", "%1$s of %2$s", done, total);
    }

    static String number(long count) { return NumberFormat.getIntegerInstance().format(count); }

    private static String minutes(long m) {
        if (m < 60) return Words.s("prepare_progress_minutes", "%1$s min", number(m));
        return Words.s("prepare_progress_hours", "%1$s h %2$s min", number(m / 60), number(m % 60));
    }

    static String etaText(long seconds) {
        if (seconds < 0) return "";
        if (seconds < 60) return Words.s("prepare_under_a_minute_left", "under a minute left");
        return Words.s("prepare_progress_time_left", "about %1$s left", minutes(Math.round(seconds / 60.0)));
    }

    static String timeText(long elapsed, long eta) {
        String time = Words.s("prepare_progress_so_far", "%1$s so far", elapsed < 60 ? Words.s("prepare_progress_seconds", "%1$s s", number(elapsed)) : minutes(elapsed / 60));
        String left = etaText(eta);
        return left.isEmpty() ? time : time + " · " + left;
    }

    static long freshEta(long now, long moved, long eta, long stall) {
        return moved <= 0 || now < moved || now - moved >= stall ? -1 : eta;
    }

    static final class Rate {
        private String kind = "";
        private long total, done, started, windowAt, windowDone;
        long moved;
        private double rate;
        private long gap;   // the usual time between two reports that moved, in ms
        private int steady;

        /** Without progress for this long the estimate no longer holds. A phone that reports every ten seconds or more is slow, not stalled */
        long stall() { return Math.max(STALL_MS, 3 * gap); }

        long update(long now, long n, long max, String part) {
            if (max <= 0 || n >= max) { total = 0; return -1; }
            boolean same = total == max && kind.equals(part) && n >= done;
            boolean stalled = now - moved >= stall();
            // Learnt from a stall too, or a phone that always takes longer would restart for ever
            if (!same) gap = 0;
            else if (n > done) gap = gap == 0 ? Math.min(MAX_GAP_MS, now - moved) : (4 * gap + Math.min(MAX_GAP_MS, now - moved)) / 5;
            if (!same || stalled) {
                kind = part;
                total = max;
                done = windowDone = n;
                started = windowAt = moved = now;
                rate = 0;
                steady = 0;
                return -1;
            }
            if (n > done) moved = now;
            done = n;
            if (now - windowAt >= Math.max(5_000, 3 * gap - 15_000) && n > windowDone) {   // several reports a sample: one alone says little when they are uneven
                double sample = (double) (n - windowDone) / (now - windowAt);
                boolean similar = rate > 0 && sample >= rate / 2 && sample <= rate * 2;
                steady = similar ? steady + 1 : 0;
                // Bound the effect of a single burst while the average catches up with lasting changes.
                rate = rate == 0 ? sample : rate * 0.8 + 0.2 * Math.max(rate / 2, Math.min(rate * 2, sample));
                windowAt = now;
                windowDone = n;
            }
            return now - started >= 30_000 && steady >= 2 ? Math.round((max - n) / rate / 1000) : -1;
        }
    }
}
