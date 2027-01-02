package dev.nxnative.android.formats;


import java.io.Closeable;
import java.io.EOFException;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.BitSet;
import java.util.Collections;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

import static dev.nxnative.android.formats.Nsp.need;
import static dev.nxnative.android.formats.NspCrypto.range;

/**
 * A .nup game dump (platform/android/NUP.md; the format's SPEC.md, 1.0-draft), read only, never written. {@link #open} checks the superblock and the TOC's SHA-256 (the TOC
 * is streamed through the hash, not kept) and keeps the package records; a package's tree (exefs/main, main.npdm, whether romfs/ has files) is then read from the
 * TOC by position. Files are read whole or by their first bytes, raw, zstd (Zstd) or indexed LZ4B; a whole read is checked against the file's SHA-256.
 * <p>
 * Naming (NUP.md "Naming a package"): {@code <file>.nup:<selector>[/<path>]}, split at the last ".nup:", with the selector {@code base}, {@code program/<n>}, {@code update/<version>}
 * or {@code addon/<16 hex digits>}. {@link #parse} reads one, {@link #spec} writes one. No Android classes: the JVM test runs it on the Mac.
 * <p>
 * Reading goes through a {@link Source}: a plain file, or, for a .nup the user picked with the system file picker (no path the app may open without All files
 * access: PickedNup), a descriptor from the {@link #opener} the app installs. Such a file has a stand-in path in app storage that names it wherever a path
 * names a game; nothing exists at that path.
 */
public final class Nup {
    public static final int BASE = 0, UPDATE = 1, ADDON = 2;
    public static final int PROGRAM = 5;   // another program of the application (a base on disk, classifyBases): internal only, never a valid on-disk kind
    public static final long NONE = 0xFFFFFFFFL;
    public static final String EXT = ".nup";
    /** A plaintext NSP (NSP Box) is read as a NUP file too: {@link Nsp} makes its TOC, its files are extents of it */
    public static final String EXT_NSP = ".nsp";

    /** The container extension a file name ends with (".nup" or ".nsp", lower case, with something before it), else null */
    public static String extOf(String name) {
        if (name == null) return null;
        for (String e : new String[] {EXT, EXT_NSP}) if (name.endsWith(e) && name.length() > e.length()) return e;
        return null;
    }

    /** One package record */
    public static final class Pkg {
        final int index, flags;
        public int kind;   // normalized once before publishing the package list
        public long titleId, romfsDir;   // a pair's program ID and data directory are resolved together
        public final long version, rootDir, exefsDir;
        public long needs;   // an NSP's DLC: the game's version it asks for (its content meta); 0: none, or not told (a .nup)
        long metaOffset, metaSize;   // where its meta block is (icon, name, version...), 0 if it has none
        byte[] meta;   // an NSP's, made from its Control content (Nsp.build); null: none, or a .nup's (metaOffset)
        public boolean found;   // its record leaves out its data folder, which lies beside its code (dataBeside)
        private long compressedMax = -1;   // Only the summary lives as long as this verified archive.

        Pkg(int index, long titleId, long rootDir, long exefsDir, long romfsDir, long version, int kind, int flags) {
            this.index = index;
            this.titleId = titleId;
            this.rootDir = rootDir;
            this.exefsDir = exefsDir;
            this.romfsDir = romfsDir;
            this.version = version;
            this.kind = kind;
            this.flags = flags;
        }

        public String titleIdHex() { return String.format(Locale.ROOT, "%016X", titleId); }

        /** This package's selector: base, program/&lt;n&gt;, update/&lt;version&gt;, addon/&lt;title ID, lower case&gt; (null for another kind) */
        public String selector() {
            switch (kind) {
                case BASE: return "base";
                case PROGRAM: return "program/" + (titleId & 0xff);
                case UPDATE: return "update/" + version;
                case ADDON: return "addon/" + String.format(Locale.ROOT, "%016x", titleId);
                default: return null;
            }
        }
    }

    /** A directory or a file of the TOC */
    public static final class Node {
        public final boolean dir;
        final long index;   // into dirs[] or files[]
        public final String name;
        public final long size, extentOffset, extentSize, firstChild, childCount;
        final int codec;
        final byte[] sha256;

        Node(boolean dir, long index, String name, long size, long extentOffset, long extentSize, int codec, byte[] sha256, long firstChild, long childCount) {
            this.dir = dir;
            this.index = index;
            this.name = name;
            this.size = size;
            this.extentOffset = extentOffset;
            this.extentSize = extentSize;
            this.codec = codec;
            this.sha256 = sha256;
            this.firstChild = firstChild;
            this.childCount = childCount;
        }
    }

    /**
     * Where a .nup's bytes come from: a channel read by position (pread), its size, and what identifies its content for the caches (path or document, size, time).
     * close() closes the channel and what it came from (a file, or a descriptor the provider gave).
     */
    public static class Source implements Closeable {
        final FileChannel ch;
        public final long size;
        public final String key;
        private final Closeable owner;

        public Source(FileChannel ch, long size, String key, Closeable owner) { this.ch = ch; this.size = size; this.key = key; this.owner = owner; }

        /** n bytes at pos into b[off..], all of them (EOFException when the file ends first) */
        public void read(long pos, byte[] b, int off, int n) throws IOException {
            ByteBuffer bb = ByteBuffer.wrap(b, off, n);
            while (bb.hasRemaining()) {
                int k = ch.read(bb, pos + (bb.position() - off));
                if (k < 0) throw new EOFException("the file ends at byte " + (pos + bb.position() - off) + ", before byte " + (pos + n));
                if (k == 0) throw new IOException("no progress reading the file at byte " + (pos + bb.position() - off));
            }
        }

        @Override public void close() throws IOException {
            try { ch.close(); } finally { if (owner != null) owner.close(); }
        }
    }

    /** Opens the .nup files that are not plain files (PickedNup: a document picked with the system file picker) */
    public interface Opener {
        /** Whether f is one of its stand-in paths (then {@link #open} answers for it; nothing exists at f itself) */
        boolean owns(File f);

        /** f's bytes; an IOException with a sentence when it cannot be opened (moved, deleted, its permission taken back) */
        Source open(File f) throws IOException;
    }

    /** Set once per process by the app (NxApp); null on the JVM unless a test sets one */
    public static volatile Opener opener;

    /**
     * The recovery index kept for a game whose .nup was converted to NX and is gone (NxPlayback.records), null when it has none. It is the .nup's header and
     * table of contents, then each package's meta block in the table's order (nx_restore.rs): the name, version and icon without the game's files
     */
    public static volatile java.util.function.Function<File, File> records;

    public static File records(File game) {
        java.util.function.Function<File, File> r = records;
        return r == null || extOf(game.getName()) == null ? null : r.apply(game);
    }

    /** The game's package records for its details: the .nup's, else its recovery index's. Never for what is read from the game's files */
    private static Nup described(File game, boolean verify) throws IOException {
        try {
            return verify ? open(game) : peek(game);
        } catch (IOException e) {
            File index = records(game);
            if (index == null) throw e;
            try (Source src = source(index)) { return read(index, src, false, true); }
        }
    }

    /** Whether f is a picked .nup (read through the opener, not by its path) */
    public static boolean picked(File f) {
        Opener o = opener;
        return f != null && o != null && o.owns(f);
    }

    /** f's source: the opener's for a picked .nup, else the file's */
    public static Source source(File f) throws IOException {
        Opener o = opener;
        if (o != null && o.owns(f)) return o.open(f);
        if (!f.isFile()) throw new IOException(f + " is not a file");
        RandomAccessFile r = new RandomAccessFile(f, "r");
        try {
            return new Source(r.getChannel(), r.length(), f.getAbsolutePath() + "|" + r.length() + "|" + f.lastModified(), r);
        } catch (IOException | RuntimeException e) {
            r.close();
            throw e;
        }
    }

    public final File file;
    /** Its source's key when it was read: what changes when the file does (BuildCheck's cache) */
    public final String identity;
    final long fileSize, tocOffset, tocSize, blobOffset, dirCount, fileCount, poolOff, poolSize;
    public final List<Pkg> packages;
    private final long offDir, offFile, offKids;
    private byte[] synth;   // an NSP's TOC (Nsp.build); null for a .nup, whose TOC is read from the file

    private Nup(File file, String identity, long fileSize, long tocOffset, long tocSize, long blobOffset, long dirCount, long fileCount, long poolOff, long poolSize,
                List<Pkg> packages) {
        this.file = file;
        this.identity = identity;
        this.fileSize = fileSize;
        this.tocOffset = tocOffset;
        this.tocSize = tocSize;
        this.blobOffset = blobOffset;
        this.dirCount = dirCount;
        this.fileCount = fileCount;
        this.poolOff = poolOff;
        this.poolSize = poolSize;
        this.packages = Collections.unmodifiableList(packages);
        offDir = 0x30 + 0x40L * packages.size();
        offFile = offDir + 0x18 * dirCount;
        offKids = offFile + 0x50 * fileCount;
    }

    /** Whether a path is a .nup file by its name (ends with ".nup", lower case, as the host's and the tools' split at ".nup:" needs) */
    public static boolean isNup(File f) { return f != null && extOf(f.getName()) != null && !f.isDirectory(); }

    /** A .nup named with another case of the extension: the tools and the host would not take it */
    public static boolean wrongCase(File f) { return f != null && extOf(f.getName()) == null && extOf(f.getName().toLowerCase(Locale.ROOT)) != null && f.isFile(); }

    // ---- Naming ----

    private static final Pattern SEL = Pattern.compile("(base|program/[1-9][0-9]*|update/[0-9]+|addon/[0-9a-fA-F]{16})(/.*)?");

    /** A parsed name: the .nup's path, its selector (null: none, the default package) and the path after it ("" when none; no leading '/') */
    public static final class Ref {
        public final String path, selector, sub;

        Ref(String path, String selector, String sub) { this.path = path; this.selector = selector; this.sub = sub; }

        @Override public String toString() { return selector == null ? path : path + ":" + selector + (sub.isEmpty() ? "" : "/" + sub); }
    }

    /** null when the name has no ".nup:" and does not end with ".nup"; IllegalArgumentException for a bad selector */
    public static Ref parse(String spec) {
        if (spec == null) return null;
        int k = Math.max(spec.lastIndexOf(EXT + ":"), spec.lastIndexOf(EXT_NSP + ":"));   // both are 4 characters
        if (k < 0) return extOf(spec) != null ? new Ref(spec, null, "") : null;
        String path = spec.substring(0, k + EXT.length()), rest = spec.substring(k + EXT.length() + 1);
        if (rest.isEmpty()) return new Ref(path, null, "");
        Matcher m = SEL.matcher(rest);
        if (!m.matches()) throw new IllegalArgumentException("not a package of a .nup: \"" + rest + "\" (base, program/<n>, update/<version> or addon/<16 hex digits>)");
        String sel = m.group(1);
        if (sel.startsWith("addon/")) sel = sel.toLowerCase(Locale.ROOT);
        if (sel.startsWith("update/")) sel = "update/" + Long.parseLong(sel.substring(7));   // no leading zeros
        String sub = m.group(2) == null ? "" : m.group(2).substring(1);
        while (sub.endsWith("/")) sub = sub.substring(0, sub.length() - 1);
        return new Ref(path, sel, sub);
    }

    /** The selector of a game version as the tools number it: 0 is the base game, else its update */
    public static String versionSelector(long version) { return version == 0 ? "base" : "update/" + version; }

    /** &lt;file&gt;.nup:&lt;selector&gt;[/&lt;sub&gt;] */
    public static String spec(File nup, String selector, String sub) {
        return nup.getAbsolutePath() + ":" + selector + (sub == null || sub.isEmpty() ? "" : "/" + sub);
    }

    // ---- Opening ----

    private static final Map<String, Nup> cache = new LinkedHashMap<>(16, 0.75f, true);   // least recently used first: an NSP's companions are opened beside it

    /** The .nup checked (superblock, TOC SHA-256); cached by path (or picked document), size and time, so a card's checks do not hash the TOC again */
    public static Nup open(File f) throws IOException {
        Nup n;
        String key;
        try (Source src = source(f)) {
            key = f.getAbsolutePath() + "|" + src.key;
            synchronized (cache) {
                n = cache.get(key);
                if (n != null) return n;
            }
            n = read(f, src, true);
        }
        synchronized (cache) {
            cache.put(key, n);
            while (cache.size() > 8) cache.remove(cache.keySet().iterator().next());
        }
        return n;
    }

    /** Only the superblock and the package records, TOC not hashed: quick, for the UI's "is it a dump" (never for what is read from it) */
    public static Nup peek(File f) throws IOException {
        if (f.getName().endsWith(EXT_NSP)) return open(f);   // an NSP's TOC is made from it: kept, as open keeps it
        try (Source src = source(f)) {
            synchronized (cache) {
                Nup known = cache.get(f.getAbsolutePath() + "|" + src.key);
                if (known != null) return known;
            }
            return read(f, src, false);
        }
    }

    private static Nup read(File f, Source r, boolean verify) throws IOException { return read(f, r, verify, false); }

    private static Nup read(File f, Source r, boolean verify, boolean index) throws IOException {
        {
            long len = r.size;
            boolean nsp = f.getName().endsWith(EXT_NSP);
            if (len < 0x80) throw nsp ? new Nsp.Refused(Nsp.NOT_NSP, f.getName() + " is too short for an NSP") : new IOException(f.getName() + " is too short for a .nup");
            byte[] sb = new byte[0x80];
            r.read(0, sb, 0, sb.length);
            if (sb[0] == 'P' && sb[1] == 'F' && sb[2] == 'S' && sb[3] == '0') {   // a plaintext NSP (Nsp): its TOC is made from it and kept in memory
                Nsp.Built bt = Nsp.build(r, f.getName());
                Nup n = new Nup(f, r.key, len, 0, bt.toc.length, 0, bt.dirs, bt.files, bt.poolOff, bt.poolSize, bt.packages);
                n.synth = bt.toc;
                for (int i = 0; i < bt.packages.size(); i++) bt.packages.get(i).meta = bt.metadata.get(i);
                n.classifyBases(true);
                return n;
            }
            if (sb[0] != 'N' || sb[1] != 'U' || sb[2] != 'P')
                throw nsp ? new Nsp.Refused(Nsp.NOT_NSP, f.getName() + " is not an NSP (no PFS0 header)") : new Nsp.Refused(Nsp.CUT_OFF, f.getName() + " is not a .nup (no NUP magic)");
            if (sb[3] != 1) throw new IOException(f.getName() + " is .nup format " + (sb[3] & 0xff) + "; this app reads format 1");
            int headerSize = u16(sb, 4);
            long tocOff = u64(sb, 8), tocSize = u64(sb, 0x10), blob = u64(sb, 0x38), size = u64(sb, 0x40);
            long pkgCount = u32(sb, 0x48), flags = u32(sb, 0x4C);
            if (headerSize < 0x80) throw new IOException(f.getName() + ": header size " + headerSize);
            // The TOC may stand anywhere after the header (packers leave a gap before it, or write it last), as long as no file's bytes lie in it (node)
            if (tocOff < headerSize || tocSize < 0x30 || tocSize > size - tocOff || (blob & 15) != 0 || blob < headerSize) throw new IOException(f.getName() + ": the TOC and blob offsets do not fit");
            long stored = len, metaAt = tocOff + tocSize;   // an index holds the meta blocks right after its table, not where the .nup had them
            if (index) len = size;
            if (size != len) throw new IOException(f.getName() + " is " + len + " bytes, its header says " + size + ": it is incomplete (still being copied?) or damaged");
            if (flags != 0) throw new IOException(f.getName() + " has flags " + flags + " this app does not know");
            if (pkgCount < 1 || pkgCount > 65536) throw new IOException(f.getName() + " has " + pkgCount + " packages");
            if (0x30 + 0x40 * pkgCount > tocSize) throw new IOException(f.getName() + ": the package records do not fit in the TOC");
            byte[] head = new byte[(int) (0x30 + 0x40 * pkgCount)];
            r.read(tocOff, head, 0, head.length);
            if (verify) {
                MessageDigest h = sha256();
                h.update(head);
                byte[] buf = new byte[1 << 16];
                long at = tocOff + head.length, left = tocSize - head.length;
                while (left > 0) {
                    int n = (int) Math.min(buf.length, left);
                    try { r.read(at, buf, 0, n); } catch (EOFException e) { throw new IOException(f.getName() + ": the TOC ends early"); }
                    h.update(buf, 0, n);
                    at += n;
                    left -= n;
                }
                if (!Arrays.equals(h.digest(), Arrays.copyOfRange(sb, 0x18, 0x38)))
                    throw new IOException(f.getName() + ": its table of contents does not match its SHA-256: the file is damaged");
            }
            if (head[0] != 'T' || head[1] != 'O' || head[2] != 'C' || head[3] != 1) throw new IOException(f.getName() + ": no TOC magic");
            if (u32(head, 4) != pkgCount) throw new IOException(f.getName() + ": the TOC and the header count different packages");
            long dirs = u64(head, 8), files = u64(head, 0x10), poolOff = u64(head, 0x18), poolSize = u64(head, 0x20);
            long kidsEnd = 0x30 + 0x40 * pkgCount + 0x18 * dirs + 0x50 * files;
            if (dirs > tocSize / 0x18 || files > tocSize / 0x50 || kidsEnd > tocSize || poolOff < kidsEnd || poolOff + poolSize > tocSize)
                throw new IOException(f.getName() + ": the TOC's tables do not fit in it");
            List<Pkg> pk = new ArrayList<>();
            for (int i = 0; i < pkgCount; i++) {
                int o = 0x30 + 0x40 * i;
                int kind = head[o + 0x18] & 0xff;
                if (kind >= 5) throw new IOException(f.getName() + ": package " + i + " is of kind " + kind + ", which this app does not know");
                Pkg p = new Pkg(i, u64(head, o), u32(head, o + 8), u32(head, o + 0xC), u32(head, o + 0x10), u32(head, o + 0x14), kind, head[o + 0x19] & 0xff);
                for (long d : new long[] {p.rootDir, p.exefsDir, p.romfsDir})
                    if (d != NONE && d >= dirs) throw new IOException(f.getName() + ": package " + i + " names a directory past the table");
                if (p.rootDir == NONE) throw new IOException(f.getName() + ": package " + i + " has no root");
                long mo = u64(head, o + 0x20), ms = u32(head, o + 0x28);
                boolean fits = mo != 0 && ms != 0 && ms <= META_MAX && mo + ms <= len;
                if (index) { mo = metaAt; metaAt += ms; fits &= metaAt <= stored; }
                if (fits) { p.metaOffset = mo; p.metaSize = ms; }   // a block that doesn't fit is just ignored, it's only used for display
                pk.add(p);
            }
            Nup n = new Nup(f, r.key, len, tocOff, tocSize, blob, dirs, files, poolOff, poolSize, pk);
            if (verify) n.dataBeside();
            n.classifyBases(verify);
            return n;
        }
    }

    /**
     * Names the programs of an application that has more than one (a collection's games, a Switch 2 Edition beside the Switch game). Each is a base package on disk; the
     * package's title may be the application's for all of them, so each program is identified from its own code: its ID is the application's with the program's index in
     * the low byte. Program 0 stays base (or it is only in an update), program n becomes program/&lt;n&gt;.
     */
    private void classifyBases(boolean verify) throws IOException {
        List<Pkg> bases = of(BASE);
        if (bases.isEmpty() || bases.size() == 1 && (bases.get(0).titleId & 0xff) == 0) return;
        long app = 0;
        for (Pkg p : of(UPDATE)) {
            long id = verify ? codeId(p) : p.titleId & ~0x800L;
            if (id != 0 && (id & 0xfff) == 0) app = id;
        }
        if (bases.size() == 1 && app == 0) return;   // program n with no program 0: a dump of that program alone, which stays base
        Map<Pkg, Long> ids = new LinkedHashMap<>();
        for (Pkg p : bases) ids.put(p, verify ? baseId(p) : p.titleId);
        for (long id : ids.values()) if ((id & 0xfff) == 0) app = id;
        Set<Long> seen = new HashSet<>();
        for (long id : ids.values()) {
            boolean twice = !seen.add(id);
            if (!twice && (id == app || isProgramOf(id, app))) continue;
            if (!verify) return;   // a cold peek reads only records. Leave ambiguous labels for open().
            String hex = String.format(Locale.ROOT, "%016X", id);
            throw new IOException(twice ? bases.size() + " base packages, two with the same program ID " + hex + "."
                    : "The base packages have unrelated program IDs: " + hex + (app == 0 ? "" : String.format(Locale.ROOT, " and %016X", app)) + ".");
        }
        for (Map.Entry<Pkg, Long> e : ids.entrySet()) {
            e.getKey().titleId = e.getValue();
            if (e.getValue() != app) e.getKey().kind = PROGRAM;
        }
        if (!verify) return;
        for (Pkg p : of(UPDATE))
            if (p.titleId != app && p.titleId != (app | 0x800))
                throw new IOException("Update " + p.titleIdHex() + " does not belong to the application " + String.format(Locale.ROOT, "%016X", app) + ".");
        for (Pkg p : bases) if (p.kind == PROGRAM && p.romfsDir == NONE) throw new IOException("Program " + p.titleIdHex() + " has no matching RomFS.");
    }

    /**
     * A record may name only its package's code and leave out its data (RomFS), in a base, an update or another program alike. The data is then the romfs/ beside
     * exactly the exefs/ the record names: in the package's root, or in its program/&lt;n&gt;/
     */
    private void dataBeside() throws IOException {
        for (Pkg p : packages) {
            if (p.kind != BASE && p.kind != UPDATE || p.romfsDir != NONE || p.exefsDir == NONE) continue;
            List<Node> roots = new ArrayList<>(List.of(dir(p.rootDir)));
            Node programs = lookup(p, "program");
            if (programs != null) roots.addAll(children(programs));
            for (Node root : roots) {
                Node exe = null, rom = null;
                for (Node c : children(root)) if (c.dir && c.name.equals("exefs")) exe = c; else if (c.dir && c.name.equals("romfs")) rom = c;
                if (exe == null || rom == null || exe.index != p.exefsDir) continue;
                p.romfsDir = rom.index;
                p.found = true;
                break;
            }
        }
    }

    /** Whether id is program n &gt; 0 of the application app: the same title with n in the low byte, on the application's platform or the Switch 2 (04) beside a Switch game (01) */
    static boolean isProgramOf(long id, long app) {
        long platform = id >>> 56, own = app >>> 56;
        return app != 0 && (app & 0xfff) == 0 && (id & 0xff) != 0 && (id & Frontend.TITLE_NUMBER & ~0xffL) == (app & Frontend.TITLE_NUMBER)
                && (platform == own || platform == 4 && own == 1);
    }

    /** A base package's program ID from its main.npdm, checked against its record */
    private long baseId(Pkg p) throws IOException {
        String where = "Base package " + (p.index + 1) + " (" + p.titleIdHex() + ")";
        Node meta = lookup(p, "exefs/main.npdm"), main = lookup(p, "exefs/main");
        if (meta == null || meta.dir || meta.size <= 0 || meta.size > (4L << 20) || meta.extentSize <= 0 || meta.extentSize > (4L << 20))
            throw new IOException(where + " has no usable exefs/main.npdm.");
        if (main == null || main.dir || main.size <= 0) throw new IOException(where + " has no usable exefs/main.");
        String id = Npdm.checkedProgramId(read(meta, -1), where + " exefs/main.npdm");
        long program = Long.parseUnsignedLong(id, 16);
        if (p.titleId != 0 && ((p.titleId ^ program) & Frontend.TITLE_NUMBER & ~0xffL) != 0)
            throw new IOException(where + " belongs to a different title than program ID " + id + ".");
        return program;
    }

    /** The program ID in a package's main.npdm, 0 when it has none */
    private long codeId(Pkg p) throws IOException {
        Node meta = p.exefsDir == NONE ? null : lookup(p, "exefs/main.npdm");
        if (meta == null || meta.dir || meta.size <= 0 || meta.size > (4L << 20)) return 0;
        return Long.parseUnsignedLong(Npdm.programId(read(meta, -1), file.getName() + ":" + p.selector() + "/exefs/main.npdm"), 16);
    }

    // ---- NSPs beside an NSP ----

    /**
     * The other NSPs in an NSP game's folder that are of the same game (NSP Box writes each version of a game and each DLC as an NSP of its own), found by what they
     * hold, whatever they are called: a game snapshot with the same program ID, a DLC whose title ID is the game's plus 0x1000 plus an index of 1 to 2000. Sorted by
     * path. Empty for a .nup (it holds its own updates and add-ons), for an NSP that is a DLC itself, and for one that cannot be read; a sibling that cannot be read is
     * left out
     */
    /** Where Import puts what it makes (set once per process by NxApp): the update or DLC of a game that lies elsewhere is found there too */
    public static volatile File imports;

    public static List<Nup> companions(File game) {
        List<Nup> out = new ArrayList<>();
        if (game == null || extOf(game.getName()) == null) return out;   // a game finds the NUP files and NSPs beside it (an update, DLC)
        File parent = game.getAbsoluteFile().getParentFile();
        List<File> l = new ArrayList<>();
        for (File dir : new File[] {parent, imports == null || imports.equals(parent) ? null : imports}) {
            File[] here = dir == null ? null : dir.listFiles(f -> f.isFile() && extOf(f.getName()) != null && !f.getName().startsWith("."));
            if (here == null) continue;
            Arrays.sort(here);
            l.addAll(Arrays.asList(here));
        }
        if (l.isEmpty()) return out;
        long app;
        boolean full;   // the game has a base package: the updates of a .nup beside it are versions of it (else they are games of their own)
        try {
            Nup me = open(game);
            if (me.base() == null && me.newest() == null) return out;
            full = me.base() != null;
            app = Long.parseUnsignedLong(me.programId(), 16);
        } catch (IOException | RuntimeException e) {
            return out;
        }
        for (File f : l) {
            if (f.getAbsoluteFile().equals(game.getAbsoluteFile())) continue;
            try {
                Nup n = peek(f);   // the package records only: a .nup beside the game that is not of it is not hashed
                boolean nupFile = f.getName().endsWith(EXT);
                if (nupFile && n.base() != null) continue;   // a .nup with a base package is a game of its own, not a part of this one
                boolean mine = false;
                for (Pkg p : n.packages) {
                    long idx = p.titleId - app - 0x1000;
                    if (p.kind == ADDON && idx > 0 && idx <= 2000) mine = true;
                    else if ((p.kind == BASE || p.kind == UPDATE) && p.titleId == app && (full || !nupFile)) mine = true;
                }
                if (mine) out.add(open(f));
            } catch (IOException | RuntimeException e) {
                // not a NUP file of this game
            }
        }
        return out;
    }

    /** The file that holds a package of a game: the game's own, else the companion NSP that has it (null selector: the game's own) */
    public static File holder(File game, String selector) {
        if (selector == null || selector.startsWith("program/") || extOf(game.getName()) == null) return game;
        try {
            if (open(game).find(selector) != null) return game;
        } catch (IOException e) {
            return game;
        }
        for (Nup n : companions(game)) if (n.find(selector) != null) return n.file;
        return game;
    }

    // ---- Packages ----

    public Pkg base() {
        for (Pkg p : packages) if (p.kind == BASE) return p;
        return null;
    }

    /** The Switch 2 Edition beside a Switch game (program 1 on the Switch 2's platform), null when the file has none */
    public Pkg edition() {
        Pkg p = find("program/1");
        return p != null && p.titleId >>> 56 == 4 && (base() == null || base().titleId >>> 56 == 1) ? p : null;
    }

    public List<Pkg> of(int kind) {
        List<Pkg> out = new ArrayList<>();
        for (Pkg p : packages) if (p.kind == kind) out.add(p);
        return out;
    }

    /** The package a selector names, null when none (NUP.md: an error for the caller to say) */
    public Pkg find(String selector) {
        for (Pkg p : packages) if (selector.equals(p.selector())) return p;
        return null;
    }

    /** No selector: the highest-version update, else the base */
    public Pkg newest() {
        Pkg best = null;
        for (Pkg p : packages) if (p.kind == UPDATE && (best == null || p.version > best.version)) best = p;
        return best != null ? best : base();
    }

    /** The package a name's selector picks (null selector: newest) */
    public Pkg resolve(String selector) { return selector == null ? newest() : find(selector); }

    /**
     * The game's program ID (16 upper-case hex digits): the base package's main.npdm (its ACI0, as for a folder), else the base's record, else the first
     * update's (an update-only .nup). The NPDM is what the folder path reads; the record is the dump tool's verbatim ID
     */
    public String programId() throws IOException {
        Pkg p = base();
        if (p == null) p = newest();
        if (p == null) throw new IOException(file.getName() + " has neither a base package nor an update");
        Node npdm = lookup(p, "exefs/main.npdm");
        if (npdm != null && npdm.size > (4L << 20)) throw new IOException("main.npdm exceeds the maximum metadata size");
        if (npdm != null && !npdm.dir) return Npdm.programId(read(npdm, -1), file.getName() + ":" + p.selector() + "/exefs/main.npdm");
        return p.titleIdHex();
    }

    // ---- The tree ----

    private Node node(Source r, long id) throws IOException {
        if (id < dirCount) {
            byte[] b = toc(r, offDir + 0x18 * id, 0x18);
            return new Node(true, id, name(r, u32(b, 0), u32(b, 4)), 0, 0, 0, 0, null, u32(b, 8), u32(b, 12));
        }
        long fi = id - dirCount;
        if (fi >= fileCount) throw new IOException(file.getName() + ": node " + id + " past the tables");
        byte[] b = toc(r, offFile + 0x50 * fi, 0x50);
        long size = u64(b, 8), eo = u64(b, 0x10), es = u64(b, 0x18);
        int codec = b[0x40] & 0xff;
        if (codec > 2) throw new IOException(file.getName() + ": a file of codec " + codec + ", which this app does not read");
        if (b[0x41] != 0) throw new IOException(file.getName() + ": unknown codec flags. Make a raw or Zstandard .nup and retry");
        if (size < 0 || es < 0 || (size == 0 ? es != 0 || codec != 0 : es == 0) ||
                (es > 0 && (eo < blobOffset || eo > fileSize || es > fileSize - eo || (synth == null && eo < tocOffset + tocSize && tocOffset < eo + es) || (codec == 2 && (eo & 15) != 0))))
            throw new IOException(file.getName() + ": invalid file extent");
        Node f = new Node(false, fi, name(r, u32(b, 0), u32(b, 4)), size, eo, es, codec, Arrays.copyOfRange(b, 0x20, 0x40), 0, 0);
        if (codec == 2) lz4b(r, f, 0, null);
        return f;
    }

    private String name(Source r, long off, long len) throws IOException {
        if (off + len > poolSize || len > 4096) throw new IOException(file.getName() + ": a name outside the string pool");
        return new String(toc(r, poolOff + off, (int) len), StandardCharsets.UTF_8);
    }

    private byte[] toc(Source r, long off, int n) throws IOException {
        if (off + n > tocSize) throw new IOException(file.getName() + ": a TOC read past its end");
        if (synth != null) return Arrays.copyOfRange(synth, (int) off, (int) off + n);
        byte[] b = new byte[n];
        r.read(tocOffset + off, b, 0, n);
        return b;
    }

    /** Inspect just the selected RomFS, without decoding assets or building a second tree of names.
     * A negative result means no assessment. Bound scratch memory even for a malformed or very large table. */
    public synchronized long largestCompressedRomfs(Pkg p) throws IOException {
        if (p == null || p.romfsDir == NONE || synth != null) return -1;
        if (p.compressedMax >= 0) return p.compressedMax;
        long links = poolOff - offKids;
        if (links < 0 || links > (8L << 20) || dirCount > 262144 || fileCount > 8388608) return -1;
        try (Source r = source(file)) {
            if (!identity.equals(r.key)) return -1;
            byte[] dirs = toc(r, offDir, (int) (offFile - offDir));
            byte[] children = toc(r, offKids, (int) links);
            BitSet visited = new BitSet();
            BitSet files = new BitSet();
            int[] todo = new int[(int) dirCount];
            int count = 1;
            long remaining = links / 4;
            todo[0] = (int) p.romfsDir;
            visited.set(todo[0]);
            for (int i = 0; i < count; i++) {
                int at = todo[i] * 0x18;
                long first = u32(dirs, at + 8), end = first + u32(dirs, at + 12);
                remaining -= end - first;
                if (end > links / 4 || remaining < 0) return -1;
                for (int k = (int) first; k < end; k++) {
                    long child = u32(children, 4 * k);
                    if (child >= dirCount + fileCount) return -1;
                    if (child >= dirCount) files.set((int) (child - dirCount));
                    else {
                        int d = (int) child;
                        if (visited.get(d)) return -1;
                        visited.set(d);
                        todo[count++] = d;
                    }
                }
            }
            if (files.isEmpty()) return -1;
            long largest = 0;
            // Read file records in batches. A picked archive may live behind a document provider.
            byte[] page = new byte[0x50 * 512];
            int first = -512;
            for (int i = files.nextSetBit(0); i >= 0; i = files.nextSetBit(i + 1)) {
                if (i >= first + 512) {
                    first = i;
                    r.read(tocOffset + offFile + 0x50L * i, page, 0, (int) Math.min(512, fileCount - i) * 0x50);
                }
                int at = (i - first) * 0x50;
                int codec = page[at + 0x40] & 0xff;
                long size = u64(page, at + 8);
                if (codec > 1 || size < 0) return -1;
                if (codec == 1) largest = Math.max(largest, size);
            }
            return p.compressedMax = largest;
        }
    }

    /** A directory's entries */
    public List<Node> children(Node dir) throws IOException {
        List<Node> out = new ArrayList<>();
        if (!dir.dir) return out;
        try (Source r = source(file)) {
            long kids = (offKids + 4 * (dir.firstChild + dir.childCount));
            if (kids > poolOff) throw new IOException(file.getName() + ": a directory's children past the table");
            byte[] ids = toc(r, offKids + 4 * dir.firstChild, (int) (4 * dir.childCount));
            for (int i = 0; i < dir.childCount; i++) out.add(node(r, u32(ids, 4 * i)));
        }
        return out;
    }

    /** A directory by its index (a package's root, exefs or romfs) */
    public Node dir(long index) throws IOException {
        if (index == NONE) return null;
        try (Source r = source(file)) {
            return node(r, index);
        }
    }

    /** The node at a path inside a package ("exefs/main", "romfs"), null when there is none. exefs and romfs go through the package record (SPEC §3.1.3) */
    public Node lookup(Pkg p, String path) throws IOException {
        String[] parts = path.isEmpty() ? new String[0] : path.split("/");
        Node at;
        int i = 0;
        if (parts.length > 0 && parts[0].equals("exefs")) { at = dir(p.exefsDir); i = 1; }
        else if (parts.length > 0 && parts[0].equals("romfs")) { at = dir(p.romfsDir); i = 1; }
        else at = dir(p.rootDir);
        for (; at != null && i < parts.length; i++) {
            if (parts[i].isEmpty()) continue;
            Node next = null;
            for (Node c : children(at)) if (c.name.equals(parts[i])) { next = c; break; }
            at = next;
        }
        return at;
    }

    /** A raw LZ4 block. Enforce standard block endings for LZ4B as in the packer, retaining NcaSections' existing checks. */
    static byte[] lz4(byte[] src, int size, boolean strict) throws IOException {
        byte[] out = new byte[size];
        int p = 0, q = 0;
        while (p < src.length) {
            int token = src[p++] & 255;
            for (int part = 0; part < 2; part++) {
                int distance = 0, len = part == 0 ? token >>> 4 : token & 15;
                if (part == 1) {
                    need(p + 2 <= src.length, "Truncated LZ4 match");
                    distance = u16(src, p);
                    p += 2;
                    need(distance > 0 && distance <= q, "Invalid LZ4 match offset");
                    need(!strict || size - q >= 12, "Invalid LZ4 final match");
                }
                if (len == 15) {
                    int extra;
                    do {
                        need(p < src.length && len <= size, "Invalid LZ4 length");
                        extra = src[p++] & 255;
                        len += extra;
                    } while (extra == 255);
                }
                if (part == 0) {
                    range(p, len, src.length, "LZ4 literals");
                    range(q, len, size, "LZ4 output");
                    System.arraycopy(src, p, out, q, len);
                    p += len;
                    q += len;
                    if (p == src.length) {
                        need(q == size, "LZ4 output size mismatch");
                        need(!strict || len >= 5 || len == q, "Invalid LZ4 final literals");
                        return out;
                    }
                } else {
                    len += 4;
                    range(q, len, size, "LZ4 match");
                    for (int k = 0; k < len; k++, q++) out[q] = out[q - distance];
                }
            }
        }
        throw new IOException("Truncated LZ4 block");
    }

    /** Codec 2 is reserved. Accept only the LZ4B extension. Check the entire index in pages, including for a prefix read.
     * Equal lengths denote a stored block, shorter ones a raw LZ4 block. Never allocate the whole compressed extent. */
    private static void lz4b(Source r, Node f, long take, Zstd.Sink sink) throws IOException {
        byte[] head = new byte[(int) Math.min(f.extentSize, 24)];
        r.read(f.extentOffset, head, 0, head.length);
        need(head.length >= 4 && u32(head, 0) == 0x42345a4c, f.name + " has unsupported codec 2 data. Make a raw or Zstandard .nup and retry");
        String bad = f.name + " has a damaged LZ4B index. Copy the .nup again or remake it and retry";
        need(head.length == 24, bad);
        long shift = u32(head, 4), count = u32(head, 8), begin = u64(head, 16);
        need(shift >= 12 && shift <= 16 && count == ((f.size - 1) >> shift) + 1 && u32(head, 12) == 0, bad);
        need(begin == 16 + 8 * (count + 1) && begin + count <= f.extentSize && f.extentSize <= begin + f.size, bad);
        long block = 1L << shift;
        byte[] page = new byte[(int) Math.min(65536, count * 8)];
        for (long i = 0; i < count; ) {
            int bytes = (int) Math.min(page.length, (count - i) * 8);
            r.read(f.extentOffset + 24 + 8 * i, page, 0, bytes);
            for (int p = 0; p < bytes; p += 8, i++) {
                long end = u64(page, p), logical = i * block;
                int size = (int) Math.min(block, f.size - logical);
                need(end > begin && end <= f.extentSize && end - begin <= size, bad);
                if (logical < take) {
                    byte[] data = new byte[(int) (end - begin)];
                    r.read(f.extentOffset + begin, data, 0, data.length);
                    if (data.length < size) data = lz4(data, size, true);
                    sink.accept(data, 0, (int) Math.min(size, take - logical));
                }
                begin = end;
            }
        }
        need(begin == f.extentSize, bad);
    }

    /** A file's bytes: max &lt; 0 all of them (checked against its SHA-256), else at least its first max bytes (fewer when it is shorter) */
    public byte[] read(Node f, long max) throws IOException {
        if (f.dir) throw new IOException(f.name + " is a directory");
        if (f.size == 0) return new byte[0];
        long want = max < 0 ? f.size : Math.min(f.size, max);
        if (want > Zstd.MAX_BUFFER)
            throw new IOException(f.name + " is too large to read into memory");
        byte[] out;
        try (Source r = source(file)) {
            if (f.codec == 0) {
                if (f.extentSize != f.size) throw new IOException(f.name + ": a raw extent of another size than the file");
                out = new byte[(int) want];
                r.read(f.extentOffset, out, 0, out.length);
                if (max >= 0) return out;
            } else if (f.codec == 2) {
                out = new byte[(int) want];
                lz4b(r, f, want, ByteBuffer.wrap(out)::put);
                if (max >= 0) return out;
            } else {
                out = Zstd.decode(extent(r, f), f.extentSize, f.size, max);
                if (max >= 0) return out;
            }
        } catch (IOException e) {
            throw new IOException(file.getName() + ": " + f.name + ": " + e.getMessage(), e);
        }
        if (synth == null && !Arrays.equals(sha256().digest(out), f.sha256)) throw new IOException(file.getName() + ": " + f.name + " does not match its SHA-256: the file is damaged");
        return out;
    }

    private static Zstd.Input extent(Source r, Node f) {
        return (at, b, off, count) -> r.read(f.extentOffset + at, b, off, count);
    }

    /** Hash and check a file in pieces. For zstd only one compressed block and the decoding window need to fit in memory. */
    public void hashTo(Node f, MessageDigest h) throws IOException {
        if (f.dir) throw new IOException(f.name + " is a directory");
        if (f.size == 0) return;
        MessageDigest own = sha256();
        Zstd.Sink sink = (b, off, len) -> { own.update(b, off, len); h.update(b, off, len); };
        try (Source r = source(file)) {
            if (f.codec == 0) {
                if (f.extentSize != f.size) throw new IOException(f.name + ": a raw extent of another size than the file");
                byte[] buf = new byte[1 << 20];
                for (long at = 0; at < f.size; at += buf.length) {
                    int k = (int) Math.min(buf.length, f.size - at);
                    r.read(f.extentOffset + at, buf, 0, k);
                    sink.accept(buf, 0, k);
                }
            } else if (f.codec == 2) {
                lz4b(r, f, f.size, sink);
            } else {
                Zstd.decodeTo(extent(r, f), f.extentSize, f.size, sink);
            }
        } catch (IOException e) {
            throw new IOException(file.getName() + ": " + f.name + ": " + e.getMessage(), e);
        }
        if (synth == null && !Arrays.equals(own.digest(), f.sha256)) throw new IOException(file.getName() + ": " + f.name + " does not match its SHA-256: the file is damaged");
    }

    // ---- Little-endian fields ----

    // ---- The meta block (SPEC section 5): the icon, version and publisher the game cards show ----

    static final int META_MAX = 8 << 20;
    /** The parts of a meta block the cards use. The icon is the image file's bytes (a JPEG or PNG, 256x256 like on the console). Anything missing is null */
    public static final class Meta {
        byte[] icon;
        public String version, title, publisher, languages, sizes;
        /** The app's own record, not in the spec (other readers skip it): the game's language codes (Nacp.languages), which a package otherwise does not say */
        static final int LANGUAGES = 0x4C41;

        /**
         * Reads a meta block: a list of records, each a type, a size and the data. In the spec the icon is type 3, the version 4, the title 5 and the publisher 6.
         * Since 2026-11-04 the nup packer writes every type one too low (a55uka/nup 1d904e10 made its constants an enum starting at 0). The spec has no type 0,
         * so if a file has a type 0 record anywhere, we read it with the shifted numbers. Types we don't know are skipped.
         */
        public static Meta parse(byte[] b) { return parse(b, shifted(b)); }

        /** True if the block has a type 0 record, which means it was written by the packer version with the shifted numbers */
        static boolean shifted(byte[] b) {
            if (b == null) return false;
            for (int o = 0; o + 8 <= b.length; ) {
                long n = u32(b, o + 4);
                if (n > b.length - o - 8) break;
                if (u16(b, o) == 0) return true;
                o += 8 + (int) n;
            }
            return false;
        }

        public static Meta parse(byte[] b, boolean shifted) {
            int shift = shifted ? 1 : 0;
            Meta m = new Meta();
            String control = null;
            for (int o = 0; o + 8 <= b.length; ) {
                int t = u16(b, o) + shift; long n = u32(b, o + 4);
                if (n > b.length - o - 8) break;
                int at = o + 8, len = (int) n;
                switch (t) {
                    case 2:
                        if (len >= 0x3070) control = Nacp.text(b, at + 0x3060, 0x10);
                        m.sizes = Nacp.sizesEnv(Arrays.copyOfRange(b, at, at + len)); break;   // the whole control data (NACP), which may be all that says the version
                    case 3: if (Nacp.isImage(b, at, len)) m.icon = Arrays.copyOfRange(b, at, at + len); break;   // the spec asks to check the image's first bytes rather than trust the type
                    case 4: m.version = Nacp.text(b, at, len); break;
                    case 5: m.title = Nacp.text(b, at, len); break;
                    case 6: m.publisher = Nacp.text(b, at, len); break;
                    case LANGUAGES: m.languages = Nacp.text(b, at, len); break;
                    default: break;
                }
                o = at + len;
            }
            if (m.version == null) m.version = control;
            return m;
        }
    }

    /** The raw bytes of a package's meta block, or null if it has none */
    public byte[] metaBlock(Pkg p) throws IOException {
        if (p.meta != null || p.metaSize == 0) return p.meta;
        byte[] b = new byte[(int) p.metaSize];
        try (Source r = source(file)) { r.read(p.metaOffset, b, 0, b.length); }
        return b;
    }

    /**
     * The game's details as the cards show them: the newest update's, as on the console, and what it lacks from the base package (or the first package if
     * there's no base). Not the version: the base's is not the update's, so an update that does not say has none.
     */
    Meta gameMeta() throws IOException {
        Pkg app = null, upd = null;
        for (Pkg p : packages) {
            if (p.kind == BASE && app == null) app = p;
            if (p.kind == UPDATE && (upd == null || p.version > upd.version)) upd = p;
        }
        if (app == null && !packages.isEmpty()) app = packages.get(0);
        byte[] ab = app == null ? null : metaBlock(app), ub = upd == null || upd == app ? null : metaBlock(upd);
        boolean shifted = Meta.shifted(ab) || Meta.shifted(ub);   // the shifted numbering applies to the whole file, also to blocks without a type 0 record
        Meta out = new Meta(), a = ab == null ? null : Meta.parse(ab, shifted), u = ub == null ? null : Meta.parse(ub, shifted);
        for (Meta m : new Meta[] {u, a}) {
            if (m == null) continue;
            if (out.icon == null) out.icon = m.icon;
            if (out.title == null) out.title = m.title;
            if (out.publisher == null) out.publisher = m.publisher;
            if (m == u || upd == null || upd == app) out.version = m.version;
            if (out.languages == null) out.languages = m.languages;
        }
        if (lacksEdition(out.title)) out.title = plain(out.title);
        return out;
    }

    private static final java.util.regex.Pattern SUFFIX = java.util.regex.Pattern.compile("\\s*[-\u2013\u2014:]?\\s*(Nintendo )?Switch\\s*2 Edition\\s*$", java.util.regex.Pattern.CASE_INSENSITIVE);

    /** A game's name without the edition's words */
    public static String plain(String name) {
        String s = name == null ? null : SUFFIX.matcher(name).replaceFirst("");
        return s == null || s.isEmpty() ? name : s;
    }

    /** Whether a name promises a Switch 2 Edition that the file does not hold: its only program is the Switch game's */
    private boolean lacksEdition(String title) {
        return title != null && base() != null && base().titleId >>> 56 == 1 && edition() == null && !plain(title).equals(title);
    }

    /** Whether the file calls itself a Switch 2 Edition, in its own details or its name, and holds only the Switch version */
    public boolean lacksEdition() {
        String name = file.getName().replaceAll("(\\s*\\[[^\\]]*\\])*\\.[^.]*$", "");
        if (lacksEdition(name)) return true;
        for (Pkg p : packages) {
            if (p.kind == ADDON) continue;
            try { byte[] b = metaBlock(p); if (b != null && lacksEdition(Meta.parse(b, Meta.shifted(b)).title)) return true; }
            catch (IOException e) { /* no name */ }
        }
        return false;
    }

    /** gameMeta of a game with the updates beside it ({@link #companions}), the newest first */
    public static Nacp.Control details(File game) throws IOException {
        List<Nup> all = new ArrayList<>();
        all.add(described(game, false));
        for (Nup n : companions(game)) if (n.newest() != null) all.add(n);   // not a DLC, whose name is its own
        all.sort((x, y) -> Long.compare(version(y), version(x)));
        Nacp.Control out = null;
        for (Nup n : all) {
            Meta m;
            try { m = n.gameMeta(); }
            catch (IOException e) { continue; }   // a damaged one leaves the others' details
            Nacp.Control c = new Nacp.Control(m.title, m.publisher, n == all.get(0) ? m.version : null, m.icon, m.languages);   // an older file's version is not the game's
            out = out == null ? c : out.or(c);
        }
        return out;
    }

    /** The version a package calls itself (1.2.1), null when it does not say: never another package's, whose version is not this one's */
    public static String displayVersion(File game, String selector) throws IOException {
        Meta m = metaOf(game, selector);
        return m == null ? null : m.version;
    }

    /** What the package a selector names says of itself, null when it has no meta block */
    public static Meta metaOf(File game, String selector) throws IOException {
        Nup n = described(holder(game, selector), true);
        Pkg p = n.find(selector);
        byte[] b = p == null ? null : n.metaBlock(p);
        if (b == null) return null;
        boolean shifted = Meta.shifted(b);
        for (Pkg o : new Pkg[] {n.base(), n.newest()}) if (o != null && !shifted) shifted = Meta.shifted(n.metaBlock(o));   // the numbering is the whole file's (gameMeta)
        return Meta.parse(b, shifted);
    }

    /** The main.npdm of the package a selector names, null when it has none */
    public static byte[] npdm(File game, String selector) throws IOException {
        Nup n = open(holder(game, selector));
        Pkg p = n.find(selector);
        Node f = p == null ? null : n.lookup(p, "exefs/main.npdm");
        return f == null || f.dir || f.size > (4L << 20) ? null : n.read(f, -1);
    }

    /** The newest version a converted game's recovery index names (0 the base), -1 when it has none */
    public static long recordedVersion(File game) {
        File index = records(game);
        if (index == null) return -1;
        try (Source s = source(index)) { return version(read(index, s, false, true)); }
        catch (IOException e) { return -1; }
    }

    private static long version(Nup n) { Pkg p = n.newest(); return p == null || p.kind == BASE ? 0 : p.version; }

    /** What changes when details may: the game's file, or a package file added, replaced or removed beside it */
    public static String detailsKey(File game) throws IOException {
        StringBuilder key = new StringBuilder();
        try (Source s = source(game)) {
            key.append(s.key);
        } catch (IOException e) {
            File index = records(game);
            if (index == null) throw e;
            try (Source s = source(index)) { key.append(s.key); }
        }
        File parent = game.getAbsoluteFile().getParentFile();
        File[] l = parent == null ? null : parent.listFiles(f -> extOf(f.getName()) != null);
        if (l == null) return key.toString();
        Arrays.sort(l);
        for (File f : l) key.append('|').append(f.getName()).append(':').append(f.length()).append(':').append(f.lastModified());
        return key.toString();
    }

    public static MessageDigest sha256() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    static int u16(byte[] b, int o) { return (b[o] & 0xff) | (b[o + 1] & 0xff) << 8; }

    public static long u32(byte[] b, int o) { return Zstd.le32(b, o) & 0xffffffffL; }

    public static long u64(byte[] b, int o) { return u32(b, o) | u32(b, o + 4) << 32; }
}
