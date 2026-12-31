package dev.nxnative.android.updates;

import java.nio.charset.StandardCharsets;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** The part of Android's own trace of a dead process that names the code: the main thread of an "app not responding" and what it waited for, or the crashing thread
 *  of a native crash. Registers, memory, open files, log lines and other processes in the trace are never read out. */
final class ExitTrace {
    private ExitTrace() {}

    private static final int FRAMES = 40;
    // Folders say who installed what. 16 digits of a build ID find the library, and a longer run of hex digits is removed as a possible key.
    private static final Pattern FOLDER = Pattern.compile("/[^\\s()]*/(?=[^/\\s()]+)");
    private static final Pattern BUILD_ID = Pattern.compile("(BuildId: [0-9a-f]{16})[0-9a-f]+");

    /** A reason in Android's words without the names of other apps on the phone */
    static String reason(String text) {
        return ReportLog.limit(text.replace('\n', ' ').replaceAll("\\b(?!dev\\.|android\\.)[a-zA-Z]\\w*(?:\\.\\w+){2,}", "[app]"), 300);
    }

    private static String frame(String line) {
        return BUILD_ID.matcher(FOLDER.matcher(line).replaceAll("")).replaceAll("$1");
    }

    /** Android's text of an app that stopped responding: why, the main thread, and the threads that hold the locks it waits for */
    static String notResponding(String trace) {
        StringBuilder out = new StringBuilder();
        Matcher why = Pattern.compile("(?m)^Subject: (.*)$").matcher(trace);
        if (why.find()) out.append("[android] ").append(reason(why.group(1))).append('\n');
        Set<String> threads = new LinkedHashSet<>(Set.of("1"));
        for (int n = 0; n < 4 && n < threads.size(); n++) {
            String id = threads.toArray(new String[0])[n];
            Matcher head = Pattern.compile("(?m)^\"[^\\n]*\" [^\\n]*\\btid=" + id + " [^\\n]*$").matcher(trace);
            if (!head.find()) continue;
            int end = trace.indexOf("\n\n", head.start()), lines = 0;
            for (String line : trace.substring(head.start(), end < 0 ? trace.length() : end).split("\n")) {
                if (line.startsWith("  | ")) continue;   // scheduling and stack addresses
                if (++lines > FRAMES) break;
                out.append("[android] ").append(ReportLog.limit(frame(line), 300)).append('\n');
                Matcher held = Pattern.compile("held by thread (\\d+)").matcher(line);
                if (held.find()) threads.add(held.group(1));
            }
        }
        return out.toString();
    }

    /** Android's record of a native crash (a protobuf message, Tombstone of debuggerd): the signal, the causes Android names and the crashing thread's frames */
    static String nativeCrash(byte[] tombstone) {
        StringBuilder out = new StringBuilder();
        long tid = -1;
        for (Field f = new Field(tombstone); f.next(); ) if (f.number == 6) tid = f.value;
        for (Field f = new Field(tombstone); f.next(); ) {
            if (f.number == 10) {
                String name = "", code = "";
                for (Field s = f.message(); s.next(); ) {
                    if (s.number == 2) name = s.text();
                    if (s.number == 4) code = s.text();
                }
                out.append("[android] signal ").append(name).append(' ').append(code).append('\n');
            } else if (f.number == 14) {
                out.append("[android] abort message: ").append(ReportLog.limit(f.text().replace('\n', ' '), 400)).append('\n');
            } else if (f.number == 15) {
                for (Field s = f.message(); s.next(); )
                    if (s.number == 1) out.append("[android] cause: ").append(ReportLog.limit(s.text().replace('\n', ' '), 300)).append('\n');
            } else if (f.number == 16) thread(out, f.message(), tid);
        }
        return out.toString();
    }

    private static void thread(StringBuilder out, Field entry, long tid) {
        long id = -1;
        Field thread = null;
        while (entry.next()) {
            if (entry.number == 1) id = entry.value;
            if (entry.number == 2) thread = entry.message();
        }
        if (id != tid || thread == null) return;
        for (int n = 0; thread.next(); ) {
            if (thread.number == 2) out.append("[android] thread ").append(thread.text()).append('\n');
            if (thread.number != 4 || n >= FRAMES) continue;
            long pc = 0, offset = 0;
            String function = "", file = "", build = "";
            for (Field f = thread.message(); f.next(); ) {
                switch (f.number) {
                    case 1 -> pc = f.value;
                    case 4 -> function = f.text();
                    case 5 -> offset = f.value;
                    case 6 -> file = f.text();
                    case 8 -> build = f.text();
                    default -> { }
                }
            }
            String at = "#" + n++ + " " + file + "+0x" + Long.toHexString(pc) + (function.isEmpty() ? "" : " (" + ReportLog.limit(function, 160) + "+" + offset + ")")
                    + (build.isEmpty() ? "" : " (BuildId: " + build + ")");
            out.append("[android] ").append(frame(at)).append('\n');
        }
    }

    /** The fields of one protobuf message in order. A damaged or cut message ends early */
    private static final class Field {
        private final byte[] data;
        private final int end;
        private int at, from, size;
        int number;
        long value;

        Field(byte[] data) { this(data, 0, data.length); }
        private Field(byte[] data, int at, int end) { this.data = data; this.at = at; this.end = end; }

        private long varint() {
            long v = 0;
            for (int shift = 0; shift < 64 && at < end; shift += 7) {
                byte b = data[at++];
                v |= (long) (b & 127) << shift;
                if (b >= 0) return v;
            }
            at = end + 1;
            return 0;
        }

        boolean next() {
            if (at >= end) return false;
            long key = varint();
            number = (int) (key >>> 3);
            size = 0;
            from = at;
            switch ((int) key & 7) {
                case 0 -> value = varint();
                case 1 -> at += 8;
                case 2 -> {
                    long n = varint();
                    if (n < 0 || n > end - at) return false;
                    from = at;
                    size = (int) n;
                    at += size;
                }
                case 5 -> at += 4;
                default -> { return false; }
            }
            return at <= end;
        }

        String text() { return new String(data, from, size, StandardCharsets.UTF_8); }
        Field message() { return new Field(data, from, from + size); }
    }
}
