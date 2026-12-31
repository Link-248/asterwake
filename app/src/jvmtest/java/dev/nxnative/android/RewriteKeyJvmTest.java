package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.HashMap;
import java.util.Map;

/**
 * RewriteKey on the JVM, driven by app/tests/test_android_rewritekey.py: &lt;code version&gt; &lt;module file&gt; &lt;the APK's profile folder&gt;
 * &lt;a generated profile's folder, or -&gt; → the module's key
 */
public final class RewriteKeyJvmTest {
    public static void main(String[] a) throws IOException {
        Map<String, byte[]> tools = new HashMap<>();
        for (String f : new String[]{"game.tsv", "patches.py"}) tools.put("game/" + f, Files.readAllBytes(new File(a[2], f).toPath()));
        if (!a[3].equals("-")) tools = RewriteKey.withProfile(tools, "game/", new File(a[3]));
        byte[] module = Files.readAllBytes(new File(a[1]).toPath());
        System.out.println(RewriteKey.key(tools, a[0], "game/", "main", h -> h.update(module)));
    }
}
