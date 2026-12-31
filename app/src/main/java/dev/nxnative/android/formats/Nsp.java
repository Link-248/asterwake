package dev.nxnative.android.formats;

import dev.nxnative.android.base.Words;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.function.BooleanSupplier;
import java.util.function.LongConsumer;
import java.util.function.Predicate;

/**
 * A plaintext NSP (NSP Box: a PFS0 of unsigned NCAs; prepare/formats/nsp.py, runtime/files/nsp_toc.h) read where it is. {@link #build} makes the TOC of a NUP file (SPEC section 3)
 * that describes it, every RomFS file a raw extent of the NSP, and Nup goes on with it as with the TOC of a .nup: a package is update/&lt;version&gt; for a game of
 * that version (a base-less update: an NSP is a whole snapshot of one version), base for version 0, addon/&lt;title ID&gt; for a DLC. Only the RomFS of a package is
 * in the tree along with the ExeFS. {@code NspDump} uses the same parsers to convert encrypted NCA3 content into a standalone NUP.
 */
public final class Nsp {
    private Nsp() {}

    /** What to tell the player about a file that is refused, in the app's language where it has one */
    public static String say(String plain) {
        if (CUT_OFF.equals(plain)) return Words.s("err_file_damaged", CUT_OFF);
        if (DLC_ONLY.equals(plain)) return Words.s("dlc_no_game", "This file holds only DLC. Add its game first, then add this file again.");
        if (PATCH.equals(plain)) return Words.s("update_part", "This file holds only a part of an update and cannot be used. Add the complete update instead.");
        return plain;
    }

    /** What {@link #build} makes: the TOC bytes (Nup's layout) and the package records */
    public static final class Built {
        byte[] toc;
        public File baseSource;
        public long externalApplication;
        public final List<Long> applications = new ArrayList<>();
        final List<String> skipped = new ArrayList<>();   // programs n > 0 of the application left out, each with the reason: the game itself still imports
        final List<File> joined = new ArrayList<>();   // files beside the input that are part of the same game and went in with it
        List<Nup.Pkg> packages = new ArrayList<>();
        List<byte[]> metadata = new ArrayList<>();
        long dirs, files, poolOff, poolSize;
        List<Ent> sources = List.of();   // the archive members it is made from
    }

    /** accept counts resumable work, including bytes kept from an earlier run. The other callbacks
     * count only what the current run actually did, in chunks, for the import dialog. */
    public interface Progress extends LongConsumer {
        default void checked(int bytes) {}
        default void unpacked(int bytes) {}
        default void written(int bytes) {}
    }

    static final class Ent { String name; long off, size; byte[] restoredHash; Long requestedBase; Progress progress; }
    private interface DataLevel { NspCrypto.View open() throws IOException; }

    static final class Sec {
        long off, size;
        boolean romfs, absent;
        NspCrypto.View storage;
        DataLevel level;
        void map(NspCrypto crypto) throws IOException {
            if (level == null) return;
            NspCrypto.View data = level.open();
            off = crypto.map(data);
            size = data.size;
            level = null;
        }
    }

    interface Layers {
        NspCrypto.View storage(byte[] h, int fh, NspCrypto.View nca, long start, long span,
                               byte[] key, byte[] iv, NspCrypto.View base) throws IOException;
        NspCrypto.View data(byte[] h, int fh, NspCrypto.View level) throws IOException;
    }

    public static final class BaseNeeded extends IOException {
        private static final long serialVersionUID = 1L;
        public final long application;
        BaseNeeded(long application) {
            super(String.format(java.util.Locale.ROOT, "Select the original base dump for %016X to apply this update.", application));
            this.application = application;
        }
    }

    private static final class Kid {
        final boolean file; final int id; final byte[] name;
        Kid(boolean file, int id, byte[] name) { this.file = file; this.id = id; this.name = name; }
    }

    /** The TOC under construction */
    private static final class B {
        final List<long[]> dirs = new ArrayList<>();    // name offset, name length, first child slot, child count
        final List<long[]> files = new ArrayList<>();   // name offset, name length, size, offset in the NSP
        final List<Long> kids = new ArrayList<>();      // node ids; a file's has FILE set until the directory count is known
        java.io.ByteArrayOutputStream pool = new java.io.ByteArrayOutputStream();

        long name(byte[] n) throws IOException {
            int at = pool.size();
            need(at + n.length <= (16 << 20) && dirs.size() + files.size() < 500000, "Game file table is too large");
            pool.write(n, 0, n.length);
            return at;
        }
    }

    private static final long FILE = 1L << 40;

    static void need(boolean ok, String what) throws IOException { if (!ok) throw new IOException(what); }

    static void whole(boolean ok, String what) throws IOException { if (!ok) throw new Refused(CUT_OFF, what); }

    /**
     * An NSP this app does not read, with what to tell the player: plain is a sentence that says what is wrong and what to do (shown as the dialog's text), the
     * message is the technical detail (shown under Details, and in the log)
     */
    public static final class Refused extends IOException {
        private static final long serialVersionUID = 1L;
        public final String plain;
        public Refused(String plain, String detail) { super(detail); this.plain = plain; }
        public Refused(String plain, String detail, Throwable cause) { super(detail, cause); this.plain = plain; }
    }

    public static final String ENCRYPTED = "This NSP is encrypted. Decrypt it using the prod.keys file from your own console.";
    static final String NOT_NSP = "This file is not an NSP (it has no NSP header), although its name ends in .nsp. It may be another kind of file, or a download that did not finish.";
    public static final String CUT_OFF = "This file is incomplete or damaged. Copy it again, wait until the copy is finished, and check that it has the same size as the original.";
    public static final String DLC_ONLY = "This NSP holds only DLC, no game. Add the game's own NSP (or .nup); the DLC is found beside it when they are in the same folder.";
    static final String NOT_PACKAGE = "This archive has no supported game content metadata.";
    public static final String CONVERT = "Import this dump to read its game files.";
    /** Whether a file refused for this reason is one that Import can make a game of */
    public static boolean imported(String plain) { return CONVERT.equals(plain) || ENCRYPTED.equals(plain); }
    static final String PATCH = "This NSP is an update patch, not a complete game. NSP Box's game NSPs are complete (the update is already in them): use one of those.";

    static byte[] rd(Nup.Source r, long off, long n, String what) throws IOException {
        need(off >= 0 && n >= 0 && off <= r.size && n <= r.size - off && n < Integer.MAX_VALUE - 16, what + ": a read outside the file");
        need(n <= (64 << 20), what + ": metadata table exceeds 64 MiB");
        byte[] b = new byte[(int) n];
        r.read(off, b, 0, b.length);
        return b;
    }

    private static long u32(byte[] b, int o) { return Nup.u32(b, o); }
    private static long u64(byte[] b, int o) { return Nup.u64(b, o); }

    /** The entries of the PFS0 at base (size bytes) */
    static List<Ent> pfs(Nup.Source r, long base, long size, String what) throws IOException {
        return fs0(r, base, size, size, what, false);
    }

    static List<Ent> fs0(Nup.Source r, long base, long size, long headerLimit, String what, boolean hfs) throws IOException {
        NspCrypto.range(base, size, r.size, what);
        String fs = hfs ? "HFS0" : "PFS0";
        int stride = hfs ? 0x40 : 0x18;
        need(headerLimit >= 0x10 && headerLimit <= size, what + ": no " + fs + " header");
        byte[] h = rd(r, base, 0x10, what);
        need(h[0] == (hfs ? 'H' : 'P') && h[1] == 'F' && h[2] == 'S' && h[3] == '0', what + ": no " + fs + " header");
        long n = u32(h, 4), ss = u32(h, 8);
        need(n <= 65536 && 0x10 + stride * n + ss <= headerLimit, what + ": the " + fs + " header is cut off");
        byte[] t = rd(r, base + 0x10, stride * n + ss, what);
        long data = base + 0x10 + stride * n + ss;
        List<Ent> out = new ArrayList<>();
        long nameBytes = 0;
        for (int i = 0; i < n; i++) {
            long off = u64(t, stride * i), sz = u64(t, stride * i + 8), no = u32(t, stride * i + 16);
            need(no < ss && off >= 0 && sz >= 0 && off <= size - (data - base) && sz <= size - (data - base) - off, what + ": entry " + i + " is outside the " + fs);
            int s = (int) (stride * n + no), e = s;
            while (e < t.length && e - s <= 0x300 && t[e] != 0) e++;
            need(e < t.length && e - s <= 0x300, what + ": invalid entry name");
            nameBytes += e - s;
            need(nameBytes <= (8 << 20), what + ": archive names exceed 8 MiB");
            if (hfs) NspCrypto.range(u64(t, stride * i + 24), u32(t, stride * i + 20), sz, what + ": hashed region");
            String name = new String(t, s, e - s, StandardCharsets.UTF_8);
            need(!name.isEmpty() && name.indexOf('/') < 0, what + ": entry " + i + " has a bad name");
            Ent en = new Ent();
            en.name = name; en.off = data + off; en.size = sz;
            out.add(en);
        }
        List<Ent> byOffset = new ArrayList<>(out);
        byOffset.sort(Comparator.comparingLong(e -> e.off));
        long end = data;
        for (Ent e : byOffset) if (e.size > 0) {
            need(e.off >= end, what + ": overlapping archive members");
            end = e.off + e.size;
        }
        return out;
    }

    /** Content type, program ID and the PFS0 / RomFS sections of an NCA */
    private static List<Sec> nca(Nup.Source r, Ent n, long[] idType, Layers layers, List<Sec> original, boolean storageOnly) throws IOException {
        need(n.size >= 0xC00, n.name + ": shorter than an NCA header");
        NspCrypto crypto = r instanceof NspCrypto ? (NspCrypto) r : null;
        byte[] h = crypto == null ? rd(r, n.off, 0xC00, n.name) : crypto.header(n.off);
        if (!(h[0x200] == 'N' && h[0x201] == 'C' && h[0x202] == 'A' && h[0x203] == '3'))
            throw new Refused(ENCRYPTED, n.name + ": no plaintext NCA3 header");
        idType[0] = u64(h, 0x210);
        idType[1] = h[0x205] & 0xff;
        List<Sec> out = new ArrayList<>();
        long[] physicalStarts = new long[4], physicalEnds = new long[4];
        for (int i = 0; i < 4; i++) {
            long st = u32(h, 0x240 + 16 * i), en = u32(h, 0x244 + 16 * i);
            if (st == 0 && en == 0) continue;
            need(st >= 6 && en > st, n.name + ": invalid NCA section range");
            // The slots identify filesystems. Their sector ranges can appear in any disk order.
            for (int j = 0; j < i; j++) {
                int previous = 0x240 + 16 * j;
                need(en <= u32(h, previous) || st >= u32(h, previous + 4), n.name + ": overlapping NCA sections");
            }
            int fh = 0x400 + 0x200 * i, fs = h[fh + 2] & 0xff, ht = h[fh + 3] & 0xff, enc = h[fh + 4] & 0xff;
            long span = (en - st) * 512, base = n.off + st * 512;
            boolean special = NspCrypto.nonzero(h, fh + 0x148, 0x58) || enc == 4
                    || NspCrypto.nonzero(h, fh + 0x100, 0x40);
            if (special && layers == null) throw new Refused(CONVERT, n.name + ": section requires conversion");
            if (crypto == null && enc != 1) throw new Refused(ENCRYPTED, n.name + ": encrypted section " + i);
            long physical = st * 512, physicalSize = span;
            if (NspCrypto.nonzero(h, fh + 0x148, 0x30)) {
                physical = u64(h, fh + 0x168);
                long table = u64(h, fh + 0x148), bytes = u64(h, fh + 0x150);
                NspCrypto.range(physical, table, n.size, "Sparse data");
                NspCrypto.range(physical + table, bytes, n.size, "Sparse table");
                physicalSize = table + bytes;
            }
            NspCrypto.range(physical, physicalSize, n.size, n.name);
            if (physicalSize != 0) {
                need(physical >= 0xc00, "NCA section overlaps its header");
                for (int j = 0; j < i; j++) need(physical >= physicalEnds[j] || physical + physicalSize <= physicalStarts[j],
                        "Overlapping physical NCA sections");
                physicalStarts[i] = physical;
                physicalEnds[i] = physical + physicalSize;
            }
            Sec s = new Sec();
            s.absent = NspCrypto.nonzero(h, fh + 0x148, 0x30) && u32(h, fh + 0x160) == 0;
            long o, z;
            if (ht == 2 && fs == 1) {   // PFS0, hierarchical SHA-256
                o = u64(h, fh + 0x40); z = u64(h, fh + 0x48);
            } else if (ht == 3 && fs == 0) {   // RomFS, IVFC: the data level is the last
                need(h[fh + 8] == 'I' && h[fh + 9] == 'V' && h[fh + 10] == 'F' && h[fh + 11] == 'C', n.name + ": section " + i + ": no IVFC header");
                long lv = u32(h, fh + 0x14);
                need(lv >= 3 && lv <= 7, n.name + ": section " + i + ": " + lv + " IVFC levels");
                int at = fh + 0x18 + 24 * (int) (lv - 2);
                s.romfs = true;
                o = u64(h, at); z = u64(h, at + 8);
            } else throw new IOException(n.name + ": section " + i + ": filesystem " + fs + " with hash " + ht + " is not read");
            if (crypto == null) {
                NspCrypto.range(o, z, span, n.name);
                s.off = base + o;
                s.size = z;
            } else {
                NspCrypto.View whole = new NspCrypto.View(n.size, (p, b, d, len) -> crypto.read(n.off + p, b, d, len));
                byte[] iv = new byte[16];
                for (int k = 0; k < 8; k++) iv[k] = h[fh + 0x147 - k];
                byte[] key = crypto.key(h, enc);
                Sec match = findSection(original, s.romfs);
                s.storage = special ? layers.storage(h, fh, whole, st * 512, span, key, iv, match == null ? null : match.storage)
                        : NspCrypto.decrypted(whole.slice(st * 512, span), key, iv, st * 512);
                s.level = () -> {
                    NspCrypto.View level = s.storage.slice(o, z);
                    return special ? layers.data(h, fh, level) : level;
                };
                if (!storageOnly && !s.absent) s.map(crypto);
            }
            out.add(s);
        }
        return out;
    }

    private static Sec findSection(List<Sec> sections, boolean romfs) {
        if (sections != null) for (Sec s : sections) if (s.romfs == romfs) return s;
        return null;
    }

    private static final Comparator<Kid> BY_NAME = (a, b) -> {
        int n = Math.min(a.name.length, b.name.length);
        for (int i = 0; i < n; i++) {
            int c = (a.name[i] & 0xff) - (b.name[i] & 0xff);
            if (c != 0) return c;
        }
        return a.name.length - b.name.length;
    };

    /** The state of one RomFS walk */
    private static final class Walk {
        byte[] dt, ft;
        long size, data, base;
        final java.util.BitSet dirs = new java.util.BitSet(), files = new java.util.BitSet();
        B b;
    }

    private static int walk(Walk w, int d, byte[] nm, int depth) throws IOException {
        need(depth <= 255, "RomFS nested too deep");
        need(!w.dirs.get(d), "Cyclic RomFS directory");
        w.dirs.set(d);
        B b = w.b;
        int me = b.dirs.size();
        b.dirs.add(new long[] {b.name(nm), nm.length, 0, 0});
        List<Kid> kids = new ArrayList<>();
        for (long c = u32(w.dt, d + 8); c != 0xFFFFFFFFL; ) {
            need(c + 0x18 <= w.dt.length, "bad or cyclic RomFS directory");
            long nl = u32(w.dt, (int) c + 20), sib = u32(w.dt, (int) c + 4);
            need(nl <= 0x300 && nl <= w.dt.length - c - 0x18, "RomFS directory name out of bounds");
            byte[] name = Arrays.copyOfRange(w.dt, (int) c + 0x18, (int) (c + 0x18 + nl));
            kids.add(new Kid(false, walk(w, (int) c, name, depth + 1), name));
            c = sib;
        }
        for (long c = u32(w.dt, d + 12); c != 0xFFFFFFFFL; ) {
            need(c + 0x20 <= w.ft.length, "bad or cyclic RomFS file");
            int ci = (int) c;
            need(!w.files.get(ci), "Cyclic RomFS file");
            w.files.set(ci);
            long fo = u64(w.ft, ci + 8), sz = u64(w.ft, ci + 16), sib = u32(w.ft, ci + 4), nl = u32(w.ft, ci + 28);
            need(nl <= 0x300 && nl <= w.ft.length - c - 0x20 && fo >= 0 && sz >= 0 && fo <= w.size - w.data && sz <= w.size - w.data - fo, "RomFS file out of bounds");
            byte[] name = Arrays.copyOfRange(w.ft, ci + 0x20, (int) (c + 0x20 + nl));
            b.files.add(new long[] {b.name(name), nl, sz, sz == 0 ? 0 : w.base + w.data + fo});
            kids.add(new Kid(true, b.files.size() - 1, name));
            c = sib;
        }
        for (Kid k : kids) {
            String s = new String(k.name, StandardCharsets.UTF_8);
            need(k.name.length > 0 && k.name.length <= 0x300 && s.indexOf('/') < 0 && s.indexOf('\0') < 0 && !s.equals(".") && !s.equals(".."), "a RomFS name that is not a plain file name");
        }
        kids.sort(BY_NAME);
        for (int i = 1; i < kids.size(); i++) need(BY_NAME.compare(kids.get(i - 1), kids.get(i)) != 0, "a RomFS name twice in a directory");
        long[] rec = b.dirs.get(me);
        rec[2] = b.kids.size(); rec[3] = kids.size();
        for (Kid k : kids) b.kids.add(k.file ? FILE | k.id : (long) k.id);
        return me;
    }

    private static int romfs(Nup.Source r, B b, Sec s) throws IOException {
        need(s.size >= 0x50, "bad RomFS header");
        byte[] h = rd(r, s.off, 0x50, "the RomFS");
        need(u64(h, 0) == 0x50, "bad RomFS header");
        long dt = u64(h, 0x18), ds = u64(h, 0x20), ft = u64(h, 0x38), fs = u64(h, 0x40), data = u64(h, 0x48);
        need(dt >= 0 && ds >= 0x18 && dt <= s.size && ds <= s.size - dt && ft >= 0 && fs >= 0 && ft <= s.size && fs <= s.size - ft && data >= 0 && data <= s.size, "RomFS tables out of bounds");
        need(ds <= (64L << 20) && fs <= (64L << 20) - ds, "RomFS tables exceed 64 MiB");
        Walk w = new Walk();
        w.dt = rd(r, s.off + dt, ds, "the RomFS");
        w.ft = rd(r, s.off + ft, fs, "the RomFS");
        w.size = s.size; w.data = data; w.base = s.off; w.b = b;
        return walk(w, 0, new byte[0], 0);
    }

    /** The ExeFS: a PFS0 section as a directory named exefs, its files sorted by name */
    private static int exefs(Nup.Source r, B b, Sec s, String what) throws IOException {
        List<Ent> es = pfs(r, s.off, s.size, what);
        List<Kid> kids = new ArrayList<>();
        int me = b.dirs.size();
        byte[] en = "exefs".getBytes(StandardCharsets.UTF_8);
        b.dirs.add(new long[] {b.name(en), en.length, 0, 0});
        for (Ent e : es) {
            byte[] nm = e.name.getBytes(StandardCharsets.UTF_8);
            need(nm.length <= 0x300 && !e.name.equals(".") && !e.name.equals(".."), what + ": a bad ExeFS file name");
            b.files.add(new long[] {b.name(nm), nm.length, e.size, e.size == 0 ? 0 : e.off});
            kids.add(new Kid(true, b.files.size() - 1, nm));
        }
        kids.sort(BY_NAME);
        for (int i = 1; i < kids.size(); i++) need(BY_NAME.compare(kids.get(i - 1), kids.get(i)) != 0, what + ": an ExeFS file twice");
        long[] rec = b.dirs.get(me);
        rec[2] = b.kids.size(); rec[3] = kids.size();
        for (Kid k : kids) b.kids.add(FILE | k.id);
        return me;
    }

    /** The TOC for the NSP in r (name for messages); a Refused for anything it does not read, whatever way the file is wrong */
    static Built build(Nup.Source r, String name) throws IOException {
        try {
            return build0(r, name, pfs(r, 0, r.size, name), null, () -> false);
        } catch (Refused e) {
            throw e;
        } catch (java.io.EOFException | RuntimeException e) {
            throw new Refused(CUT_OFF, name + ": " + e, e);
        } catch (IOException e) {   // the checks above (need): the tables do not fit the file
            throw new Refused(CUT_OFF, e.getMessage(), e);
        }
    }

    /** The content meta in a metadata NCA */
    static byte[] manifest(Nup.Source r, Ent m, Layers layers) throws IOException {
        long[] it = new long[2];
        List<Sec> ms = nca(r, m, it, layers, null, false);
        need(it[1] == 1 && !ms.isEmpty() && !ms.get(0).romfs, m.name + ": not a metadata NCA");
        List<Ent> cn = pfs(r, ms.get(0).off, ms.get(0).size, m.name);
        need(cn.size() == 1 && cn.get(0).size >= 0x30 && cn.get(0).size <= (1 << 20), m.name + ": expected one .cnmt");
        byte[] c = rd(r, cn.get(0).off, cn.get(0).size, m.name);
        need(0x20L + Nup.u16(c, 14) + 0x38L * Nup.u16(c, 16) + 0x20 <= c.length, m.name + ": the .cnmt is cut off");
        return c;
    }

    static Built build0(Nup.Source r, String name, List<Ent> ents, Layers layers, BooleanSupplier cancelled) throws IOException {
        boolean verify = layers != null;
        Map<String, Ent> byName = new HashMap<>();
        for (Ent e : ents) {
            if (!verify && e.name.endsWith(".ncz")) throw new Refused(CONVERT, "The archive contains compressed NCAs");
            Ent old = byName.put(e.name, e);
            if (verify) {
                need(old == null, "Duplicate NSP entry " + e.name);
                if (e.name.endsWith(".tik")) ((NspCrypto) r).ticket(e.off, e.size);
            }
        }
        B b = new B();
        Built out = new Built();
        List<long[]> rec = new ArrayList<>();   // title ID, version, root dir, romfs dir (-1), kind, flags, exefs dir (-1)
        List<Ent> metas = new ArrayList<>();
        for (Ent e : ents) if (e.name.endsWith(".cnmt.nca")) metas.add(e);
        if (metas.isEmpty()) throw new Refused(NOT_PACKAGE, name + ": no metadata NCA (*.cnmt.nca)");
        metas.sort((a, c) -> a.name.compareTo(c.name));
        Map<Ent, byte[]> manifests = new HashMap<>();
        Set<Long> patched = new HashSet<>();
        Set<Long> applications = new HashSet<>();
        Map<Long, List<Sec>> bases = new HashMap<>();
        Map<Long, byte[]> baseMetadata = new HashMap<>();
        long manifestBytes = 0;
        for (Ent m : metas) {
            if (verify) {
                need(m.name.matches("[0-9a-f]{32}\\.cnmt\\.nca"), "Invalid content ID for " + m.name);
                whole(matchesDigest((NspCrypto) r, m, cancelled, d -> m.name.startsWith(hex(d, 0))), m.name + ": content ID does not match its SHA-256");
            }
            byte[] c = manifest(r, m, layers);
            manifestBytes += c.length;
            need(manifestBytes <= (16 << 20), "Content metadata exceeds 16 MiB");
            int type = c[12] & 255;
            // A versioned application snapshot has its own layout. BKTR addresses the original base sectors.
            boolean original = type == 0x80 && u32(c, 8) == 0;
            if (m.requestedBase != null && (!original || u64(c, 0) != m.requestedBase)) continue;
            manifests.put(m, c);
            if (original) applications.add(u64(c, 0));
            if (type == 0x81 && layers != null) {
                need(Nup.u16(c, 14) >= 8 && u64(c, 0) == (u64(c, 0x20) ^ 0x800L), "Invalid patch application ID");
                patched.add(u64(c, 0x20));
            }
        }
        out.applications.addAll(applications);
        for (long game : patched) if (!applications.contains(game)) throw new BaseNeeded(game);
        metas.removeIf(m -> !manifests.containsKey(m));
        metas.sort(Comparator.comparingInt(m -> manifests.get(m)[12] & 255));   // the game, its update, then the DLC
        for (Ent m : metas) {
            byte[] c = manifests.get(m);
            long id = u64(c, 0), ver = u32(c, 8);
            int typ = c[12] & 0xff, exs = Nup.u16(c, 14), cnt = Nup.u16(c, 16);
            boolean patch = typ == 0x81 && layers != null;
            long app = patch ? u64(c, 0x20) : id;
            boolean baseForPatch = typ == 0x80 && ver == 0 && patched.contains(id);
            if (!patch && typ != 0x80 && typ != 0x82)
                throw new Refused(typ == 0x81 ? CONVERT : typ == 0x83 ? PATCH : NOT_PACKAGE, m.name + ": a content meta of type 0x" + Integer.toHexString(typ) + "; only a game snapshot or a DLC is read");
            java.util.TreeSet<Integer> programs = new java.util.TreeSet<>(List.of(0));   // program 0 is the game (or the DLC); each other program is a package of its own
            for (int j = 0; j < cnt && typ != 0x82; j++) {
                int at = 0x20 + exs + 0x38 * j;
                if (c[at + 0x36] == 1) programs.add(c[at + 0x37] & 0xff);
            }
            if (patch) for (long base : bases.keySet()) if ((base & ~0xffL) == app) programs.add((int) (base & 0xff));   // a program the update leaves as it was
            for (int program : programs) {
                int dirs = b.dirs.size(), files = b.files.size(), kids = b.kids.size(), names = b.pool.size();
                try {
                    addPackage(program, c, app, patch, baseForPatch, new Contents(r, b, byName, layers, cancelled, bases, baseMetadata), rec, out);
                } catch (IOException | RuntimeException e) {
                    checkStopped(cancelled);
                    if (!verify || program == 0 && (typ != 0x82 || rec.isEmpty())) throw e;   // the game itself, or a file with nothing but this DLC
                    b.dirs.subList(dirs, b.dirs.size()).clear();
                    b.files.subList(files, b.files.size()).clear();
                    b.kids.subList(kids, b.kids.size()).clear();
                    byte[] pool = b.pool.toByteArray();
                    b.pool = new ByteArrayOutputStream();
                    b.pool.write(pool, 0, names);
                    out.skipped.add((typ == 0x82 ? "DLC " : "Program " + program + " of ") + Long.toHexString(app) + ": " + e.getMessage());
                }
            }
        }
        long metadataBytes = 0;
        for (byte[] metadata : out.metadata) if (metadata != null) metadataBytes += metadata.length;
        need(metadataBytes <= (32 << 20), "Control metadata exceeds 32 MiB");
        long nd = b.dirs.size(), nf = b.files.size(), np = rec.size();
        byte[] pool = b.pool.toByteArray();
        long oDir = 0x30 + 0x40 * np, oFile = oDir + 0x18 * nd, oKids = oFile + 0x50 * nf, oPool = oKids + 4L * b.kids.size();
        need(oPool + pool.length <= (128L << 20), "Package file table is too large");
        ByteBuffer t = ByteBuffer.allocate((int) (oPool + pool.length)).order(ByteOrder.LITTLE_ENDIAN);
        t.put(new byte[] {'T', 'O', 'C', 1}).putInt((int) np).putLong(nd).putLong(nf).putLong(oPool).putLong(pool.length);
        for (int i = 0; i < np; i++) {
            long[] p = rec.get(i);
            t.position(0x30 + 0x40 * i);
            t.putLong(p[0]).putInt((int) p[2]).putInt(p[6] < 0 ? (int) Nup.NONE : (int) p[6]).putInt(p[3] < 0 ? (int) Nup.NONE : (int) p[3]).putInt((int) p[1]).put((byte) p[4]).put((byte) p[5]);
            out.packages.add(new Nup.Pkg(i, p[0], p[2], p[6] < 0 ? Nup.NONE : p[6], p[3] < 0 ? Nup.NONE : p[3], p[1], (int) p[4], (int) p[5]));
            out.packages.get(i).needs = p[7];
        }
        for (int i = 0; i < nd; i++) {
            long[] d = b.dirs.get(i);
            t.position((int) (oDir + 0x18L * i));
            t.putInt((int) d[0]).putInt((int) d[1]).putInt((int) d[2]).putInt((int) d[3]);
        }
        for (int i = 0; i < nf; i++) {
            long[] f = b.files.get(i);
            t.position((int) (oFile + 0x50L * i));
            t.putInt((int) f[0]).putInt((int) f[1]).putLong(f[2]).putLong(f[3]).putLong(f[2]);
        }
        for (int i = 0; i < b.kids.size(); i++) {
            long k = b.kids.get(i);
            t.position((int) (oKids + 4L * i));
            t.putInt((int) ((k & FILE) != 0 ? nd + (k & ~FILE) : k));
        }
        t.position((int) oPool);
        t.put(pool);
        out.toc = t.array();
        out.sources = ents;
        out.dirs = nd; out.files = nf; out.poolOff = oPool; out.poolSize = pool.length;
        return out;
    }

    /** The name and icon of a plain NSP. The game plays without them, so a damaged or missing Control NCA only leaves them out. */
    private static byte[] plainMeta(Nup.Source r, Ent n) {
        if (n == null) return null;
        try {
            long[] it = new long[2];
            List<Sec> ss = nca(r, n, it, null, null, false);
            return it[1] == 2 && ss.size() == 1 && ss.get(0).romfs ? controlMeta(r, ss.get(0)) : null;
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    /** What reading one content meta needs from the archive around it. bases and baseMetadata are keyed by the original's program (application + program index) */
    private static final class Contents {
        final Nup.Source r;
        final B b;
        final Map<String, Ent> byName;
        final Layers layers;
        final BooleanSupplier cancelled;
        final Map<Long, List<Sec>> bases;
        final Map<Long, byte[]> baseMetadata;

        Contents(Nup.Source r, B b, Map<String, Ent> byName, Layers layers, BooleanSupplier cancelled, Map<Long, List<Sec>> bases, Map<Long, byte[]> baseMetadata) {
            this.r = r;
            this.b = b;
            this.byName = byName;
            this.layers = layers;
            this.cancelled = cancelled;
            this.bases = bases;
            this.baseMetadata = baseMetadata;
        }
    }

    /** Adds one program of the content meta c to the TOC and the package records. The original below an update only has its sections kept for that update */
    private static void addPackage(int program, byte[] c, long app, boolean patch, boolean baseForPatch, Contents in, List<long[]> rec, Built out) throws IOException {
        Nup.Source r = in.r;
        B b = in.b;
        boolean verify = in.layers != null;
        long id = u64(c, 0), ver = u32(c, 8), key = app + program, own = app;
        int typ = c[12] & 0xff, exs = Nup.u16(c, 14), cnt = Nup.u16(c, 16);
        int romfs = -1, exefs = -1;
        boolean hasProgram = false;
        byte[] metadata = null;
        int[] pages = {-1, -1};
        for (int j = 0; j < cnt; j++) {
            int at = 0x20 + exs + 0x38 * j;
            int contentType = c[at + 0x36] & 0xff;
            boolean control = verify && typ != 0x82 && contentType == 3;
            if (!verify && typ != 0x82 && contentType == 3 && (c[at + 0x37] & 0xff) == program) metadata = plainMeta(r, in.byName.get(hex(c, at + 0x20) + ".nca"));
            if (verify && typ != 0x82 && (contentType == 4 || contentType == 5) && (c[at + 0x37] & 0xff) == program && pages[contentType - 4] < 0)
                pages[contentType - 4] = pages(contentType - 4, c, at, key, patch, baseForPatch, in, out);
            if (!control && contentType != (typ == 0x82 ? 2 : 1)) continue;
            if (typ != 0x82 && (c[at + 0x37] & 0xff) != program) continue;
            String nm = hex(c, at + 0x20) + ".nca";
            Ent n = in.byName.get(nm);
            need(n != null, "content " + nm + " is not in the NSP");
            if (verify) {
                need((u64(c, at + 0x30) & 0xffffffffffL) == n.size, nm + ": content size does not match the NSP");
                byte[] expected = Arrays.copyOfRange(c, at, at + 32);
                whole(matchesDigest((NspCrypto) r, n, in.cancelled, d -> Arrays.equals(d, expected)), nm + ": SHA-256 does not match the content metadata");
            }
            long[] t2 = new long[2];
            List<Sec> ss = nca(r, n, t2, in.layers, patch && !control ? in.bases.get(key) : null, baseForPatch && !control);
            boolean mine = (program == 0 || control) && (t2[0] == id || patch && t2[0] == app) || Nup.isProgramOf(t2[0], app) && (t2[0] & 0xff) == program;
            need(mine, nm + ": program ID " + Long.toHexString(t2[0]) + ", the record's is " + Long.toHexString(id));
            if (verify) {
                need(typ != 0x82 ? t2[1] == (control ? 2 : 0) : t2[1] == 4 || t2[1] == 5, nm + ": unexpected NCA content type");
            }
            if (control) {
                need(ss.size() == 1 && ss.get(0).romfs, nm + ": expected a Control RomFS");
                metadata = controlMeta(r, ss.get(0));
                continue;
            }
            hasProgram = true;
            if (program != 0) own = t2[0];
            if (baseForPatch) {
                need(in.bases.put(key, ss) == null, "Ambiguous base Program for update");
                continue;
            }
            for (Sec s : ss) {
                if (s.absent) continue;
                if (s.romfs && romfs < 0) romfs = romfs(r, b, s);
                else if (!s.romfs && typ != 0x82 && exefs < 0) exefs = exefs(r, b, s, nm);
            }
        }
        if (baseForPatch) {
            in.baseMetadata.put(key, metadata);
            return;  // A sparse base can hold only the sectors used by the patch.
        }
        if (patch) {
            List<Sec> base = in.bases.get(key);
            need(ver > 0 && (program != 0 || hasProgram && base != null), "Update has no matching base Program");
            if (metadata == null) metadata = withoutVersion(in.baseMetadata.get(key));
            if (exefs < 0) {
                Sec original = findSection(base, false);
                if (original != null && !original.absent) {
                    original.map((NspCrypto)r);
                    exefs = exefs(r, b, original, "Base ExeFS");
                }
            }
            if (romfs < 0) {
                Sec original = findSection(base, true);
                if (original != null && !original.absent) {
                    original.map((NspCrypto)r);
                    romfs = romfs(r, b, original);
                }
            }
            for (int kind = 0; kind < pages.length; kind++) if (pages[kind] < 0) pages[kind] = pagesTree(in.bases.get(pagesKey(key, kind)), in);
        }
        if (verify && typ == 0x82) need(romfs >= 0, "The DLC has no RomFS");
        if (program != 0) {
            need(romfs >= 0, "it has no RomFS");
            if (verify) own = codeId(r, b, exefs, app, program);
        }
        int root = b.dirs.size();
        b.dirs.add(new long[] {b.name(new byte[0]), 0, b.kids.size(), 0});
        if (exefs >= 0) { b.dirs.get(root)[3]++; b.kids.add((long) exefs); }   // "exefs" sorts before "romfs"
        for (int kind = 0; kind < pages.length; kind++) child(b, root, pages[kind], PAGES[kind]);
        child(b, root, romfs, "romfs");
        // A snapshot of a version is a base-less update. Another program is a base package with its own ID, whatever its version (Nup.classifyBases)
        int kind = typ == 0x82 ? ADDON : ver != 0 && program == 0 ? UPDATE : BASE, flags = kind == UPDATE ? 1 : 0;
        rec.add(new long[] {own, ver, root, romfs, kind, flags, exefs, typ == 0x82 && exs >= 12 ? u32(c, 0x28) : 0});
        out.metadata.add(metadata);
    }

    /** A RomFS root, whose own name is empty, as the folder name of the package's root (added in the order of the names) */
    private static void child(B b, int root, int dir, String name) throws IOException {
        if (dir < 0) return;
        byte[] n = name.getBytes(StandardCharsets.UTF_8);
        b.dirs.get(dir)[0] = b.name(n); b.dirs.get(dir)[1] = n.length;
        b.dirs.get(root)[3]++;
        b.kids.add((long) dir);
    }

    /** The folders of a package with the game's own web pages, which WebPage shows: its HtmlDocument content (type 4) and its LegalInformation (type 5) */
    public static final String[] PAGES = {"html", "legal"};

    /** Where Contents.bases keeps the original's pages of a kind: a title ID never has these bits */
    private static long pagesKey(long key, int kind) { return key | (kind + 1L) << 60; }

    /** The pages' folder in the tables, -1 for none. The game plays without them, so a missing or damaged content only leaves them out */
    private static int pages(int kind, byte[] c, int at, long key, boolean patch, boolean baseForPatch, Contents in, Built out) throws IOException {
        String nm = hex(c, at + 0x20) + ".nca";
        Ent n = in.byName.get(nm);
        if (n == null) return -1;
        try {
            byte[] expected = Arrays.copyOfRange(c, at, at + 32);
            need(matchesDigest((NspCrypto) in.r, n, in.cancelled, d -> Arrays.equals(d, expected)), "SHA-256 does not match the content metadata");
            long[] it = new long[2];
            List<Sec> ss = nca(in.r, n, it, in.layers, patch ? in.bases.get(pagesKey(key, kind)) : null, baseForPatch);
            need(it[1] == 3 && ss.size() == 1 && ss.get(0).romfs, "expected a Manual RomFS");
            if (!baseForPatch) return pagesTree(ss, in);
            in.bases.put(pagesKey(key, kind), ss);
        } catch (IOException | RuntimeException e) {
            checkStopped(in.cancelled);
            out.skipped.add("Pages (" + PAGES[kind] + ") of " + Long.toHexString(u64(c, 0)) + ": " + e.getMessage());
        }
        return -1;
    }

    private static int pagesTree(List<Sec> sections, Contents in) throws IOException {
        Sec s = findSection(sections, true);
        if (s == null || s.absent) return -1;
        B b = in.b;
        int dirs = b.dirs.size(), files = b.files.size(), kids = b.kids.size();   // names written for a damaged tree stay in the pool, which nothing refers to
        try {
            s.map((NspCrypto) in.r);
            return romfs(in.r, b, s);
        } catch (IOException | RuntimeException e) {
            checkStopped(in.cancelled);
            b.dirs.subList(dirs, b.dirs.size()).clear();
            b.files.subList(files, b.files.size()).clear();
            b.kids.subList(kids, b.kids.size()).clear();
            return -1;
        }
    }

    /** The program ID in the main.npdm of program n &gt; 0's ExeFS, checked: the package reader refuses the whole file for a program that does not belong to it */
    private static long codeId(Nup.Source r, B b, int exefs, long app, int program) throws IOException {
        need(exefs >= 0, "it has no ExeFS");
        byte[] names = b.pool.toByteArray();
        long[] dir = b.dirs.get(exefs);
        long id = 0, main = 0;
        for (int i = (int) dir[2]; i < dir[2] + dir[3]; i++) {
            long[] file = b.files.get((int) (b.kids.get(i) & ~FILE));
            String name = new String(names, (int) file[0], (int) file[1], StandardCharsets.UTF_8);
            if (name.equals("main")) main = file[2];
            if (!name.equals("main.npdm")) continue;
            need(file[2] <= (4L << 20), "main.npdm exceeds the maximum metadata size");
            id = Long.parseUnsignedLong(Npdm.checkedProgramId(rd(r, file[3], file[2], name), name), 16);
        }
        need(main > 0 && Nup.isProgramOf(id, app) && (id & 0xff) == program, "its ExeFS is not that program's (" + Long.toHexString(id) + ")");
        return id;
    }

    /** Turn the Control RomFS into the NUP metadata records consumed by the launcher. */
    private static byte[] controlMeta(Nup.Source r, Sec section) throws IOException {
        B tree = new B();
        long[] root = tree.dirs.get(romfs(r, tree, section));
        byte[] names = tree.pool.toByteArray();
        Map<String, long[]> files = new HashMap<>();
        String anyIcon = null;
        for (int i = (int) root[2]; i < root[2] + root[3]; i++) {
            long node = tree.kids.get(i);
            if ((node & FILE) == 0) continue;
            long[] file = tree.files.get((int) (node & ~FILE));
            String name = new String(names, (int) file[0], (int) file[1], StandardCharsets.UTF_8);
            files.put(name, file);
            if (anyIcon == null && name.startsWith("icon_") && name.endsWith(".dat")) anyIcon = name;
        }
        long[] nacp = files.get("control.nacp");
        if (nacp == null) return null;
        need(nacp[2] <= (64 << 10), "Control NACP exceeds 64 KiB");
        int lang = Nacp.language(Nacp.phoneLanguage());
        long[] icon = files.get("icon_" + Nacp.LANGUAGES[lang][1] + ".dat");
        if (icon == null) icon = files.get("icon_AmericanEnglish.dat");
        if (icon == null) icon = files.get(anyIcon);
        byte[] image = icon == null || icon[2] > (1 << 20) ? null : rd(r, icon[3], icon[2], "Control icon");
        byte[] control = rd(r, nacp[3], nacp[2], "control.nacp");
        Nacp.Control details = Nacp.decode(control, lang, image);
        ByteArrayOutputStream meta = new ByteArrayOutputStream();
        metaRecord(meta, 2, control);
        metaRecord(meta, 3, details.icon);
        String[] text = {details.version, details.title, details.publisher};
        for (int i = 0; i < text.length; i++) {
            if (text[i] != null) metaRecord(meta, i + 4, text[i].getBytes(StandardCharsets.UTF_8));
        }
        if (details.languages != null) metaRecord(meta, Nup.Meta.LANGUAGES, details.languages.getBytes(StandardCharsets.UTF_8));
        return meta.toByteArray();
    }

    /** A base's records for an update without control data of its own: the same game's name and icon, but the base's version is not the update's */
    private static byte[] withoutVersion(byte[] meta) {
        if (meta == null) return null;
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        for (int o = 0; o + 8 <= meta.length; ) {
            int size = 8 + (int) Nup.u32(meta, o + 4);
            int type = Nup.u16(meta, o);
            if (type != 2 && type != 4) out.write(meta, o, size);   // the raw control data also gives the base's version
            o += size;
        }
        return out.toByteArray();
    }

    private static void metaRecord(ByteArrayOutputStream meta, int type, byte[] data) {
        if (data == null || data.length == 0) return;
        byte[] head = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putInt(type).putInt(data.length).array();
        meta.write(head, 0, head.length);
        meta.write(data, 0, data.length);
    }

    public static String hex(byte[] bytes, int off) {
        char[] chars = new char[32];
        String digits = "0123456789abcdef";
        for (int i = 0; i < 16; i++) {
            int v = bytes[off + i] & 0xff;
            chars[2 * i] = digits.charAt(v >>> 4);
            chars[2 * i + 1] = digits.charAt(v & 15);
        }
        return new String(chars);
    }

    static void checkStopped(BooleanSupplier cancelled) throws IOException {
        if (cancelled.getAsBoolean()) throw new IOException("NSP decryption stopped");
    }

    static byte[] digest(Nup.Source r, Ent n, BooleanSupplier cancelled) throws IOException {
        if (n.restoredHash == null) n.restoredHash = digest(r, n, cancelled, null);   // kept: a second try without a damaged part does not read it all again
        return n.restoredHash;
    }

    static boolean matchesDigest(NspCrypto r, Ent n, BooleanSupplier cancelled, Predicate<byte[]> matches) throws IOException {
        if (matches.test(digest(r, n, cancelled))) return true;
        if (n.size < 0xc00) return false;
        byte[] header = r.gameCardHeader(n.off);
        return header != null && matches.test(digest(r, n, cancelled, header));
    }

    private static byte[] digest(Nup.Source r, Ent n, BooleanSupplier cancelled, byte[] header) throws IOException {
        MessageDigest sha = Nup.sha256();
        if (header != null) sha.update(header);
        byte[] buf = new byte[1 << 20];
        Pace pace = new Pace();
        for (long offset = header == null ? 0 : header.length; offset < n.size; ) {
            checkStopped(cancelled);
            int count = (int) Math.min(buf.length, n.size - offset);
            r.read(n.off + offset, buf, 0, count);
            sha.update(buf, 0, count);
            if (n.progress != null) n.progress.checked(count);
            pace.did(count);
            offset += count;
        }
        return sha.digest();
    }

    /** room: the bytes that may be written */
    static void finish(NspCrypto crypto, Built built, File output, long room, boolean goOn, BooleanSupplier cancelled, Progress progress, long restored) throws IOException {
        checkStopped(cancelled);
        if (!goOn) Files.createFile(output.toPath());
        boolean complete = false;
        try {
            writeNup(crypto, built, output, room, goOn, cancelled, progress, restored);
            Nup nup = Nup.open(output);
            for (Nup.Pkg pkg : nup.packages) {
                if (pkg.kind != ADDON) {
                    Nup.Node main = nup.lookup(pkg, "exefs/main"), npdm = nup.lookup(pkg, "exefs/main.npdm");
                    need(main != null && !main.dir && main.size > 0 && npdm != null && !npdm.dir && npdm.size > 0,
                            "The game has no main or main.npdm in ExeFS");
                    need(npdm.size <= (4L << 20), "main.npdm exceeds the maximum metadata size");
                    Npdm.programId(nup.read(npdm, -1), pkg.selector() + "/exefs/main.npdm");
                }
            }
            checkStopped(cancelled);
            complete = true;
        } finally {
            if (!complete && !goOn) Files.deleteIfExists(output.toPath());
        }
    }

    /** There is no room for what an import would write; said before anything is written */
    public static final class NoSpace extends IOException {
        private static final long serialVersionUID = 1L;
        public final long needed;
        NoSpace(long needed) { super("Not enough storage: " + needed + " bytes are needed"); this.needed = needed; }
    }

    /** How much is written between two marks up to which an import that was ended goes on: everything before a mark is on the storage, even when the phone goes off */
    static long markEvery = 256L << 20;

    private static File mark(File output) { return new File(output.getPath() + ".mark"); }

    /** What output is made of: the content of every member and the place of every file. Another one's bytes are never taken for this one's */
    private static String key(Built built) {
        MessageDigest sha = Nup.sha256();
        for (Ent e : built.sources) {
            sha.update((e.name + " " + e.off + " " + e.size + "\n").getBytes(StandardCharsets.UTF_8));
            if (e.restoredHash != null) sha.update(e.restoredHash);
        }
        return hex(sha.digest(built.toc), 0);
    }

    private static long marked(File output, String key) {
        try {
            String[] s = new String(Files.readAllBytes(mark(output).toPath()), StandardCharsets.UTF_8).split(" ");
            long at = s.length == 2 && s[0].equals(key) ? Long.parseLong(s[1]) : 0;
            return at <= output.length() ? Math.max(0, at) : 0;
        } catch (IOException | NumberFormatException e) {
            return 0;
        }
    }

    private static void mark(File output, String key, RandomAccessFile out, long at) throws IOException {
        out.getFD().sync();
        File next = new File(mark(output).getPath() + ".next");
        Streams.writeSynced(next, (key + " " + at).getBytes(StandardCharsets.UTF_8));
        Files.move(next.toPath(), mark(output).toPath(), java.nio.file.StandardCopyOption.ATOMIC_MOVE, java.nio.file.StandardCopyOption.REPLACE_EXISTING);
    }

    private static void writeNup(Nup.Source r, Built built, File output, long room, boolean goOn, BooleanSupplier cancelled, Progress progress, long restored) throws IOException {
        ByteBuffer toc = ByteBuffer.wrap(built.toc).order(ByteOrder.LITTLE_ENDIAN);
        int fileTable = 0x30 + 0x40 * built.packages.size() + Math.toIntExact(0x18 * built.dirs);
        long blob = (0x80L + toc.capacity() + 15) & ~15L, pos = blob, copied = 0;
        long needed = blob;
        for (int i = 0; i < built.files; i++) {
            long size = toc.getLong(fileTable + 0x50 * i + 8);
            need(size <= Long.MAX_VALUE - needed - 15, "The decrypted NSP is too large");
            needed += (size + 15) & ~15L;
        }
        for (byte[] meta : built.metadata) if (meta != null) {
            need(meta.length <= Long.MAX_VALUE - needed - 15, "The decrypted NSP is too large");
            needed += (meta.length + 15) & ~15L;
        }
        String key = goOn ? key(built) : null;
        long have = goOn ? marked(output, key) : 0, marked = have;
        long more = needed - (goOn ? output.length() : 0);
        if (more > room) throw new NoSpace(more);
        byte[] buf = new byte[1 << 20];
        Pace pace = new Pace();
        MessageDigest sha = Nup.sha256();
        try (RandomAccessFile out = new RandomAccessFile(output, "rw")) {
            // A power cut can leave the length and mark but none of the payload. Do not give those zeros new hashes.
            if (have > blob) {
                out.seek(blob);
                for (long left = have - blob; left > 0; ) {
                    checkStopped(cancelled);
                    int count = (int) Math.min(left, buf.length);
                    out.readFully(buf, 0, count);
                    if (NspCrypto.nonzero(buf, 0, count)) break;
                    left -= count;
                    if (left == 0) have = marked = 0;
                }
            }
            if (out.length() > have) out.setLength(have);
            for (int i = 0; i < built.files; i++) {
                checkStopped(cancelled);
                int rec = fileTable + 0x50 * i;
                long remaining = toc.getLong(rec + 8), offset = toc.getLong(rec + 16);
                toc.putLong(rec + 16, remaining == 0 ? 0 : pos);
                if (remaining > 0) out.seek(pos);
                long at = pos;
                while (remaining > 0) {
                    checkStopped(cancelled);
                    int count = (int) Math.min(buf.length, remaining);
                    if (at < have) {   // there from an earlier run: only read for its hash
                        count = (int) Math.min(count, have - at);
                        out.readFully(buf, 0, count);
                        progress.checked(count);
                    } else {
                        r.read(offset, buf, 0, count);
                        out.write(buf, 0, count);
                        progress.written(count);
                    }
                    at += count;
                    if (goOn && at >= marked + markEvery) mark(output, key, out, marked = at);
                    sha.update(buf, 0, count);
                    pace.did(count);
                    offset += count;
                    remaining -= count;
                    copied += count;
                    progress.accept(restored + copied);
                }
                toc.position(rec + 32);
                toc.put(sha.digest());
                pos = (pos + toc.getLong(rec + 8) + 15) & ~15L;
            }
            for (int i = 0; i < built.metadata.size(); i++) {
                byte[] meta = built.metadata.get(i);
                if (meta == null || meta.length == 0) continue;
                checkStopped(cancelled);
                int record = 0x30 + 0x40 * i;
                toc.putLong(record + 0x20, pos).putInt(record + 0x28, meta.length);
                out.seek(pos);
                out.write(meta);
                pos = (pos + meta.length + 15) & ~15L;
            }
            long size = Math.max(out.length(), blob);
            out.setLength(size);
            ByteBuffer header = ByteBuffer.allocate(0x80).order(ByteOrder.LITTLE_ENDIAN);
            byte[] tocHash = sha.digest(built.toc);
            header.put(new byte[] {'N', 'U', 'P', 1}).putShort((short) 0x80).putShort((short) 1);
            header.putLong(0x80).putLong(toc.capacity()).put(tocHash).putLong(blob).putLong(size).putInt(built.packages.size()).putInt(0);
            header.put(tocHash, 0, 16);
            out.seek(0);
            out.write(header.array());
            out.write(built.toc);
            out.getFD().sync();
        }
    }

    private static final int BASE = Nup.BASE, UPDATE = Nup.UPDATE, ADDON = Nup.ADDON;
}
