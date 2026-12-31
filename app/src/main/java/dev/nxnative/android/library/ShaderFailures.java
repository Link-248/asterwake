package dev.nxnative.android.library;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Pattern;

/**
 * Why shaders could not be converted, for the run's log and with it for a report: the rows of a failed.tsv (key, stage, status, the translator's reason: vk_publish.py and
 * shader_layer.py write them) grouped by stage and reason, the largest group first. Keys, numbers and paths are taken out of a reason, so shaders that fail the same way
 * are one group and nothing of the phone's files is named; the first key of a group stays as its example. Plain Java: app/tests/test_shader_library.py runs it on the JVM.
 */
public final class ShaderFailures {
    private ShaderFailures() {}

    static final int GROUPS = 12, REASON = 160;
    private static final Pattern PATH = Pattern.compile("(?:[A-Za-z]:)?[/\\\\][^\\s'\":,;)]+");
    // Keep the opcode before the address, even when all three hex digits are decimal. Drop the full instruction word along with keys.
    // The group always takes part, empty or not: some Android versions write a group that did not as "null".
    private static final Pattern NUMBER = Pattern.compile("((?:\\bAmpere (?:instruction )?[0-9a-f]{3} at (?=0x))?)(?:0x[0-9a-fA-F]+|\\b(?:[0-9a-f]{16}){1,2}\\b|%?\\b\\d+\\b)");

    private static final class Group {
        final String example;
        int count;
        Group(String example) { this.example = example; }
    }

    /** A reason without what differs from shader to shader */
    static String reason(String text) {
        String s = NUMBER.matcher(PATH.matcher(text).replaceAll("<path>")).replaceAll("$1#").trim();
        return s.length() > REASON ? s.substring(0, REASON) + "…" : s;
    }

    /** One line a group: "&lt;count&gt; &lt;stage&gt;, &lt;status&gt;: &lt;reason&gt; (e.g. &lt;key&gt;)"; empty without the file or a row in it */
    public static List<String> lines(File failed) {
        Map<String, Group> groups = new LinkedHashMap<>();
        try (BufferedReader r = Files.newBufferedReader(failed.toPath(), StandardCharsets.UTF_8)) {
            for (String l; (l = r.readLine()) != null; ) {
                String[] c = l.split("\t", 4);
                if (c.length < 3) continue;
                groups.computeIfAbsent(c[1] + ", " + c[2] + ": " + reason(c.length > 3 ? c[3] : ""), k -> new Group(c[0])).count++;
            }
        } catch (IOException e) { return new ArrayList<>(); }   // no such file: every shader was converted
        List<Map.Entry<String, Group>> order = new ArrayList<>(groups.entrySet());
        order.sort((a, b) -> b.getValue().count - a.getValue().count);
        List<String> out = new ArrayList<>();
        for (Map.Entry<String, Group> g : order.subList(0, Math.min(GROUPS, order.size()))) out.add(g.getValue().count + " " + g.getKey() + " (e.g. " + g.getValue().example + ")");
        if (order.size() > GROUPS) out.add((order.size() - GROUPS) + " more reasons");
        return out;
    }
}
