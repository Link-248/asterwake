package dev.nxnative.android.updates;

import dev.nxnative.android.base.ExitNotice;
import dev.nxnative.android.base.LogDigest;
import dev.nxnative.android.library.LogWindow;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.GZIPOutputStream;

/** Read only run logs or a known Prepare stage. No directory archives, command output or digest sidecars. */
final class ReportLog {
    private static final Pattern RUN = Pattern.compile("[0-9A-F]{16}-[0-9]{8}-[0-9]{6}\\.log");
    private static final Pattern STEP = Pattern.compile("(?:identify|rewrite|split|shaders|pack|glslc|gpu)\\.log");
    // The Java tools append records. Native.openLog replaces the whole run or compiler file.
    private enum LogKind {
        RUN(null), COMPILER(null),
        TOOL("(?m)^== \\d{4}-\\d{2}-\\d{2} \\d{2}:\\d{2}:\\d{2} [^\\n]{0,256}, engine "),
        GPU_STATUS("(?m)^\\[pack\\] ");

        final Pattern header;
        LogKind(String header) { this.header = header == null ? null : Pattern.compile(header); }
    }
    private static final int CHUNK = 1024 * 1024;
    private static final int SCAN = 32 * CHUNK;
    private static final int MAX_LINE = 4096;
    private static final String OMITTED = "[memory omitted]";
    private static final String GAP = "\n[log excerpt]\n";
    // crash.c prints the pointer targets and stack one word at a time. A kill can truncate
    // a row, and another logger can insert a record before the remaining indented words.
    private static final Pattern MEMORY = Pattern.compile(
            "\\[dm\\]\\s+(?:\\*x\\d+:|fp=\\S+\\s+0x100 bytes below sp:|0x[0-9a-f]+ (?:stack sp\\+|x\\d+ \u2192 128 bytes from ))|"
            + "(?:\\[dm\\]\\s+| )[0-9a-fA-F]{1,16}(?: [0-9a-fA-F]{1,16}){0,3}(?=\\[|$)");
    private static final Pattern SECRET = Pattern.compile(
            "(?i)(?:dm_(?:user\\w*|nick|display_name|coop\\w*|keys|oodle_adb_serial)\\b|\\b(?:password|passwd|authorization|bearer|secret|token|cookie|private key)\\b|"
            + "(?:keys?|kek|rights_id|token|secret|cookie|authorization|passwd|password|passphrase|credential)[\\w.-]*[\\s\"']*[:=]|"
            + "(?:prod|title)\\.keys|[a-f0-9]{32,}|(?:github_pat_|gh[pousr]_)[\\w]+|"
            + "(?:\\b[0-9a-f]{2}[ ,:-]+){15}[0-9a-f]{2}\\b)");
    private static final Pattern OWNER = Pattern.compile(
            "(?i)\\b(?:user(?:[ _-]?name)?|nick(?:name)?|account|serial(?:[ _-]?number)?|ssid|android_id)\\s*[\"']?\\s*[:=].*");
    // Paths can contain whitespace. Do not try to guess which part of an absolute path is public.
    private static final Pattern PATH = Pattern.compile(
            "(?i)(?:\\b(?:content|file|https?)(?:://|%3a)|\\b(?:primary:|fd:\\d+/|[a-z][\\w.-]{0,31}:/)|[a-z]:[\\\\/]|\\\\\\\\|%(?:25)*(?:2f|5c)|"
            + "/(?:storage|mnt|sdcard\\d*|extsdcard|data|Users|home|private|var|media|Android|storage_emulated)(?:[/\\\\]|$)).*");
    // Retain a known OS error after the path, never arbitrary trailing text (file names can contain spaces).
    private static final Pattern OS_ERROR = Pattern.compile(
            "(?i)(?:[: (]|^)(Permission denied|Operation not permitted|No space left on device|No such file or directory|"
            + "Read-only file system|Input/output error|Too many open files|File exists|Not a directory|Is a directory|"
            + "Invalid argument|Cannot allocate memory|ENOSPC|EACCES|EPERM|EROFS|EIO|ENOENT|ENOMEM|EMFILE)\\)?$");
    private static final Pattern OTHER_APPS = Pattern.compile("(\\[nxlaunch\\] kept beside the game: ).*");
    private static final Pattern EMAIL = Pattern.compile("[^\\s<>]+@[^\\s<>]+");
    private static final String IPV4 = "(?:\\d{1,3}\\.){3}\\d{1,3}";
    private static final Pattern ADDRESS = Pattern.compile(
            "(?i)(?<![0-9a-f])(?:[0-9a-f]{4}-[0-9a-f]{4}(?![0-9a-f])|" + IPV4 + "|"
            + "(?=[0-9a-f:]{0,39}[0-9a-f])(?:[0-9a-f]{0,4}:){2,7}(?:" + IPV4
            + "|[0-9a-f]{0,4})(?:%[\\w.-]+)?(?![a-z0-9_:]))");
    private static final Pattern CONTROLS = Pattern.compile("[\\p{Cc}\\u202a-\\u202e\\u2066-\\u2069]");
    private final List<Pattern> names = new ArrayList<>();

    void hide(String name) {
        if (name == null || name.isEmpty()) return;
        String quoted = Pattern.quote(name);
        if (name.length() < 3) quoted = "(?<![\\p{L}\\d])" + quoted + "(?![\\p{L}\\d])";
        names.add(Pattern.compile(quoted, Pattern.CASE_INSENSITIVE | Pattern.UNICODE_CASE));
    }

    static boolean override(String line) { return line.startsWith("[env.txt]"); }

    static String maskPath(String s) {
        // hle_fs prints the mounted path first. Return fixed categories only, never file bytes or a substitute path.
        if (s.startsWith("[dm] [RED] fs ") || s.startsWith("[RED] fs ")) {
            String prefix = s.startsWith("[dm] ") ? "[dm] [RED] fs [path]: " : "[RED] fs [path]: ";
            if (s.contains(" is not a zstd stream (begins ")) return prefix + "invalid zstd stream";
            if (s.contains(" is marked damaged in its image (it failed a hash check")) return prefix + "failed image hash check";
            if (s.contains(": cannot decompress it from ")) return prefix + "decompression failed";
            if (s.contains(" is a known damaged file: served as ")) return prefix + "substitute for damaged file";
        }
        Matcher path = PATH.matcher(s);
        if (!path.find()) return s;
        Matcher reason = OS_ERROR.matcher(path.group());
        return s.substring(0, path.start()) + "[path]" + (reason.find() ? ": " + reason.group(1) : "");
    }

    private String line(String raw) {
        if (raw.length() > MAX_LINE) return "[long line removed]";
        String s = CONTROLS.matcher(raw).replaceAll(" ").replace("\\/", "/");
        if (override(s) || SECRET.matcher(s).find()) return "[sensitive line removed]";
        s = OTHER_APPS.matcher(maskPath(s)).replaceAll("$1[app]");
        s = OWNER.matcher(s).replaceAll("[private]");
        if (s.contains("@")) s = EMAIL.matcher(s).replaceAll("[email]");
        Matcher address = ADDRESS.matcher(s);
        if (address.find()) {
            StringBuffer clean = new StringBuffer();
            do {
                String value = address.group();
                // Timestamps in Prepare and native traces are useful for stalls and interrupted attempts.
                if (!value.matches("[0-2]?\\d:[0-5]\\d:[0-5]\\d")) address.appendReplacement(clean, "[address]");
            } while (address.find());
            s = address.appendTail(clean).toString();
        }
        for (Pattern name : names) s = name.matcher(s).replaceAll("[user]");
        return s;
    }

    String clean(String raw) {
        if (raw == null || raw.isEmpty()) return "";
        StringBuilder out = new StringBuilder();
        boolean dump = false, omitted = false;
        for (String row : raw.split("\\r\\n?|\\n")) {
            dump = (dump && row.startsWith(" ")) || MEMORY.matcher(row).lookingAt();
            String kept = dump ? memory(row) : line(row);
            if (!omitted || !kept.equals(OMITTED)) out.append(kept).append('\n');   // one mark for a block of them
            omitted = kept.equals(OMITTED);
        }
        return out.toString().trim();
    }

    /** Code by module and offset: names no place in memory and nothing of the player's */
    static final Pattern MODULE = Pattern.compile(
            "\\b(?:[A-Za-z0-9_.-]{1,96}\\.so|main|sdk|subsdk\\d*|rtld)\\+0x[0-9a-fA-F]{1,16}\\b");

    // A word of memory can be part of a name. One that points into a program says which class or function was there, and a zero that nothing was.
    private static String memory(String row) {
        StringBuilder out = new StringBuilder();
        boolean code = false;
        for (String word : row.trim().split("\\s+")) {
            if (word.isEmpty() || word.equals("[dm]")) continue;
            Matcher at = MODULE.matcher(word);
            boolean known = at.find();
            code |= known;
            out.append(' ').append(known ? at.group() : word.matches("0(?:x0)?") ? "0" : word.matches("\\*x\\d{1,2}:") ? word : "?");
        }
        return code ? "[memory]" + out : OMITTED;
    }

    String field(String raw, int max) {
        String s = clean(raw).replace('\n', ' ');
        return limit(s, max);
    }

    // Fit both limits before computing a digest or asking the user to review. Redaction and
    // UTF-8 encoding can each expand text. The final fallback fits even at 3 bytes per UTF-16 unit.
    static String snapshot(String sanitized) throws IOException {
        for (int limit : new int[]{480, 176, 60}) {
            String s = compact(sanitized, limit * 1024);
            if (s.getBytes(StandardCharsets.UTF_8).length <= 512 * 1024 && gzip(s).length <= 192 * 1024) return s;
        }
        throw new IOException();
    }

    static byte[] gzip(String log) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (GZIPOutputStream gz = new GZIPOutputStream(bytes)) {
            gz.write(log.getBytes(StandardCharsets.UTF_8));
        }
        return bytes.toByteArray();
    }

    static String limit(String s, int max) {
        if (s.length() <= max) return s;
        int end = max - 1;
        if (Character.isHighSurrogate(s.charAt(end - 1))) end--;
        return s.substring(0, end) + "…";
    }

    static File newest(File dir, String title) {
        File[] logs = dir.listFiles((d, n) -> RUN.matcher(n).matches() && (title == null || n.startsWith(title + "-")));
        File newest = null;
        if (logs != null) for (File f : logs) {
            if (Files.isRegularFile(f.toPath(), LinkOption.NOFOLLOW_LINKS)
                    && (newest == null || f.lastModified() > newest.lastModified())) newest = f;
        }
        return newest;
    }

    String game(File dir, File file, String title) throws IOException {
        if (file == null || !dir.equals(file.getParentFile()) || !RUN.matcher(file.getName()).matches()
                || !file.getName().startsWith(title + "-")) throw new IOException();
        return read(file, LogKind.RUN, 0);
    }

    String prepareText(String raw) {
        PrepareFacts facts = new PrepareFacts();
        String body = facts.scan(raw);
        return clean(facts.summary() + body);
    }

    String prepareLogs(File dir, String step, LogWindow attempt, boolean running) throws IOException {
        String tool = LogWindow.tool(step), compiler = LogWindow.compiler(step);
        if (step.equals("gpu")) {
            // A failed bind has only the final pack status. While running, that status may be a prior cancellation.
            String gpu = section(dir, compiler, attempt, LogKind.COMPILER);
            return running ? gpu : gpu + section(dir, tool, attempt, LogKind.GPU_STATUS);
        }
        String lines = section(dir, tool, attempt, LogKind.TOOL);
        return compiler == null ? lines : lines + section(dir, compiler, attempt, LogKind.COMPILER);
    }

    private String section(File dir, String step, LogWindow attempt, LogKind kind) throws IOException {
        String leaf = step + ".log";
        if (!STEP.matcher(leaf).matches()) throw new IOException();
        File file = new File(new File(dir, "logs"), leaf);
        long modified = file.lastModified();
        if (modified == 0 || modified + 2000 < attempt.start) return "";
        boolean compiler = kind == LogKind.COMPILER;
        if (compiler && modified == attempt.previousCompiler) return "";
        String lines = read(file, kind, compiler ? 0 : attempt.offset);
        return lines.isEmpty() ? "" : "\n[report] " + leaf + "\n" + lines;
    }

    private String read(File file, LogKind kind, long from) throws IOException {
        if (!file.toPath().toAbsolutePath().equals(file.toPath().toRealPath())
                || !Files.isRegularFile(file.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException();
        try (FileChannel ch = FileChannel.open(file.toPath(), StandardOpenOption.READ, LinkOption.NOFOLLOW_LINKS)) {
            // Scan in bounded windows so a long spam burst cannot push the first failure out of
            // memory. Never start an excerpt halfway through a line (it might contain a key).
            // Tools append attempts, so scan the newest windows for their last header.
            boolean appended = kind.header != null;
            long n = ch.size();
            if (from >= n) return "";
            // Include the delimiter, never a partial line if the file changed under a saved offset.
            long offset = appended ? Math.max(Math.max(0, from - 1), n - SCAN) : 0;
            boolean partial = from > 0 || offset > 0;
            String excerpt = offset > from ? GAP : "";
            PrepareFacts facts = kind == LogKind.RUN || kind == LogKind.GPU_STATUS ? null : new PrepareFacts();
            ByteBuffer buffer = ByteBuffer.allocate((int) Math.min(CHUNK, n - offset));
            while (offset < n) {
                if (Thread.currentThread().isInterrupted()) throw new IOException();
                if (!appended && offset >= SCAN - 4 * CHUNK && n > SCAN && offset < n - 4 * CHUNK) {
                    offset = n - 4 * CHUNK;
                    excerpt += GAP;
                    partial = true;
                }
                int count = (int) Math.min(CHUNK, n - offset);
                buffer.clear();
                buffer.limit(count);
                ch.position(offset);
                while (buffer.hasRemaining()) if (ch.read(buffer) <= 0) throw new IOException();
                byte[] bytes = buffer.array();
                for (int i = 0; i < count; i++) if (bytes[i] == 0) throw new IOException();
                int start = 0, end = count;
                if (partial) while (start < count && bytes[start++] != '\n') { }
                if (offset + count < n) while (end > 0 && bytes[end - 1] != '\n') end--;
                if (end > start) {
                    String block = new String(bytes, start, end - start, StandardCharsets.UTF_8);
                    if (appended) {
                        Matcher headers = kind.header.matcher(block);
                        int last = -1;
                        while (headers.find()) last = headers.start();
                        if (last >= 0) {
                            excerpt = "";
                            facts = new PrepareFacts();
                            block = block.substring(last);
                        }
                    }
                    // Never treat the preceding pack build as evidence of a GPU failure.
                    if (facts != null) block = facts.scan(block);
                    if (facts != null || kind == LogKind.RUN) excerpt = compact(excerpt + block, 480 * 1024);
                }
                partial = end == 0;
                offset += partial ? count : end;
            }
            if (kind == LogKind.GPU_STATUS && facts == null) return "";
            if (Thread.currentThread().isInterrupted()) throw new IOException();
            return clean(facts == null ? excerpt : facts.summary() + excerpt);
        }
    }

    // Keep the same measurements in the attachment and summary. The prewarm target
    // alone doesn't say how much work finished before the memory reserve stopped it.
    static final List<String> RUN_METRICS = List.of(
            "[nxlaunch] foreground this run ",
            "[vk] GPU state ", "[vk] fps: ", "[vk] prepare: the game goes on (", "[vk] image cache limit ",
            "[nvn] timing up to frame ", "[nvn] on-screen up to frame ", "[vk] memory: ", "[nvn] retained at frame ",
            "[vk] GPU priority: ", "[vk] texture detail: ");

    // Reserve the latest samples before the crash, even when the crash handler keeps logging.
    private static int[] recentMetrics(String raw, int before) {
        int[] at = new int[RUN_METRICS.size() + 1 + LogDigest.MEMORY_SAMPLES];
        int n = 0;
        for (String metric : RUN_METRICS) at[n++] = raw.lastIndexOf(metric, before - 1);
        at[n++] = raw.lastIndexOf(LogDigest.RAM_SAVER, before - 1);
        for (int i = n; i < at.length; i++) {
            before = raw.lastIndexOf(LogDigest.MEMORY, before - 1);
            at[i] = before;
        }
        return at;
    }

    private static int firstMatch(Pattern pattern, String raw) {
        Matcher m = pattern.matcher(raw);
        return m.find() ? m.start() : -1;
    }

    // A page diagnostic repeats the fault number. Keep the call that lost its context even
    // if another thread reports a recovery later. Older builds named a job instead of a call.
    static int gpuReset(String raw, int before) {
        int lost = raw.lastIndexOf("the kernel gave the context up", before - 1);
        int at = lost >= 0 ? lost : Math.max(raw.lastIndexOf(" reported a GPU reset on ", before - 1),
                raw.lastIndexOf(" failed and the kernel reset the GPU", before - 1));
        if (at < 0) return -1;
        int fault = raw.lastIndexOf("GPU fault ", at);
        return fault > raw.lastIndexOf('\n', at) ? fault : -1;
    }

    // Preserve whole lines around the first failure and a crash even when a repeating message
    // fills the tail. Keep the launch settings, loaded driver and last stage in chronological order.
    static String compact(String raw, int budget) {
        if (raw.length() <= budget) return raw;
        int from = raw.lastIndexOf('\n', budget / 5) + 1;
        int gpu = firstMatch(ExitNotice.GPU_LOSS, raw), oom = firstMatch(ExitNotice.OUT_OF_MEMORY, raw);
        int firstCrash = LogDigest.firstCrash(raw);
        int reset = gpuReset(raw, firstCrash);
        int clues = gpu >= from || oom >= from || reset >= from
                ? Math.min(budget / 24, 3 * (MAX_LINE + 1 + GAP.length())) : 0;
        int first = budget / 16, crash = budget / 10, facts = budget / 24, metrics = budget / 16;
        // Reserve both lead-ins (first warning and crash) and a final excerpt boundary.
        int lead = Math.min(budget / 32, 2048);
        int room = budget - from - first - crash - facts - metrics - clues - 2 * lead - 3 * GAP.length();
        int tail = raw.indexOf('\n', raw.length() - Math.min(budget / 2, room));
        int to = tail < 0 ? raw.length() : tail + 1;
        StringBuilder out = new StringBuilder(raw.substring(0, from));
        int prev = from, context = 0;
        boolean failed = false, crashed = false;
        int[] latest = recentMetrics(raw, firstCrash);
        for (int i = from; i < to; ) {
            int e = raw.indexOf('\n', i);
            if (e < 0) break;
            if (e - i <= MAX_LINE) {
                String line = raw.substring(i, e);
                boolean fatal = i == firstCrash || line.contains("Fatal signal") || line.contains("Traceback (most recent call last)");
                boolean error = line.contains("[RED]") || line.contains("FATAL") || line.contains("failed")
                        || line.contains("Error:") || line.contains("VK_ERROR_") || line.contains("error:");
                boolean setup = line.contains("[vk] driver:") || line.contains("[adv] ") || line.contains("[readiness]")
                        || line.startsWith("[prepare] ") || line.contains("[vk] prepare limit:")
                        || line.startsWith("[nxlaunch] nxnative ") || line.startsWith("[nxlaunch] run ")
                        || line.startsWith("[nxlaunch] texture detail ");
                if ((!crashed && fatal) || (!failed && error)) {
                    int start = Math.max(prev, i - lead);
                    if (start > prev) start = raw.indexOf('\n', start) + 1;
                    if (prev < start) out.append(GAP);
                    out.append(raw, start, i);
                    prev = i;
                    context = fatal ? 65 : 12;
                    crashed |= fatal;
                    failed = true;
                }
                int cost = e + 1 - i + (prev < i ? GAP.length() : 0);
                // The first warning can fill its allowance while the following lines still
                // contain essential frame counters or an unrelated driver failure.
                boolean metric = false;
                for (int at : latest) if (at >= i && at < e) metric = cost <= metrics;
                boolean clue = cost <= clues && ((i <= gpu && gpu < e) || (i <= oom && oom < e)
                        || (i <= reset && reset < e));
                int available = context > 0 ? (crashed ? crash : first) : (setup ? facts : 0);
                if (clue || metric || cost <= available) {
                    if (prev < i) out.append(GAP);
                    out.append(raw, i, e + 1);
                    prev = e + 1;
                    if (clue) clues -= cost;
                    else if (metric) metrics -= cost;
                    else if (context > 0 && crashed) crash -= cost;
                    else if (context > 0) first -= cost;
                    else facts -= cost;
                }
                if (context > 0) context--;
            }
            i = e + 1;
        }
        if (prev < to) out.append(GAP);
        return out.append(raw, to, raw.length()).toString();
    }
}
