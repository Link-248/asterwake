package dev.nxnative.android.library;

import dev.nxnative.android.formats.Npdm;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.base.Words;
import dev.nxnative.android.formats.Nacp;
import dev.nxnative.android.formats.Nup;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Where a dump keeps each version's code and RomFS. Dumps come in three layouts: the base alone (base/, or a .nup's base package: a game whose version is its
 * base, such as Mario Kart World 1.8.0), an update alone that carries the whole ExeFS and RomFS (updates/&lt;v&gt;/, or a .nup with only update/&lt;v&gt;: a
 * "merged" dump), or both. A version is one that has an exefs/main of its own (the base is version 0); its ExeFS and its RomFS are its own when it has them, else
 * the base's (an update overrides the base, part by part). No Android classes: GameListProbe runs it on the Mac.
 */
public final class DumpLayout {
    private DumpLayout() {}

    // Discovery hints only. The packer verifies the full index, both modules and the archive.
    public static final class Split {
        public final File index, first;
        public final String title;
        public final long version, nro, nroSize;   // where the program (.nro) is in the joined volumes; size 0 when the index does not say

        Split(File index, File first, String title, long version, long nro, long nroSize) {
            this.index = index;
            this.first = first;
            this.title = title;
            this.version = version;
            this.nro = nro;
            this.nroSize = nroSize;
        }

        /** The index's name, without .json */
        String label() { return index.getName().substring(0, index.getName().length() - 5); }

        File second() { return new File(first.getParentFile(), first.getName().substring(0, first.getName().length() - 1) + "2"); }

        /** The control data and icon an NRO carries after its image (its "ASET" block: icon, NACP and RomFS, each an offset from the block and a size); null when it has none */
        Nacp.Control control(String lang) throws IOException {
            final int head = 0x20, block = 0x38;
            if (nroSize < head) return null;
            try (java.io.RandomAccessFile a = new java.io.RandomAccessFile(first, "r"); java.io.RandomAccessFile b = new java.io.RandomAccessFile(second(), "r")) {
                if (nro > a.length() + b.length() - nroSize) return null;
                byte[] h = read(a, b, nro, head);
                long image = Nup.u32(h, 0x18);
                if (!magic(h, 0x10, "NRO0") || image < head || image > nroSize - block) return null;
                byte[] set = read(a, b, nro + image, block);
                if (!magic(set, 0, "ASET")) return null;
                byte[][] part = new byte[2][];   // the icon, the NACP
                for (int i = 0; i < 2; i++) {
                    long at = Nup.u64(set, 8 + 16 * i), n = Nup.u64(set, 16 + 16 * i), room = nroSize - image;
                    if (n > 0 && n <= Nacp.MAX_ICON && at >= block && at <= room - n) part[i] = read(a, b, nro + image + at, (int) n);
                }
                byte[] icon = part[0] != null && Nacp.isImage(part[0], 0, part[0].length) ? part[0] : null;
                return Nacp.decode(part[1] == null ? new byte[0] : part[1], Nacp.language(lang), icon);
            }
        }

        private static boolean magic(byte[] b, int at, String m) {
            for (int i = 0; i < m.length(); i++) if (b[at + i] != m.charAt(i)) return false;
            return true;
        }

        /** n bytes at pos of the two volumes joined */
        private static byte[] read(java.io.RandomAccessFile a, java.io.RandomAccessFile b, long pos, int n) throws IOException {
            byte[] out = new byte[n];
            long cut = a.length();
            int k = (int) Math.max(0, Math.min(n, cut - pos));
            if (k > 0) { a.seek(pos); a.readFully(out, 0, k); }
            if (k < n) { b.seek(pos + k - cut); b.readFully(out, k, n - k); }
            return out;
        }

        public static Split from(File stage) {
            if (!new File(stage, "exefs/main").isFile() || !new File(stage, "exefs/sdk").isFile()
                    || new File(stage, "exefs/main.npdm").exists() || new File(stage, "base").exists()
                    || new File(stage, "updates").exists() || new File(stage, "romfs").exists()) return null;
            File[] indexes = stage.listFiles(f -> f.getName().endsWith(".json") && f.isFile());
            if (indexes == null || indexes.length != 1) return null;
            File index = indexes[0];
            try (java.io.RandomAccessFile file = new java.io.RandomAccessFile(index, "r")) {
                if (file.length() > 65536) return null;
                byte[] bytes = new byte[(int)file.length()];
                file.readFully(bytes);
                String text = new String(bytes, java.nio.charset.StandardCharsets.UTF_8);
                java.util.regex.Matcher title = java.util.regex.Pattern.compile("\"title\"\\s*:\\s*\"([A-F0-9]{16})\"").matcher(text);
                java.util.regex.Matcher profile = java.util.regex.Pattern.compile("\"profile\"\\s*:\\s*\"v([0-9]+)\"").matcher(text);
                java.util.regex.Matcher sizes = java.util.regex.Pattern.compile("\"volumes\"\\s*:\\s*\\[\\s*(\\d+)\\s*,\\s*(\\d+)\\s*\\]").matcher(text);
                if (!title.find() || !profile.find() || !sizes.find()) return null;
                long a = Long.parseLong(sizes.group(1)), b = Long.parseLong(sizes.group(2));
                File[] files = stage.getAbsoluteFile().getParentFile().listFiles();
                if (files == null || a <= 0 || b <= 0) return null;
                java.util.regex.Matcher program = java.util.regex.Pattern.compile("\\.nro\"\\s*:\\s*\\[\\s*(\\d{1,18})\\s*,\\s*(\\d{1,18})\\s*\\]", java.util.regex.Pattern.CASE_INSENSITIVE).matcher(text);
                boolean known = program.find();
                Split result = null;
                for (File first : files) {
                    String n = first.getName();
                    if (!n.toLowerCase(Locale.ROOT).endsWith(".zip.001") || !first.isFile() || first.length() != a) continue;
                    File second = new File(first.getParentFile(), n.substring(0, n.length()-1) + "2");
                    if (!second.isFile() || second.length() != b) continue;
                    if (result != null || !first.canRead() || !second.canRead()
                            || java.nio.file.Files.isSymbolicLink(first.toPath()) || java.nio.file.Files.isSymbolicLink(second.toPath())) return null;
                    result = new Split(index, first, title.group(1), Long.parseLong(profile.group(1)),
                            known ? Long.parseLong(program.group(1)) : 0, known ? Long.parseLong(program.group(2)) : 0);
                }
                return result;
            } catch (IOException | NumberFormatException e) { return null; }
        }
    }

    /** The versions a dump holds (each with its own exefs/main), lowest first; the base is version 0. A one-version folder (exefs/ at its top) has none: it needs a pack made elsewhere */
    static List<Long> versions(File dump) {
        Split pair = Split.from(dump);
        if (pair != null) return List.of(pair.version);
        List<Long> out = new ArrayList<>();
        try {
            if (Nup.isNup(dump)) {
                List<Nup> all = new ArrayList<>();
                all.add(Nup.open(dump));
                all.addAll(Nup.companions(dump));   // other versions of an NSP game, each an NSP of its own
                for (Nup n : all)
                    for (Nup.Pkg p : n.packages) {
                        long v = p.kind == Nup.BASE ? 0L : p.version;
                        if ((p.kind == Nup.BASE || p.kind == Nup.UPDATE) && isFile(n, p, "exefs/main") && !out.contains(v)) out.add(v);
                    }
            } else {
                if (new File(root(new File(dump, "base")), "exefs/main").isFile()) out.add(0L);   // a one-version folder (exefs/ at its top) has no version number: not here
                File[] ups = new File(dump, "updates").listFiles(File::isDirectory);
                if (ups != null) for (File u : ups) if (u.getName().matches("\\d+") && new File(root(u), "exefs/main").isFile()) out.add(Long.parseLong(u.getName()));
            }
        } catch (IOException | RuntimeException e) {
            // an unreadable dump holds no version here (DumpCheck says why)
        }
        out.sort(null);
        return out;
    }

    private static boolean isFile(Nup n, Nup.Pkg p, String path) throws IOException {
        Nup.Node x = n.lookup(p, path);
        return x != null && !x.dir;
    }

    /** One thing a dump holds, for the game page's Game files (MainActivity.gameTab): its kind (base, update, dlc, problem), its title and a detail line */
    public static final class Item {
        public final String kind, title, detail;

        public Item(String kind, String title, String detail) { this.kind = kind; this.title = title; this.detail = detail; }

        @Override public String toString() { return kind + ": " + title + (detail == null ? "" : " — " + detail); }
    }

    private static String updateVersion(File dump, Profile prof, long v) {
        String d = displayVersion(dump, 0, v);
        return d == null && prof != null ? prof.display(v) : d;
    }

    /** The file the card will prepare, which can be a different dump from the one it plays. */
    public static String updateOffer(File dump, Profile prof, long v) {
        if (v < 0) v = newest(dump);
        String d = v < 0 ? null : updateVersion(dump, prof, v);
        return d == null ? Words.s("state_offer", "Prepare game update") : Words.s("state_game_update_version", "Prepare game update %1$s", d);
    }

    /** An update in the player's words: "Update 1.2.1", or "Update" alone when neither the game's files nor the profile say its version (458752 is no version to show) */
    public static String updateName(File dump, Profile prof, long v) {
        String d = updateVersion(dump, prof, v);
        return d == null ? Words.s("update_name_plain", "Update") : Words.s("update_name", "Update %1$s", d);
    }

    /**
     * What a dump holds (read from the dump: a .nup's TOC is hashed, so off the main thread): the base game, each update with its version, and each DLC (its
     * title ID, and its name when its .nup carries one)
     */
    public static List<Item> contents(File dump, Profile prof) {
        List<Item> out = new ArrayList<>();
        try {
            if (Nup.isNup(dump)) {
                List<Nup> all = new ArrayList<>();
                all.add(Nup.open(dump));
                all.addAll(Nup.companions(dump));   // the DLC and other versions beside an NSP game, each an NSP of its own
                for (Nup n : all)
                for (Nup.Pkg p : n.packages) {
                    Nup.Pkg edition = n.edition();
                    if (edition != null && (p == edition || p.kind == Nup.BASE)) {
                        String title = p.kind == Nup.BASE ? Words.s("home_edition_choose_switch", "Nintendo Switch")
                                : Words.s("home_edition_choose_edition", "Nintendo Switch 2 Edition");
                        out.add(new Item("base", title, p.titleIdHex()));
                    } else if (p.kind == Nup.PROGRAM) out.add(new Item("base", "Program " + (p.titleId & 0xff), p.titleIdHex()));
                    else if (p.kind == Nup.BASE) out.add(new Item("base", Words.s("prepare_base_game", "Base game"), p.exefsDir == Nup.NONE ? "no game code of its own"
                            : n.lacksEdition() ? Words.s("prepare_no_edition_inside", "Only the Nintendo Switch version is in this file, not the Switch 2 Edition its name promises.") : null));
                    else if (p.kind == Nup.UPDATE)
                        out.add(new Item("update", updateName(dump, prof, p.version), null));
                    else if (p.kind == Nup.ADDON) {
                        String name = null;
                        try { byte[] m = n.metaBlock(p); if (m != null) name = Nup.Meta.parse(m).title; } catch (IOException e) { /* no name */ }
                        String tid = p.titleIdHex();
                        out.add(new Item("dlc", name != null ? name : "DLC " + tid, name != null ? tid : null));
                    }
                }
            } else {
                for (long v : versions(dump))
                    out.add(v == 0 ? new Item("base", Words.s("prepare_base_game", "Base game"), null)
                            : new Item("update", updateName(dump, prof, v), null));
                File[] dlc = new File(dump, "dlc").listFiles(File::isDirectory);
                if (dlc != null) {
                    java.util.Arrays.sort(dlc);
                    for (File d : dlc) {
                        String[] parts = d.list();
                        out.add(new Item("dlc", "DLC " + d.getName().toUpperCase(Locale.ROOT), parts == null || parts.length == 0 ? "empty" : parts.length == 1 ? null : parts.length + " versions"));
                    }
                }
            }
        } catch (IOException | RuntimeException e) {
            out.add(new Item("problem", Words.s("state_unreadable", "Game file cannot be read"), e.getMessage()));
        }
        if (out.stream().noneMatch(i -> i.kind.equals("dlc"))) out.add(new Item("dlc", Words.s("dlc_none", "No DLC"), null));
        return out;
    }

    /** The newest version a dump holds, -1 when none */
    public static long newest(File dump) {
        List<Long> v = versions(dump);
        return v.isEmpty() ? -1 : v.get(v.size() - 1);
    }

    /** Program 1 reads the original's newest data, including an update without code (pack_android.py's conorig). */
    public static long originalVersion(File dump) {
        if (!Nup.isNup(dump)) return newest(dump);
        try {
            Nup.Pkg p = Nup.open(dump).newest();
            long v = p == null ? -1 : p.kind == Nup.BASE ? 0 : p.version;
            for (Nup other : Nup.companions(dump))
                for (Nup.Pkg u : other.of(Nup.UPDATE))
                    if (u.exefsDir != Nup.NONE && u.romfsDir != Nup.NONE) v = Math.max(v, u.version);
            return v;
        } catch (IOException e) { return -1; }
    }

    /** A folder dump's folder of a version: updates/&lt;v&gt;, base (each its package: root), or the dump itself for a one-version folder */
    public static File dir(File dump, long v) {
        if (v != 0) return root(new File(dump, "updates/" + v));
        File b = new File(dump, "base");
        return b.isDirectory() || !new File(dump, "exefs").isDirectory() ? root(b) : dump;
    }

    /**
     * A version folder's package, the folder that holds its exefs/ and romfs/ (prepare/formats/gamedump.py package_root): the folder itself, or in OunceCake's layout
     * program/0/ in it (each content at program/&lt;index&gt;/, with program/ below that when a data content shares the index). Program 0 is the application's own;
     * a Switch 2 Edition's program/1/ is another program (programDir)
     */
    public static File root(File verDir) {
        for (String r : new String[] {"", "program/0", "program/0/program"}) {
            File d = r.isEmpty() ? verDir : new File(verDir, r);
            if (new File(d, "exefs").isDirectory() || new File(d, "romfs").isDirectory()) return d;
        }
        return verDir;
    }

    /**
     * Program n &gt; 0 of a folder dump (a Switch 2 Edition's program 1, prepare/formats/gamedump.py program_dir): the package (the folder with exefs/ and romfs/) of the
     * newest version that has its exefs/main.npdm, an update's, else the base's. Where the dump tools keep it: program/&lt;n&gt;/ in the version folder in the
     * console's layout (program/&lt;n&gt;/program/ when a data content shares the index), program&lt;n&gt;/ beside the version's exefs/ and romfs/ in the flattened one
     * (updates/&lt;v&gt;/program1/, leading zeros allowed), and Yoink's switch2/updates/&lt;v&gt;/ and switch2/base/ (program 1); a one-version folder's own
     * program&lt;n&gt;/ is the base's. null when none has it, and for a .nup whose programs are addressed by selector
     */
    public static File programDir(File dump, int n) {
        Object[] p = program(dump, n);
        return p == null ? null : (File) p[1];
    }

    /**
     * The version programDir's folder is of (its updates/&lt;v&gt;, 0 for the base's), -1 when there is none: the version pack_android.py --program packs (gamedump.py
     * program_dir picks the same folder) and writes as pack.tsv's version, so a generated program's build key (Profile.buildKey, Pack.generatedKey) is made from it
     */
    static long programVersion(File dump, int n) {
        if (Nup.isNup(dump)) {
            try {
                Nup.Pkg p = Nup.open(dump).find("program/" + n);
                return p == null ? -1 : p.version;
            } catch (IOException e) { return -1; }
        }
        Object[] p = program(dump, n);
        return p == null ? -1 : (Long) p[0];
    }

    /** The program's verified ID, or null if the dump has no such program. */
    public static String programId(File dump, int n) throws IOException {
        if (Nup.isNup(dump)) {
            Nup.Pkg p = Nup.open(dump).find("program/" + n);
            return p == null ? null : p.titleIdHex();
        }
        File dir = programDir(dump, n);
        return dir == null ? null : Npdm.programId(new File(dir, "exefs/main.npdm"));
    }

    /** The indexes of the dump's programs beside the game (program 0), lowest first: a Switch 2 Edition's 1, a collection's games. Empty when it cannot be read */
    public static List<Integer> programs(File dump) {
        java.util.TreeSet<Integer> out = new java.util.TreeSet<>();
        if (Nup.isNup(dump)) {
            try { for (Nup.Pkg p : Nup.open(dump).of(Nup.PROGRAM)) out.add((int) (p.titleId & 0xFF)); }
            catch (IOException e) { return new ArrayList<>(); }   // the start reports the file
            return new ArrayList<>(out);
        }
        List<File> vers = numbered(new File(dump, "updates"));
        vers.add(new File(dump, "base"));
        vers.add(dump);
        for (File v : vers)
            for (File parent : new File[] {v, new File(v, "program")}) {
                File[] found = parent.listFiles(f -> f.isDirectory() && f.getName().matches(parent.equals(v) ? "program0*[1-9]\\d{0,2}" : "[1-9]\\d{0,2}"));
                if (found != null) for (File f : found) out.add(Integer.parseInt(f.getName().replace("program", "")));
            }
        out.add(1);   // also in Yoink's switch2/
        out.removeIf(n -> n > 0xFF || programDir(dump, n) == null);
        return new ArrayList<>(out);
    }

    /** Program n's RomFS (a folder, or &lt;file&gt;.nup:program/&lt;n&gt;/romfs), null when it has none */
    public static String programRomfs(File dump, int n) throws IOException {
        if (Nup.isNup(dump)) {
            Nup nup = Nup.open(dump);
            Nup.Pkg p = nup.find("program/" + n);
            return p != null && hasRomfs(nup, p) ? Nup.spec(dump, "program/" + n, "romfs") : null;
        }
        File d = programDir(dump, n), romfs = d == null ? null : new File(d, "romfs");
        return romfs != null && romfs.isDirectory() ? romfs.getPath() : null;
    }

    /** programDir's search: {its version, its folder}, null when none has it */
    private static Object[] program(File dump, int n) {
        if (Nup.isNup(dump)) return null;
        long best = -1;
        File found = null;
        List<Object[]> vers = new ArrayList<>();   // {version, version folder, whether the folder is program n itself (Yoink's switch2/)}
        for (File u : numbered(new File(dump, "updates"))) vers.add(new Object[] {Long.parseLong(u.getName()), u, false});
        vers.add(new Object[] {0L, new File(dump, "base"), false});
        vers.add(new Object[] {0L, dump, false});
        if (n == 1) {
            for (File u : numbered(new File(dump, "switch2/updates"))) vers.add(new Object[] {Long.parseLong(u.getName()), u, true});
            vers.add(new Object[] {0L, new File(dump, "switch2/base"), true});
        }
        for (Object[] e : vers) {
            long ver = (Long) e[0];
            File v = (File) e[1];
            List<File> cands = new ArrayList<>();
            if ((Boolean) e[2]) cands.add(v);
            else {
                cands.add(new File(v, "program/" + n));
                cands.add(new File(v, "program/" + n + "/program"));
                File[] flat = v.listFiles(f -> f.isDirectory() && f.getName().matches("program0*[1-9]\\d{0,2}") && Integer.parseInt(f.getName().substring(7)) == n);
                if (flat != null) { java.util.Arrays.sort(flat); cands.addAll(java.util.Arrays.asList(flat)); }
            }
            for (File d : cands)
                if (ver > best && new File(d, "exefs/main.npdm").isFile()) { best = ver; found = d; break; }
        }
        return found == null ? null : new Object[] {best, found};
    }

    /**
     * A folder dump's control data (Nacp): the control/ folder with control.nacp of the newest version that has one, an update's, else the base's, in the
     * console's layout (program/0/control/) or the flattened one (&lt;version&gt;/control/). A dump of an installed game has only its update's (the Control
     * content goes with the update), which then stands for the game, as github.com/a55uka/nup pack takes it. null when none has it, and for a .nup
     */
    static File controlDir(File dump) {
        List<File> all = controlDirs(dump);
        return all.isEmpty() ? null : all.get(0);
    }

    /** Every version's, the newest first: what a newer one lacks, or has damaged, comes from the one before it (details) */
    private static List<File> controlDirs(File dump) {
        List<File> out = new ArrayList<>();
        if (Nup.isNup(dump)) return out;
        List<File> vers = numbered(new File(dump, "updates"));
        vers.sort((a, b) -> Long.compare(Long.parseLong(b.getName()), Long.parseLong(a.getName())));
        vers.add(new File(dump, "base"));
        vers.add(dump);
        for (File v : vers) { File d = ownControl(v); if (d != null) out.add(d); }
        return out;
    }

    /** One version folder's own control data, null when it has none */
    private static File ownControl(File v) {
        for (File d : new File[] {new File(root(v), "control"), new File(v, "program/0/control"), new File(v, "control")})
            if (new File(d, "control.nacp").isFile()) return d;
        return null;
    }

    /**
     * A game's name, publisher, version and icon as its own files give them, in a language (a tag) where they hold several, whatever the dump's layout: a
     * folder's control data, a .nup's or an NSP's metadata with the updates beside it, a split source's program. null when it has none
     */
    static Nacp.Control details(File dump, String lang) throws IOException {
        if (Nup.isNup(dump)) return Nup.details(dump);
        Split pair = Split.from(dump);
        if (pair != null) {
            Nacp.Control c = pair.control(lang), named = new Nacp.Control(pair.label(), null, null, null);
            return c == null ? named : c.or(named);
        }
        Nacp.Control out = null;
        for (File d : controlDirs(dump)) {
            Nacp.Control c = Nacp.read(d, lang);
            if (c != null) out = out == null ? c : out.or(c);
        }
        long newest = -1;
        for (File u : numbered(new File(dump, "updates"))) newest = Math.max(newest, Long.parseLong(u.getName()));
        return out == null || newest < 0 ? out : out.version(folderVersion(dump, newest));   // an older version's number is not the newest's
    }

    private static String folderVersion(File dump, long v) throws IOException {
        File d = ownControl(new File(dump, v == 0 ? "base" : "updates/" + v));
        Nacp.Control c = d == null ? null : Nacp.read(d, "en-US");
        return c == null ? null : c.version;
    }

    /** A display version in a file's name, as dump tools write it: "Game [title ID][v1.2.1].nup". A bracket without a dot is the numeric version, not this */
    private static final java.util.regex.Pattern NAMED_VERSION = java.util.regex.Pattern.compile("\\[v?(\\d{1,4}(?:\\.\\d{1,4}){1,2})\\]", java.util.regex.Pattern.CASE_INSENSITIVE);

    /**
     * The version the game shows for itself (1.2.1) when version v of it is played (0 the base), read from the file at each start, so a game prepared before
     * needs nothing new: what that version's own data says, else the one version in the file's name (for its newest version only). null when neither says
     */
    public static String displayVersion(File dump, int program, long v) {
        String own = null;
        try {
            if (Nup.isNup(dump)) own = Nup.displayVersion(dump, program > 0 ? "program/" + program : v == 0 ? "base" : "update/" + v);
            else {
                Split pair = Split.from(dump);
                Nacp.Control c = pair == null ? null : pair.control("en-US");
                if (c != null) own = c.version;
                else if (pair == null && program == 0) own = folderVersion(dump, v);
            }
        } catch (IOException | RuntimeException e) { /* the name may still say it; a game is never refused for its version */ }
        if (own != null && !own.isEmpty() && Character.isDigit(own.charAt(0))) return own;   // a port's "update 3" is no version
        long last = newest(dump);
        if (program > 0 || v != (last < 0 ? Nup.recordedVersion(dump) : last)) return null;
        java.util.regex.Matcher m = NAMED_VERSION.matcher(dump.getName());
        if (!m.find()) return null;
        String named = m.group(1);
        while (m.find()) if (!m.group(1).equals(named)) return null;   // two versions: no telling which
        return named;
    }

    /** The save and cache sizes version v's own control data gives (Nacp.sizesEnv), null when it has none: the host keeps its fixed ones */
    public static String sizesEnv(File dump, int program, long v) {
        try {
            if (Nup.isNup(dump)) {
                Nup.Meta m = Nup.metaOf(dump, program > 0 ? "program/" + program : v == 0 ? "base" : "update/" + v);
                return m == null ? null : m.sizes;
            }
            File d = program > 0 ? null : ownControl(new File(dump, v == 0 ? "base" : "updates/" + v));
            return d == null ? null : Nacp.sizesEnv(java.nio.file.Files.readAllBytes(new File(d, "control.nacp").toPath()));
        } catch (IOException | RuntimeException e) { return null; }
    }

    /** What version v of the game (0 the base) says of its threads in its own main.npdm (Npdm.env), read at each start; empty when it cannot be read */
    public static List<String> npdmEnv(File dump, int program, long v) {
        try {
            if (Nup.isNup(dump)) {
                byte[] b = Nup.npdm(dump, program > 0 ? "program/" + program : v == 0 ? "base" : "update/" + v);
                return b == null ? List.of() : Npdm.env(b);
            }
            File d = program > 0 ? programDir(dump, program) : dir(dump, v), f = d == null ? null : new File(d, "exefs/main.npdm");
            if (program == 0 && (f == null || !f.isFile())) f = Pack.npdmOf(dump);
            return f == null || !f.isFile() || f.length() > (4L << 20) ? List.of() : Npdm.env(java.nio.file.Files.readAllBytes(f.toPath()));
        } catch (IOException | RuntimeException e) { return List.of(); }   // the host keeps its own answer
    }

    /** The language codes the game says it has (Nacp.languages), null when its files do not say or cannot be read (no limit then) */
    public static String languages(File dump) {
        try {
            Nacp.Control c = details(dump, "en-US");
            return c == null ? null : c.languages;
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    /** What changes when details may */
    static String detailsKey(File dump, String lang) throws IOException {
        if (Nup.isNup(dump)) return Nup.detailsKey(dump);
        List<File> files = new ArrayList<>();
        Split pair = Split.from(dump);
        if (pair != null) files.addAll(List.of(pair.index, pair.first, pair.second()));
        else for (File d : controlDirs(dump)) files.add(new File(d, "control.nacp"));
        StringBuilder key = new StringBuilder(dump.getAbsolutePath()).append('|').append(lang);
        for (File f : files) key.append('|').append(f.getPath()).append(':').append(f.length()).append(':').append(f.lastModified());
        return key.toString();
    }

    /** The name in details, in the phone's language; null when there is none or it cannot be read (a game is never refused for its name) */
    public static String title(File dump) {
        try {
            Nacp.Control c = details(dump, Nacp.phoneLanguage());
            return c == null ? null : c.title;
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    private static List<File> numbered(File parent) {
        List<File> out = new ArrayList<>();
        File[] l = parent.listFiles(f -> f.isDirectory() && f.getName().matches("\\d{1,18}"));
        if (l != null) out.addAll(java.util.Arrays.asList(l));
        return out;
    }

    private static boolean nonEmpty(File d) {
        String[] l = d.list();
        return l != null && l.length > 0;
    }

    /**
     * Where a part of a version is, as the tools take it: "exefs[/…]" or "romfs[/…]" of the version itself, else of the base. A folder's path, or a .nup's
     * &lt;file&gt;.nup:&lt;selector&gt;/&lt;sub&gt; (NUP.md "Naming a package"). For a part neither has, the version's own path (whose absence the caller reports)
     */
    public static String path(File dump, long v, String sub) {
        Split pair = Split.from(dump);
        if (pair != null && pair.version == v) return new File(sub.equals("romfs") || sub.startsWith("romfs/") ? pair.first : dump, sub).getPath();
        boolean romfs = sub.equals("romfs") || sub.startsWith("romfs/");
        if (Nup.isNup(dump)) { String sel = selector(dump, v, romfs); return Nup.spec(Nup.holder(dump, sel), sel, sub); }
        File own = dir(dump, v), base = dir(dump, 0);
        if (v != 0 && own.isDirectory() && !has(own, romfs, sub) && has(base, romfs, sub)) return new File(base, sub).getPath();   // a version the dump does not have: its own path (missing)
        return new File(own, sub).getPath();
    }

    private static boolean has(File verDir, boolean romfs, String sub) {
        return romfs ? nonEmpty(new File(verDir, "romfs")) : new File(verDir, sub).exists();
    }

    /** The .nup package of a version's code (romfs false) or RomFS: the version's own when it has that part, else the base's */
    public static String selector(File nup, long v, boolean romfs) {
        String own = Nup.versionSelector(v);
        if (v == 0) return own;
        try {
            Nup n = Nup.open(Nup.holder(nup, own));   // an update can be a file of its own beside the game's, which then has the base
            Nup.Pkg p = n.find(own);
            if (p != null && (romfs ? hasRomfs(n, p) : p.exefsDir != Nup.NONE)) return own;
            n = Nup.open(Nup.holder(nup, "base"));
            Nup.Pkg b = n.base();
            if (p != null && b != null && (romfs ? hasRomfs(n, b) : b.exefsDir != Nup.NONE)) return "base";   // only for a version the game has
        } catch (IOException e) {
            // the version's own: reading it reports the error
        }
        return own;
    }

    private static boolean hasRomfs(Nup n, Nup.Pkg p) throws IOException {
        Nup.Node d = n.dir(p.romfsDir);
        return d != null && d.childCount > 0;
    }

    /** Whether a version has a RomFS (its own or the base's) with files */
    public static boolean hasRomfs(File dump, long v) {
        Split pair = Split.from(dump);
        if (pair != null) return pair.version == v;
        try {
            if (Nup.isNup(dump)) {
                String sel = selector(dump, v, true);
                Nup n = Nup.open(Nup.holder(dump, sel));
                Nup.Pkg p = n.find(sel);
                return p != null && hasRomfs(n, p);
            }
            return nonEmpty(new File(path(dump, v, "romfs")));
        } catch (IOException e) {
            return false;
        }
    }

    /** Whether a dump is one Prepare can start from: some version with exefs/main, exefs/main.npdm and a RomFS (its own or the base's) */
    public static boolean preparable(File dump) {
        Split pair = Split.from(dump);
        if (pair != null) return find(dump, false).error == null;
        for (long v : versions(dump)) if (exists(dump, v, "exefs/main.npdm") && hasRomfs(dump, v)) return true;
        return false;
    }

    /** Whether a file of a version (its own, else the base's) exists */
    static boolean exists(File dump, long v, String sub) {
        if (!Nup.isNup(dump)) return new File(path(dump, v, sub)).isFile();
        try {
            String sel = selector(dump, v, sub.startsWith("romfs"));
            Nup n = Nup.open(Nup.holder(dump, sel));
            Nup.Pkg p = n.find(sel);
            return p != null && isFile(n, p, sub);
        } catch (IOException e) {
            return false;
        }
    }

    /** "the base", "update 458752" */
    public static String name(long v) { return v == 0 ? "the base" : "update " + v; }

    /** What a dump holds, for a message: "the base (main 9e244438c3d8ef1c…) and update 65536 (main 1a2b…)" */
    static String describe(File dump) {
        List<Long> vs = versions(dump);
        if (vs.isEmpty()) return "no game code (no exefs/main in the base or an update)";
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < vs.size(); i++) {
            long v = vs.get(i);
            s.append(i == 0 ? "" : i == vs.size() - 1 ? " and " : ", ").append(name(v));
            String id = mainBuild(dump, v);
            if (id != null) s.append(" (main ").append(id, 0, 16).append("…)");
        }
        return s.toString();
    }

    /** What {@link #find} found: the game and the version Prepare starts from with its modules' build IDs, or why there is none (error, a sentence) */
    public static final class Found {
        public String titleId, error;
        public Profile profile;
        public long version = -1;
        public long build = -1;   // the profile's build row (its version key) whose build IDs the version's modules have: another number than version when the dump keeps that code under another version
        public final Map<String, String> buildIds = new LinkedHashMap<>();   // module → its NSO build ID (64 hex digits)
        int dlc;
        public boolean otherBuild;   // refused only because no version is one of the profile's builds: Try anyway (find with anyBuild) can prepare it untested
        boolean turn;         // the game gives up a pack its own host plays for this version: noted (Profile.general) only once it can be prepared (DumpCheck)
        boolean untested;     // found with anyBuild: the newest version, of a build the profile does not list
        public String detail = "";   // the technical part of error (build IDs, what this app supports), for Details
    }

    /**
     * The version of a dump Prepare starts from, in any of the three layouts: its title ID (the base's main.npdm, else the newest update's), then, newest first,
     * the version whose modules are one of the profile's builds (by their NSO build IDs, wherever the version's code is), with its main.npdm of that title and a
     * RomFS with files (its own or the base's). A dump of another build is refused with what it holds and what this app supports.
     */
    public static Found find(File dump) { return find(dump, false); }

    /**
     * anyBuild (Prepare, the player's choice after the question): the dump is taken as a game without a profile, also where a pack made with the profile is here (Profile.general).
     * Where the generic host can't take the title (Try anyway): a dump none of whose versions is one of the profile's builds is not refused; its newest version with
     * main.npdm and a RomFS is taken (untested), with its modules' own build IDs. The rewriter then applies only what holds for any build (build-gated cuts and the
     * host's fixed addresses check the build ID), and the shaders are found by key
     */
    public static Found find(File dump, boolean anyBuild) { return find(dump, anyBuild, 0); }

    /**
     * program n &gt; 0: program n of a dump instead of the game (a Switch 2 Edition's program 1, programDir) when this APK has no profile of it (Edition: the
     * player picked the Edition at Play): its title ID (its main.npdm's), its version (programVersion) and its own ExeFS's modules, registered for the generic host
     * as an unlisted program 0 is (discover). The job then packs it with pack_android.py --program n. A program with a profile of its own still needs a computer-made pack.
     */
    public static Found find(File dump, boolean anyBuild, int program) {
        Found f = new Found();
        f.error = find(f, dump, anyBuild, program, false);
        return f;
    }

    private static String find(Found f, File dump, boolean anyBuild, int program, boolean general) {
        String fn = dump.getName();
        boolean nup = Nup.isNup(dump);
        if (Nup.wrongCase(dump)) return fn + ": rename it so that its name ends in \".nup\" or \".nsp\" (lower case); the tools and the game read only that name.";
        if (nup) {
            if (!Nup.picked(dump) && (!dump.isFile() || !dump.canRead())) return dump + " is not a file this app can read. Check that All files access is on.";
            try { Nup.open(dump); } catch (IOException e) { return fn + " cannot be used: " + e.getMessage(); }
        } else if (!dump.isDirectory()) return dump + " is not a folder this app can read. Check that All files access is on.";
        Split pair = Split.from(dump);
        if (pair != null) {
            if (program != 0) return "Split sources require program 0.";
            Profile registered = Profile.curated(pair.title);
            if (registered == null) {
                if (!Profile.switch2(pair.title) || !Profile.canGenerate(pair.title) || pair.version > 0xffffffffL)
                    return Profile.notIncluded(pair.title, null);
                try {
                    for (String name : List.of("main", "sdk")) {
                        byte[] head = BuildCheck.mod(dump, String.valueOf(pair.version), name).head(0x100);
                        String bid = BuildCheck.nsoBuildId(head, name);
                        if (bid.substring(0, 32).matches("0+")) return "Missing module build ID.";
                        f.buildIds.put(name, bid);
                    }
                    f.titleId = pair.title;
                    f.version = f.build = pair.version;
                    f.profile = Profile.register(dump, pair.title, title(dump), pair.version, f.buildIds);
                    return null;
                } catch (IOException e) { return e.getMessage(); }
            }
            Map<String, String> row = registered.buildMap().get(pair.version);
            Map<String, String> actual = row == null || row.size() != 2 || !row.containsKey("main") || !row.containsKey("sdk")
                    ? null : ids(dump, pair.version, row);
            if (actual == null) return "Split source modules do not match a registered build.";
            f.titleId = pair.title;
            f.version = f.build = pair.version;
            f.buildIds.putAll(actual);
            return null;
        }
        List<Long> have = versions(dump);
        if (have.isEmpty()) {
            if (!nup && new File(dump, "exefs/main.npdm").isFile())
                return fn + " is one version's folder. Pick the dump folder above it, the one with base/ (and updates/).";
            return nup ? fn + " holds no game code: no exefs/main in its base or an update package."
                    : dump + " is not a dump folder: it has no base/exefs/main and no updates/<version>/exefs/main. Pick the folder with base/ or updates/ (and dlc/).";
        }
        try {
            f.titleId = program > 0 ? programId(dump, program) : Pack.titleIdOf(dump);
            if (f.titleId == null) return fn + " has no program " + program + " (a folder dump keeps it in updates/<version>/program/" + program + "/ or base/program/" + program + "/).";
        } catch (IOException e) {
            return e.getMessage();
        }
        Profile prof = Profile.curated(f.titleId);
        // taken off its own host: noted only once this version was read, so a damaged file or a stop in between leaves the prepared one playable
        boolean turn = prof != null && (general || program > 0 && Profile.mayTurn(f.titleId, false));
        if (turn) prof = null;
        if (program > 0 && (prof != null || !Profile.canGenerate(f.titleId)))   // only the generic host's program n is prepared here
            return prof == null ? Profile.notIncluded(f.titleId, null)
                    : f.titleId + " (program " + program + " of this dump) has a profile of its own: make its pack on a computer with prepare/pack/pack_android.py --program " + program + ".";
        if (prof == null && Profile.canGenerate(f.titleId)) {
            try {
                // Prepare here builds program 0, or program n when asked (a Switch 2 Edition's program 1 without a profile). A card for a bundled Edition still needs its own pack.
                if (program == 0 && !Profile.switch2(f.titleId) && !Pack.playableIdOf(dump).equals(f.titleId))
                    return Profile.notIncluded(f.titleId, null);
                long version = program > 0 ? programVersion(dump, program) : have.get(have.size() - 1);
                f.profile = discover(dump, f.titleId, version, f.buildIds, program);
                f.version = f.build = version;
                if (nup) f.dlc = Nup.open(dump).of(Nup.ADDON).size();
                else {
                    File[] dlc = new File(dump, "dlc").listFiles(File::isDirectory);
                    f.dlc = dlc == null ? 0 : dlc.length;
                }
                f.turn = turn && !Profile.mayTurn(f.titleId, false);
                if (turn && !f.turn && !Profile.general(f.titleId, anyBuild)) return "This version could not be noted as the one to prepare: the device's storage is full. Free some space and try again.";
                return null;
            } catch (IOException e) { return e.getMessage(); }
        }
        if (prof == null) {
            // a dump whose program n > 0 this APK runs (Pack.playableIdOf) holds that program: Profile.missing's sentence for a Switch 1-only dump does not apply
            String other;
            try { other = Pack.playableIdOf(dump); } catch (IOException e) { other = f.titleId; }
            return other.equals(f.titleId) ? Profile.missing(f.titleId, null) : Profile.notIncluded(f.titleId, null);
        }
        Map<Long, Map<String, String>> builds = prof.buildMap();
        for (int i = have.size() - 1; i >= 0 && f.version < 0; i--) {
            long v = have.get(i);
            for (Map.Entry<Long, Map<String, String>> row : builds.entrySet()) {
                Map<String, String> ids = ids(dump, v, row.getValue());
                if (ids != null) { f.version = v; f.build = row.getKey(); f.buildIds.putAll(ids); break; }
            }
        }
        // A profile holds for the versions it lists. Any other one is prepared as a game without a profile, which takes every version
        // (also when an older version in the file is a listed one: the newest is what the player expects)
        if (f.version < 0 ? Profile.mayTurn(f.titleId, anyBuild) : f.version != have.get(have.size() - 1) && Profile.mayTurn(f.titleId, false)) {
            f.version = f.build = -1;
            f.buildIds.clear();
            return find(f, dump, anyBuild, program, true);
        }
        if (f.version < 0 && anyBuild) {   // Try anyway: the newest version that has its code, its main.npdm and a RomFS, with its modules' own build IDs
            Map<String, String> first = builds.isEmpty() ? Map.of() : builds.values().iterator().next();
            for (int i = have.size() - 1; i >= 0 && f.version < 0; i--) {
                long v = have.get(i);
                if (!exists(dump, v, "exefs/main.npdm") || !hasRomfs(dump, v)) continue;
                Map<String, String> ids = new LinkedHashMap<>();
                for (String m : first.keySet()) {
                    try {
                        BuildCheck.Mod mod = BuildCheck.mod(dump, String.valueOf(v), m);
                        if (mod.exists()) ids.put(m, BuildCheck.nsoBuildId(mod.head(0x60), mod.label));
                    } catch (IOException e) {
                        // an unreadable module: the rewrite says so
                    }
                }
                if (!ids.containsKey("main")) continue;
                f.version = v;
                f.untested = true;
                f.buildIds.putAll(ids);
            }
        }
        if (f.version < 0) {
            f.otherBuild = true;
            f.detail = "The dump holds " + describe(dump) + ".\n" + prof.supported();
            return "This file holds " + prof.name + " (" + Profile.versionName(have.get(have.size() - 1)) + "). The version prepared on this device is " + prof.supportedShort()
                    + ". You can prepare this one too, but the prepared one can't be played from then on. Your saves stay.";
        }
        long v = f.version;
        String where = nup ? fn + ":" + selector(dump, v, false) : name(v);
        if (!exists(dump, v, "exefs/main.npdm")) return where + " has no exefs/main.npdm: the dump is incomplete.";
        if (!hasRomfs(dump, v)) return name(v) + " of " + fn + " has no RomFS with files (neither its own nor the base's): the dump is incomplete.";
        try {
            String id = npdmTitle(dump, v);
            if (!id.equals(f.titleId)) return where + " is of " + id + ", the game is " + f.titleId + ".";
            if (nup) f.dlc = Nup.open(dump).of(Nup.ADDON).size();
        } catch (IOException e) {
            return where + ": " + e.getMessage();
        }
        if (!nup) {
            File[] dlc = new File(dump, "dlc").listFiles(File::isDirectory);
            f.dlc = dlc == null ? 0 : dlc.length;
        }
        // the RomFS is this version's data (game.tsv romfs_check: a file line that differs between versions, where romfs_marker cannot tell)
        // (Try anyway: not checked, the rows are of the builds the profile lists)
        return f.untested ? null : RomfsCheck.check(prof, path(dump, v, "romfs"), f.buildIds.get("main"), f.build >= 0 ? f.build : v);   // named by the build's own version (BuildCheck.build)
    }

    /**
     * The newest version of a dump whose modules are this build (module → build ID, by prefix: game.tsv keeps 16 bytes, pack.tsv 32), -1 when none. A build is
     * identified by its code, not by its version number: identical build IDs are identical code (the rewriter's cuts and the host's build gates are keyed by
     * build ID), so a dump that keeps a supported build's code under another version number (Mario Kart World "1.8.1" with 1.8.0's modules) is that build
     */
    public static long versionWith(File dump, Map<String, String> build) {
        if (build == null || build.isEmpty()) return -1;
        List<Long> vs = versions(dump);
        for (int i = vs.size() - 1; i >= 0; i--) if (ids(dump, vs.get(i), build) != null) return vs.get(i);
        return -1;
    }

    /** A version's modules' build IDs when they are all of this profile build row's, else null */
    public static Map<String, String> ids(File dump, long v, Map<String, String> row) {
        Map<String, String> out = new LinkedHashMap<>();
        if (row.isEmpty()) return null;
        for (Map.Entry<String, String> m : row.entrySet()) {
            try {
                BuildCheck.Mod mod = BuildCheck.mod(dump, String.valueOf(v), m.getKey());
                if (!mod.exists()) return null;
                String id = BuildCheck.nsoBuildId(mod.head(0x60), mod.label);
                if (!id.startsWith(m.getValue())) return null;
                out.put(m.getKey(), id);
            } catch (IOException e) {
                return null;
            }
        }
        return out;
    }

    /** The program ID of a version's main.npdm (its own, else the base's) */
    static String npdmTitle(File dump, long v) throws IOException {
        if (!Nup.isNup(dump)) return Npdm.programId(new File(path(dump, v, "exefs/main.npdm")));
        String sel = selector(dump, v, false);
        Nup n = Nup.open(Nup.holder(dump, sel));   // an update can be a file of its own
        Nup.Pkg p = n.find(sel);
        Nup.Node x = p == null ? null : n.lookup(p, "exefs/main.npdm");
        if (x == null || x.dir) throw new IOException("no exefs/main.npdm");
        return Npdm.programId(n.read(x, -1), dump.getName() + ":" + sel + "/exefs/main.npdm");
    }

    /** Why a version without game data can't be prepared; update: the files hold an update and no base game */
    private static String noData(boolean update) {
        return update ? Words.s("dump_update_without_data", "This is an update without the game data (RomFS). Pick a file that holds the base game and the update together. Or pick the original update file (NSP): the app then asks for the base game.")
                : Words.s("dump_without_data", "The game data (RomFS) is missing from these game files. Make them again with the base game, its update and its DLC.");
    }

    /**
     * A generated build uses the latest version's own complete ExeFS and the RomFS available to that version. Program n &gt; 0 (a folder dump's, programDir): its own
     * ExeFS (BuildCheck.mod's "program/&lt;n&gt;") and RomFS, and program 0's newest RomFS, which pack_android.py --program mounts beside it as "conorig"
     */
    private static Profile discover(File dump, String id, long version, Map<String, String> modules, int program) throws IOException {
        File pd = program > 0 ? programDir(dump, program) : null;
        boolean romfs = program == 0 ? hasRomfs(dump, version)
                : hasRomfs(dump, originalVersion(dump)) && (Nup.isNup(dump) || pd != null && new File(pd, "romfs").isDirectory());
        if (version < 0 || version > 0xffffffffL || !romfs) throw new IOException(romfs ? "The selected version has no usable version number."
                : noData(program == 0 && version > 0 && !versions(dump).contains(0L)));
        byte[] npdm;
        List<String> names = new ArrayList<>();
        String label = null;
        if (Nup.isNup(dump)) {
            String selector = program > 0 ? "program/" + program : Nup.versionSelector(version);
            Nup n = Nup.open(Nup.holder(dump, selector));
            Nup.Pkg pkg = n.find(selector);
            long title = Long.parseUnsignedLong(id, 16);
            if (pkg == null || pkg.titleId != title && !(pkg.kind == Nup.UPDATE && pkg.titleId == (title | 0x800)))
                throw new IOException("The package title ID differs from the program ID.");
            if (program > 0 && !hasRomfs(n, pkg)) throw new IOException("The selected program has no usable RomFS.");
            Nup.Node meta = n.lookup(pkg, "exefs/main.npdm");
            if (meta == null || meta.dir || meta.size > (4L << 20)) throw new IOException("Invalid or missing exefs/main.npdm.");
            npdm = n.read(meta, -1);
            for (Nup.Node node : n.children(n.dir(pkg.exefsDir))) if (!node.dir) names.add(node.name);
            label = title(dump);
        } else {
            File exe = new File(pd != null ? pd : dir(dump, version), "exefs");
            File meta = new File(exe, "main.npdm");
            if (!meta.isFile() || meta.length() > (4L << 20)) throw new IOException("Invalid or missing exefs/main.npdm.");
            npdm = java.nio.file.Files.readAllBytes(meta.toPath());
            File[] files = exe.listFiles(File::isFile);
            if (files == null) throw new IOException("Cannot read " + exe);
            for (File file : files) names.add(file.getName());
            Nacp.Control own = pd == null ? null : Nacp.read(new File(pd, "control"), Nacp.phoneLanguage());
            label = pd == null ? title(dump) : own == null ? null : own.title;
        }
        if (!Npdm.checkedProgramId(npdm, "main.npdm").equals(id)) throw new IOException("The selected version belongs to another title.");
        if (label == null) {
            int end = 0x20;
            while (end < 0x30 && npdm[end] != 0) end++;
            label = new String(npdm, 0x20, end - 0x20, java.nio.charset.StandardCharsets.UTF_8);
            if (label.equals("Application")) label = null;   // the SDK's default: no name (Profile.register takes the title ID)
        }
        for (String name : names) {
            if (name.equals("main.npdm")) continue;
            if (name.isEmpty() || name.contains("/") || name.contains("\\") || name.equals(".") || name.equals(".."))
                throw new IOException("Invalid ExeFS file name.");
            boolean module = name.matches("main|rtld|sdk|subsdk[0-9]");
            byte[] head = BuildCheck.mod(dump, program > 0 ? "program/" + program : String.valueOf(version), name).head(module ? 0x100 : 4);
            if (!module) {
                if (java.util.Arrays.equals(head, new byte[]{'N', 'S', 'O', '0'}))
                    throw new IOException("Unsupported ExeFS module " + name);
                continue;
            }
            if (head.length < 0x100) throw new IOException("Truncated NSO header in " + name);
            String build = BuildCheck.nsoBuildId(head, name);
            if (build.substring(0, 32).matches("0+")) throw new IOException("Missing build ID in " + name);
            if (modules.put(name, build) != null) throw new IOException("Duplicate ExeFS module " + name);
        }
        if (!modules.containsKey("main")) throw new IOException("The selected version has no main NSO.");
        return Profile.register(dump, id, label, version, modules);
    }

    /** A version's main build ID (32 hex digits, lower case), null when it cannot be read */
    static String mainBuild(File dump, long v) {
        try {
            BuildCheck.Mod m = BuildCheck.mod(dump, String.valueOf(v), "main");
            if (!m.exists()) return null;
            return BuildCheck.nsoBuildId(m.head(0x60), m.label).substring(0, 32).toLowerCase(Locale.ROOT);
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }
}
