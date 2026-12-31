package dev.nxnative.android.library;

import dev.nxnative.android.formats.Frontend;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Function;
import java.util.function.Predicate;

/**
 * One card per game on Home. Two list entries are the same game when their dump paths name the same file (canon: the shared storage's aliases, "//", a trailing
 * '/', symbolic links), or when they are of the same title and both their builds can be told (BuildCheck.gameKey): an updated copy of a game is that game, not another
 * one. An add goes through {@link #winner} and an older list is collapsed by {@link #collapse}; both keep the entry that is ready to play, else the newest version,
 * else the one played last, else the one added last; no file is touched. No Android classes: the JVM test (GameListJvmTest) runs it.
 */
public final class GameList {
    private GameList() {}

    /** What the list logic reads of an entry (Game) */
    interface View {
        String titleId();
        String gameDir();
        long used();   // when it was last started (ms), 0: never
    }

    /** One name per file: Frontend.normal (aliases of the shared storage, "//", "/./", a trailing '/'), then the file system's canonical path when it resolves */
    public static String canon(String path) {
        if (path == null || path.isEmpty()) return path;
        String n = Frontend.normal(path);
        try {
            File f = new File(n);
            if (f.exists()) n = Frontend.normal(f.getCanonicalPath());
        } catch (IOException | SecurityException e) {
            // the plain normal form
        }
        return n;
    }

    public static boolean samePath(String a, String b) { return a != null && b != null && canon(a).equals(canon(b)); }

    /** Whether two entries are the same game: the same file, or the same title with known builds (a file that cannot be read now, as on a card taken out, stays) */
    static boolean same(View a, String keyA, View b, String keyB) {
        if (samePath(a.gameDir(), b.gameDir())) return true;
        return a.titleId().equalsIgnoreCase(b.titleId()) && keyA != null && keyB != null;
    }

    /** The game version in a build key ("title:version:build", or "title:version-build" of a game without a profile), -1 when the key does not tell */
    public static long version(String key) {
        if (key == null) return -1;
        java.util.regex.Matcher m = VERSION.matcher(key);
        try { return m.find() ? Long.parseLong(m.group(1)) : -1; } catch (NumberFormatException e) { return -1; }
    }

    private static final java.util.regex.Pattern VERSION = java.util.regex.Pattern.compile("^[^:]*:([0-9]+)[:-]");

    /** The entry a game's one card shows, of entries that are all that game: ready, else the newest version, else played last, else the last of the list */
    static <T extends View> T winner(List<T> same, Function<T, String> keyOf, Predicate<T> ready) {
        Boolean[] isReady = new Boolean[same.size()];
        int best = 0;
        for (int i = 1; i < same.size(); i++) if (better(same, keyOf, ready, isReady, i, best)) best = i;
        return same.get(best);
    }

    /** The newest of these entries when it is a newer version than the card's (kept): the update that waits to be prepared, else null */
    static <T extends View> T newer(List<T> same, T kept, Function<T, String> keyOf) {
        T out = null;
        long v = version(keyOf.apply(kept));
        for (T x : same) if (x != kept && version(keyOf.apply(x)) > v) { out = x; v = version(keyOf.apply(x)); }
        return out;
    }

    /** The indexes of the list's entries that an entry for (titleId, gameDir, key) replaces: the same file, or the same title and build */
    public static <T extends View> List<Integer> matches(List<T> list, String titleId, String gameDir, String key, Function<T, String> keyOf) {
        List<Integer> out = new ArrayList<>();
        String c = canon(gameDir);
        for (int i = 0; i < list.size(); i++) {
            T g = list.get(i);
            if (canon(g.gameDir()).equals(c)) { out.add(i); continue; }
            if (key != null && g.titleId().equalsIgnoreCase(titleId) && key.equals(keyOf.apply(g))) out.add(i);
        }
        return out;
    }

    /** Entries of the same title that are another dump (another path, and another build when both are known, or a build that cannot be told): the user decides */
    public static <T extends View> List<Integer> others(List<T> list, String titleId, String gameDir, String key, Function<T, String> keyOf) {
        List<Integer> same = matches(list, titleId, gameDir, key, keyOf), out = new ArrayList<>();
        for (int i = 0; i < list.size(); i++) if (!same.contains(i) && list.get(i).titleId().equalsIgnoreCase(titleId)) out.add(i);
        return out;
    }

    /**
     * The list with one entry per game, in the order of the entries kept. Of the entries that are one game (same, transitively), the one kept is {@link #winner}'s. The list itself is not changed.
     */
    static <T extends View> List<T> collapse(List<T> list, Function<T, String> keyOf, Predicate<T> ready) {
        int n = list.size();
        String[] keys = new String[n];
        for (int i = 0; i < n; i++) keys[i] = keyOf.apply(list.get(i));
        int[] group = new int[n];
        for (int i = 0; i < n; i++) group[i] = i;
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j < n; j++)
                if (same(list.get(i), keys[i], list.get(j), keys[j])) union(group, i, j);
        Boolean[] isReady = new Boolean[n];
        int[] best = new int[n];
        java.util.Arrays.fill(best, -1);
        for (int i = 0; i < n; i++) {
            int r = find(group, i);
            if (best[r] < 0) { best[r] = i; continue; }
            if (better(list, keyOf, ready, isReady, i, best[r])) best[r] = i;
        }
        List<T> out = new ArrayList<>();
        for (int i = 0; i < n; i++) if (best[find(group, i)] == i) out.add(list.get(i));
        return out;
    }

    private static <T extends View> boolean better(List<T> list, Function<T, String> keyOf, Predicate<T> ready, Boolean[] isReady, int a, int b) {
        boolean ra = readyAt(list, ready, isReady, a), rb = readyAt(list, ready, isReady, b);
        if (ra != rb) return ra;
        long va = version(keyOf.apply(list.get(a))), vb = version(keyOf.apply(list.get(b)));
        if (va != vb) return va > vb;
        long ua = list.get(a).used(), ub = list.get(b).used();
        if (ua != ub) return ua > ub;
        return a > b;
    }

    private static <T extends View> boolean readyAt(List<T> list, Predicate<T> ready, Boolean[] isReady, int i) {
        if (isReady[i] == null) isReady[i] = ready.test(list.get(i));
        return isReady[i];
    }

    private static int find(int[] g, int i) {
        while (g[i] != i) i = g[i] = g[g[i]];
        return i;
    }

    private static void union(int[] g, int a, int b) {
        int ra = find(g, a), rb = find(g, b);
        if (ra != rb) g[Math.max(ra, rb)] = Math.min(ra, rb);
    }
}
