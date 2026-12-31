package dev.nxnative.android.library;

import dev.nxnative.android.formats.Streams;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Base64;
import java.util.HashMap;
import java.util.List;
import java.util.function.Function;

/**
 * The line of games to prepare: the running job's file first (an empty line: none), then the waiting ones, one a line. The service writes it, Home reads it in a process of its
 * own, so it is replaced in one step. SharedPreferences are not: a reader that comes while they are written puts their backup back, and a finished job then kept the first
 * place with every other game waiting for it (Metroid Dread on the Thor, 2026-12-22)
 */
public final class PrepareQueue {
    // Keep a copy of each request in the app-private queue. A job.json on shared storage can go missing
    // even while the old pack still plays. Extra lines begin with ! so older readers ignore them.
    public static final class Line extends ArrayList<String> {
        private static final long serialVersionUID = 1;
        public final HashMap<String, String> requests = new HashMap<>();
        public boolean charging;
    }

    /** Never empty: the first line is the running job's. What is no path counts as not there: after a sudden restart the file can hold only zero bytes, and the app closed at every start */
    public static Line read(File f) throws IOException {
        String[] rows = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8).split("\\R", -1);
        Line lines = new Line();
        lines.add(path(rows[0]) ? rows[0] : "");
        for (int i = 1; i < rows.length; i++) if (path(rows[i])) lines.add(rows[i]);
        for (String row : rows) if (row.startsWith("!")) {
            if (row.equals("!charging")) { lines.charging = !lines.get(0).isEmpty(); continue; }
            int space = row.indexOf(' ');
            if (space < 2) continue;
            try {
                String file = new String(Base64.getDecoder().decode(row.substring(1, space)), StandardCharsets.UTF_8);
                if (lines.contains(file)) lines.requests.put(file, new String(Base64.getDecoder().decode(row.substring(space + 1)), StandardCharsets.UTF_8));
            } catch (IllegalArgumentException e) { /* damaged row */ }
        }
        return lines;
    }

    /** The waiting games of read(): one whose job file is gone has nothing to go on with and is left out, unless its request survives or its storage is out */
    public static List<String> waiting(List<String> lines, java.util.function.Predicate<File> away) {
        Line left = new Line();
        for (int i = 1; i < lines.size(); i++) {
            String path = lines.get(i);
            if (!path.equals(lines.get(0)) && !left.contains(path)) left.add(path);
        }
        if (lines instanceof Line) left.requests.putAll(((Line) lines).requests);
        left.removeIf(p -> Files.notExists(new File(p).toPath()) && !left.requests.containsKey(p) && !away.test(new File(p)));
        return left;
    }

    public static String request(List<String> paths, String file) {
        return paths instanceof Line ? ((Line) paths).requests.get(file) : null;
    }

    private static boolean path(String row) { return row.startsWith("/") && row.indexOf('\0') < 0; }

    public static void write(File f, List<String> waiting, String active) throws IOException {
        write(f, waiting, active, path -> null);
    }

    public static void write(File f, List<String> waiting, String active, Function<String, String> request) throws IOException {
        write(f, waiting, active, request, null);
    }

    /** A reorder keeps the charging handoff with the same head. A foreground start takes it back. */
    public static void write(File f, List<String> waiting, String active, Function<String, String> request, Boolean charging) throws IOException {
        List<String> lines = new ArrayList<>(waiting);
        lines.add(0, active == null ? "" : active);
        Line before = f.isFile() ? read(f) : new Line();
        List<String> rows = new ArrayList<>(lines);
        if (active != null && (charging != null ? charging : before.charging && active.equals(before.get(0)))) rows.add("!charging");
        for (String file : lines) if (!file.isEmpty()) {
            String json = before.requests.get(file);
            if (json == null) json = request.apply(file);
            if (json != null) rows.add("!" + Base64.getEncoder().encodeToString(file.getBytes(StandardCharsets.UTF_8)) + " " + Base64.getEncoder().encodeToString(json.getBytes(StandardCharsets.UTF_8)));
        }
        File tmp = new File(f.getPath() + ".tmp");
        Streams.writeSynced(tmp, (String.join("\n", rows) + "\n").getBytes(StandardCharsets.UTF_8));
        Files.move(tmp.toPath(), f.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
    }

    /** Puts a waiting game before the others; false when it does not wait or is the next one already */
    public static boolean first(List<String> waiting, String path) {
        int at = waiting.indexOf(path);
        if (at <= 0) return false;
        waiting.add(0, waiting.remove(at));
        return true;
    }

    /** Puts a game the player asked for behind the others but before the updates that joined by themselves at the end of the line */
    public static void add(List<String> waiting, String path, java.util.function.Predicate<String> automatic) {
        if (waiting.contains(path)) return;
        int at = waiting.size();
        while (at > 0 && automatic.test(waiting.get(at - 1))) at--;
        waiting.add(at, path);
    }

    /** The line when a preparation that was cut off goes on: the waiting updates that take minutes before it, the others behind it; null when none of them does */
    public static List<String> quickFirst(List<String> waiting, String cut, java.util.function.Predicate<String> quick) {
        List<String> line = new ArrayList<>(waiting), later = new ArrayList<>(waiting);
        line.removeIf(quick.negate());
        if (line.isEmpty()) return null;
        later.removeAll(line);
        line.add(cut);
        line.addAll(later);
        return line;
    }

    /** Whether one of these preparations is of this game with its own profile and goes on (open): its work folder has no build in its name, as a game's without a profile has */
    public static boolean ownJob(String id, List<String> jobs, java.util.function.Predicate<File> open) {
        for (String j : jobs) if (j != null && j.endsWith("/" + id + "-work/ondevice/job.json") && open.test(new File(j))) return true;
        return false;
    }

    private PrepareQueue() {}
}
