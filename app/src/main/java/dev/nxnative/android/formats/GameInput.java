package dev.nxnative.android.formats;

import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * What a game file is, told by its first bytes and never by its name, and the parts of a split one. Dump tools cut a file at 4 GiB for a FAT32 card: into a folder
 * named like the file (game.nsp/00, 01, ...) or into files that count up at the end of the name (game.xc0, game.xc1; game.nsp.00, game.nsp.01). No Android classes
 */
public final class GameInput {
    private GameInput() {}

    public enum Kind { OTHER, NUP, NSP, XCI }

    /** A card image that starts with the card's key area has everything this much later */
    static final long KEY_AREA = 0x1000;
    private static final int XCI_MAGIC = 0x100, MAX_PARTS = 1000;
    private static final Pattern PART = Pattern.compile("(.*?)([0-9]{1,3})", Pattern.DOTALL);

    public static Kind kind(Nup.Source s) throws IOException {
        if (s.size < 0x200) return Kind.OTHER;
        byte[] b = new byte[4];
        s.read(0, b, 0, 4);
        if (b[0] == 'N' && b[1] == 'U' && b[2] == 'P' && b[3] == 1) return Kind.NUP;
        if (b[0] == 'P' && b[1] == 'F' && b[2] == 'S' && b[3] == '0') return Kind.NSP;
        return cardStart(s) >= 0 ? Kind.XCI : Kind.OTHER;
    }

    /** Where the card image begins in s; -1 when s is none */
    static long cardStart(Nup.Source s) throws IOException {
        byte[] b = new byte[4];
        for (long at : new long[] {0, KEY_AREA}) {
            if (s.size < at + 0x200) break;
            s.read(at + XCI_MAGIC, b, 0, 4);
            if (b[0] == 'H' && b[1] == 'E' && b[2] == 'A' && b[3] == 'D') return at;
        }
        return -1;
    }

    /** OTHER too for a file that cannot be read: whoever opens it next says why */
    public static Kind kind(File f) {
        Kind own = f.isDirectory() ? Kind.OTHER : own(f);
        if (own != Kind.OTHER) return own;
        try {
            List<File> parts = parts(f);
            return parts.isEmpty() || parts.get(0).equals(f) ? Kind.OTHER : own(parts.get(0));
        } catch (IOException e) {
            return Kind.OTHER;
        }
    }

    /** By f's own first bytes: a later part of a split file has none */
    private static Kind own(File f) {
        try (Nup.Source s = Nup.source(f)) { return kind(s); } catch (IOException | RuntimeException e) { return Kind.OTHER; }
    }

    /** The file itself, or every part of the split file that f is a part of (or the folder of), in order. A missing part is named; empty for any other folder */
    public static List<File> parts(File f) throws IOException {
        if (!f.isDirectory()) {
            Matcher m = PART.matcher(f.getName());
            if (Nup.picked(f) || !m.matches() || !f.isFile()) return List.of(f);
            List<File> all = numbered(f.getAbsoluteFile().getParentFile(), m.group(1));
            // "Game 1" and "Game 2", each a whole file, are not parts of one
            return all.size() > 1 && all.contains(f.getAbsoluteFile()) && all.stream().skip(1).allMatch(p -> own(p) == Kind.OTHER) ? all : List.of(f);
        }
        String[] names = f.list();
        if (names == null) return List.of();
        for (String n : names) if (!n.startsWith(".") && !n.matches("[0-9]{1,3}")) return List.of();   // a folder that holds anything else is not a split file
        return numbered(f, "");
    }

    private static List<File> numbered(File dir, String stem) throws IOException {
        File[] l = dir == null ? null : dir.listFiles();
        if (l == null) return List.of();
        Map<Integer, File> parts = new TreeMap<>();
        for (File f : l) {
            String n = f.getName();
            if (n.length() <= stem.length() || !n.startsWith(stem) || !n.substring(stem.length()).matches("[0-9]{1,3}") || !f.isFile()) continue;
            if (parts.put(Integer.parseInt(n.substring(stem.length())), f) != null) return List.of();   // "0" beside "00": not one file's parts
        }
        int next = parts.containsKey(0) ? 0 : 1;
        for (Map.Entry<Integer, File> p : parts.entrySet()) {
            if (p.getKey() != next) throw new Missing(stem.isEmpty() ? dir.getName() : p.getValue().getName(), next, stem.isEmpty() ? dir.getName() : stem, parts.values());
            next++;
        }
        return new ArrayList<>(parts.values());
    }

    static final class Missing extends IOException {
        private static final long serialVersionUID = 1L;
        final boolean game;   // the parts that are there are a game file's, by its name or its beginning
        Missing(String name, int part, String stem, java.util.Collection<File> parts) {
            super(name + ": part " + part + " of this split file is missing. Copy all of its parts into the same folder.");
            game = stem.matches("(?is).*\\.(ns|xc|nsp|xci|nsz|xcz)[._]?") || imported(own(parts.iterator().next()));
        }
    }

    /** Whether f stands for a game file cut into parts: its folder, or its first part (the others give false, so that a folder's list has the game once) */
    static boolean split(File f) {
        try {
            List<File> p = parts(f);
            return (f.isDirectory() ? !p.isEmpty() : p.size() > 1 && p.get(0).getName().equals(f.getName())) && imported(own(p.get(0)));
        } catch (Missing e) {
            return e.game && f.isDirectory();
        } catch (IOException e) {
            return false;
        }
    }

    private static boolean imported(Kind k) { return k == Kind.NSP || k == Kind.XCI; }

    /** Whether Add game converts f before it plays: a card image, a compressed or a split file. An .nsp may be read where it is (Nsp.Refused says when it cannot) */
    public static boolean imports(File f) {
        if (f.isDirectory()) return split(f);
        return PickedPath.importArchive(f.getName()) && kind(f) != Kind.NUP || kind(f) == Kind.XCI || isPart(f);
    }

    /** Whether a folder's list has f: a game file by its content, a split one by its folder or first part. Not a file some app is still writing */
    public static boolean listed(File f) {
        if (f.isDirectory()) return split(f);
        if (f.getName().matches("(?i).*\\.(part|partial|tmp|download|crdownload)")) return false;
        return PickedPath.importArchive(f.getName()) || split(f) || kind(f) != Kind.OTHER && !isPart(f);
    }

    /** Whether f is any part of a split game file. One with a part missing counts: the import then says which */
    static boolean isPart(File f) {
        if (!PART.matcher(f.getName()).matches() || !f.isFile()) return false;
        try {
            List<File> p = parts(f);
            return p.size() > 1 && imported(own(p.get(0)));
        } catch (Missing e) {
            return e.game && own(f) != Kind.NUP;
        } catch (IOException e) {
            return false;
        }
    }

    /** Whether a name alone says that it is one part of several: a picked document's neighbours cannot be read without All files access */
    public static boolean partName(String name) { return name != null && name.matches("(?is)[0-9]{1,3}|.*\\.(ns|xc|nsp|xci|nsz|xcz)[._]?[0-9]{1,3}"); }

    /** The name the tools need for a file of this kind (they know a file by its lower-case ending, and split a path at ".nup:"): name itself when it fits */
    public static String nameFor(String name, Kind kind) {
        String n = CopyPlan.safeName(name);
        if (n == null) n = "game";
        n = n.replace(':', '_');
        String lower = n.toLowerCase(Locale.ROOT);
        if (kind == Kind.OTHER || kind == Kind.XCI && !lower.endsWith(".nsp") && !lower.endsWith(".nup") && PickedPath.importArchive(n)
                || kind == Kind.NSP && lower.endsWith(".nsz")) return n;
        String ext = kind == Kind.NUP ? Nup.EXT : kind == Kind.NSP ? Nup.EXT_NSP : ".xci";
        if (n.endsWith(ext) && n.length() > ext.length()) return n;
        return (lower.endsWith(ext) && n.length() > ext.length() ? n.substring(0, n.length() - ext.length()) : n) + ext;
    }

    /** f's bytes, its parts joined. What it opens goes to opened, for the caller to close */
    static NspCrypto.View open(File f, List<Closeable> opened) throws IOException {
        List<File> parts = parts(f);
        if (parts.isEmpty() || parts.size() > MAX_PARTS) throw new IOException(f.getName() + " is not a game file");
        List<Nup.Source> sources = new ArrayList<>();
        long[] ends = new long[parts.size()];
        for (File part : parts) {
            Nup.Source s = Nup.source(part);
            opened.add(s);
            ends[sources.size()] = (sources.isEmpty() ? 0 : ends[sources.size() - 1]) + s.size;
            sources.add(s);
        }
        return new NspCrypto.View(ends[ends.length - 1], (pos, b, off, n) -> {
            for (int i = 0; n > 0; i++) {
                if (pos >= ends[i]) continue;
                int k = (int) Math.min(n, ends[i] - pos);
                sources.get(i).read(pos - (i == 0 ? 0 : ends[i - 1]), b, off, k);
                pos += k;
                off += k;
                n -= k;
            }
        });
    }
}
