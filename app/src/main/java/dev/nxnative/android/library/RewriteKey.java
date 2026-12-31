package dev.nxnative.android.library;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

/**
 * prepare/pack/pack_android.py's rewrite_key, plain Java (PackCheck.code; app/tests/test_android_rewritekey.py compares the two): SHA-256 over the code version
 * (DM_CODE_VERSION, versions.h), the module, the profile's patches.py (when there is one) and the rows of game.tsv the rewriter reads (buildRows). The rest of game.tsv is
 * the host's, and a change there must not make packs stale.
 */
public final class RewriteKey {
    private RewriteKey() {}

    /** The name the build rows are hashed under (pack_android.py ROWS) */
    static final String ROWS = "game.tsv build rows";

    /**
     * game.tsv's build, fps_decouple and provisional rows as patch_nso.py reads them (rows split at tabs, each cell stripped), one a line (pack_android.py build_rows;
     * bytes kept as they are). A narrower strip and split than the rewriter's own: two tables that differ for it never come out the same here.
     */
    static byte[] buildRows(byte[] tsv) {
        StringBuilder out = new StringBuilder();
        for (String row : new String(tsv, StandardCharsets.ISO_8859_1).split("\n", -1)) {
            String[] c = row.split("\t", -1);
            for (int i = 0; i < c.length; i++) c[i] = strip(c[i]);
            if (c[0].equals("build") || c[0].equals("fps_decouple") || c[0].equals("provisional")) out.append(String.join("\t", c)).append('\n');
        }
        return out.toString().getBytes(StandardCharsets.ISO_8859_1);
    }

    private static String strip(String s) {   // Python's bytes.strip(b' \r\x0b\x0c')
        int a = 0, b = s.length();
        while (a < b && " \r\u000b\u000c".indexOf(s.charAt(a)) >= 0) a++;
        while (b > a && " \r\u000b\u000c".indexOf(s.charAt(b - 1)) >= 0) b--;
        return s.substring(a, b);
    }

    /** Feeds the module's bytes (BuildCheck.Mod.hash) */
    public interface Module { void hash(MessageDigest h) throws IOException; }

    /**
     * The tools with a generated profile's folder (an imported build's DM_GAMES_DIR/&lt;title&gt;) in place of the APK's profile of that title: pack_android.py
     * rewrite_key reads patches.py and game.tsv from the profile's own folder (g.dir), so its game.tsv, and its patches.py or none. The APK carries every curated
     * profile's patches.py, also of titles it does not run: hashing that one made an imported Metroid Dread's fresh pack "made by other tools" at every Prepare.
     */
    public static Map<String, byte[]> withProfile(Map<String, byte[]> tools, String gameDir, File profileDir) throws IOException {
        Map<String, byte[]> out = new HashMap<>(tools);
        out.put(gameDir + "game.tsv", Files.readAllBytes(new File(profileDir, "game.tsv").toPath()));
        File patches = new File(profileDir, "patches.py");
        if (patches.isFile()) out.put(gameDir + "patches.py", Files.readAllBytes(patches.toPath()));
        else out.remove(gameDir + "patches.py");
        return out;
    }

    /** The key pack_android.py gives a module it rewrites now. tools: the APK's profiles by path (&lt;gameDir&gt;patches.py and game.tsv); code: BuildConfig.NX_CODE_VERSION */
    public static String key(Map<String, byte[]> tools, String code, String gameDir, String module, Module nso) throws IOException {
        byte[] patches = tools.get(gameDir + "patches.py"), rows = tools.get(gameDir + "game.tsv");
        if (rows == null) throw new IOException("the APK's tools have no " + gameDir + "game.tsv");
        MessageDigest h;
        try { h = MessageDigest.getInstance("SHA-256"); } catch (NoSuchAlgorithmException e) { throw new IOException(e); }
        part(h, "code", code.getBytes(StandardCharsets.UTF_8));
        h.update((module + "\0").getBytes(StandardCharsets.UTF_8));
        nso.hash(h);
        if (patches != null) part(h, "patches.py", patches);
        part(h, ROWS, buildRows(rows));
        StringBuilder s = new StringBuilder();
        for (byte b : h.digest()) s.append(String.format(Locale.ROOT, "%02x", b & 0xff));
        return s + " target=android";
    }

    private static void part(MessageDigest h, String name, byte[] b) {
        h.update((name + "\0").getBytes(StandardCharsets.UTF_8));
        h.update(b);
    }
}
