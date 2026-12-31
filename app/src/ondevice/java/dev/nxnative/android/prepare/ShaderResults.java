package dev.nxnative.android.prepare;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * The shaders step's per-shader results (vk_results.py write_result: {@code <xlate>/<key>.r}, "DMVKRES1", the JSON head's length as uint32 LE, the JSON head, the
 * modules). The tool keeps a failed shader's result as well as a good one, and a rerun skips every key that has a result, so a failure would come back on every Retry
 * (DMSH_VK_REQUIRE_ALL then writes no library). Before the step runs, the app removes the results whose status is not "ok", so Retry translates those shaders again and
 * only those. The tool stamps every result with the shader version, profile inputs, codec mode, validator and key.
 * No Android classes: app/tests/test_android_shader_results.py runs it on the Mac's JVM.
 */
public final class ShaderResults {
    static final byte[] MAGIC = "DMVKRES1".getBytes(StandardCharsets.US_ASCII);
    private static final Pattern ST = Pattern.compile("\"st\":\"((?:[^\"\\\\]|\\\\.)*)\"");
    private static final Pattern KEY = Pattern.compile("\"key\":\"((?:[^\"\\\\]|\\\\.)*)\"");
    private static final Pattern ERR = Pattern.compile("\"err\":\"((?:[^\"\\\\]|\\\\.)*)\"");

    private ShaderResults() {}

    /** The file a seeded step folder holds (seed): it is seeded once, and a rerun of the step goes on with what the folder has */
    static final String SEEDED = ".seeded";

    /**
     * A generated profile's next version is a build of its own with its own Prepare cache folder ({@code <cache>/prepare/<title ID>-<build key>}, Job.cacheKey), so its
     * split and shaders steps started empty: every shader was decoded and translated again. The step's folder starts instead as the newest other build's of the same
     * game, hard-linked (copied where links are refused). Both caches check each entry by content (prepare_split.py: the decoded bytes and its tools; prepare_shaders.py:
     * each record's proof, retagging a kept result to the new inputs), so only the shaders that changed are done again. The other build's folder stays as it was: the
     * tools replace a file by rename, never in place. A step folder this build began without a seed (an app before this one, a step paused early) is replaced when it
     * holds fewer files than the other build's; its own results go, as the other build's proofs cannot vouch for them.
     * A file count stands for progress; an unseeded run that got further than the other build is kept as it is.
     * → the line to log, null when nothing was seeded
     */
    public static String seed(File cache, String titleId, String step) throws IOException {
        File mine = new File(cache, step), parent = cache.getParentFile();
        if (new File(mine, SEEDED).exists() || parent == null) return null;
        File from = null;
        File[] others = parent.listFiles(f -> f.isDirectory() && !f.equals(cache) && (f.getName().equals(titleId) || f.getName().startsWith(titleId + "-"))
                && new File(f, step).isDirectory());
        if (others != null) for (File o : others)
            if (from == null || new File(o, step).lastModified() > new File(from, step).lastModified()) from = o;
        if (from == null) return null;
        File[] files = new File(from, step).listFiles(f -> f.isFile() && !f.getName().endsWith(".tmp") && !f.getName().equals(SEEDED));
        String[] own = mine.list();
        if (files == null || files.length == 0 || own != null && own.length >= files.length) return null;
        Path tmp = new File(cache, "." + step + ".seed").toPath(), old = new File(cache, "." + step + ".old").toPath();   // whole or not at all
        clear(tmp);
        Files.createDirectories(tmp);
        int linked = 0;
        for (File f : files) {
            Path to = tmp.resolve(f.getName());
            try { Files.createLink(to, f.toPath()); linked++; }
            catch (IOException | UnsupportedOperationException e) { Files.copy(f.toPath(), to); }
        }
        Files.createFile(tmp.resolve(SEEDED));
        clear(old);
        if (own != null) Files.move(mine.toPath(), old, StandardCopyOption.ATOMIC_MOVE);
        Files.move(tmp, mine.toPath(), StandardCopyOption.ATOMIC_MOVE);
        clear(old);
        return step + " cache starts from " + from.getName() + ": " + files.length + " files, " + linked + " linked" + (own != null ? ", replacing " + own.length + " of its own" : "");
    }

    /** A flat folder (a step's cache) and its files gone */
    private static void clear(Path dir) throws IOException {
        File[] l = dir.toFile().listFiles();
        if (l != null) for (File f : l) Files.deleteIfExists(f.toPath());
        Files.deleteIfExists(dir);
    }

    /** One removed result: the shader's key, its status and the tool's reason */
    public static final class Failed {
        final String key, status, reason;
        Failed(String key, String status, String reason) { this.key = key; this.status = status; this.reason = reason; }
        @Override public String toString() { return key + ": " + status + (reason.isEmpty() ? "" : ": " + reason); }
    }

    /**
     * The status of a result file ("ok", "translation failed", "spirv-val failed", ...) and its key and reason, or null when it is not a whole result (the tool rebuilds
     * those anyway: a missing magic, a cut file, no status). The JSON head's "st" comes before its reflection, so only its start is read when it is found there.
     */
    static String[] head(File f) {
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            byte[] m = new byte[12];
            if (r.read(m) != 12 || !Arrays.equals(Arrays.copyOf(m, 8), MAGIC)) return null;
            long len = (m[8] & 0xffL) | (m[9] & 0xffL) << 8 | (m[10] & 0xffL) << 16 | (m[11] & 0xffL) << 24;
            if (len <= 0 || len > r.length() - 12) return null;
            byte[] j = new byte[(int) Math.min(len, 4096)];
            r.readFully(j);
            String s = new String(j, StandardCharsets.UTF_8);
            Matcher st = ST.matcher(s);
            if (!st.find()) {
                if (len == j.length) return null;
                j = new byte[(int) len];   // a head longer than its start: the status was further on
                r.seek(12);
                r.readFully(j);
                s = new String(j, StandardCharsets.UTF_8);
                st = ST.matcher(s);
                if (!st.find()) return null;
            }
            Matcher k = KEY.matcher(s), e = ERR.matcher(s);
            String key = k.find() ? k.group(1) : f.getName().replaceFirst("\\.r$", "");
            return new String[] {st.group(1), key, e.find() ? e.group(1) : ""};
        } catch (IOException e) {
            return null;
        }
    }

    /** Removes every result in {@code dir} whose status is not "ok" and returns them (none when the folder is missing). Results that cannot be read stay: the tool decides on those */
    public static List<Failed> dropFailed(File dir) throws IOException {
        List<Failed> out = new ArrayList<>();
        File[] l = dir.listFiles((d, n) -> n.endsWith(".r"));
        if (l == null) return out;
        Arrays.sort(l);
        for (File f : l) {
            String[] h = head(f);
            if (h == null || h[0].equals("ok")) continue;
            if (!f.delete() && f.exists()) throw new IOException("cannot delete " + f);
            out.add(new Failed(h[1], h[0], h[2]));
        }
        return out;
    }
}
