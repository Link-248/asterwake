package dev.nxnative.android.formats;

import java.io.IOException;
import java.io.RandomAccessFile;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.function.BooleanSupplier;
import java.util.function.LongConsumer;

import dev.nxnative.android.formats.NspCrypto.View;
import static dev.nxnative.android.formats.Nsp.need;
import static dev.nxnative.android.formats.Nup.u32;
import static dev.nxnative.android.formats.Nup.u64;

/** Restore the NCA ciphertext before verifying its content ID and CNMT hash. */
final class Ncz {
    private static final int HEADER = 0x4000;
    private static final int CHUNK = 128 << 10;

    interface Sink { void write(byte[] b, int n) throws IOException; }
    private static final class ZstdStream {
        static { System.loadLibrary("nximport_zstd"); }
        static native void inflate(View input, long pos, long length, long expected, Sink output) throws IOException;
    }

    private static boolean magic(byte[] b, String word) {
        for (int i = 0; i < word.length(); i++) if (b[i] != word.charAt(i)) return false;
        return true;
    }

    /** The size of the NCA that src restores to, by its table alone (0: no such table; restore says what is wrong) */
    static long size(View src) throws IOException {
        if (src.size < HEADER + 16) return 0;
        byte[] header = Nsp.rd(src, HEADER, 16, "NCZ header");
        long count = u64(header, 8);
        if (!magic(header, "NCZSECTN") || count <= 0 || count > 65536 || src.size < HEADER + 16 + 64 * count) return 0;
        byte[] last = Nsp.rd(src, HEADER + 16 + 64 * (count - 1), 16, "NCZ range table");
        long off = u64(last, 0), size = u64(last, 8);
        return off < 0 || size < 0 || off > (1L << 40) || size > (1L << 40) ? 0 : off + size;
    }

    /** Writes the NCA to output, whose length says how much of it an earlier run left there: blocks go on after it, one long stream is unpacked again from its start */
    static long restore(View src, RandomAccessFile output, MessageDigest hash, long space, BooleanSupplier stopped, Nsp.Progress report, LongConsumer progress) throws IOException {
        byte[] header = Nsp.rd(src, HEADER, 16, "NCZ header");
        long count = u64(header, 8);
        need(magic(header, "NCZSECTN") && count > 0 && count <= 65536, "Invalid NCZ section header");
        byte[] ranges = Nsp.rd(src, HEADER + 16, count * 64, "NCZ range table");
        try {
            long end = 0;
            for (int i = 0; i < ranges.length; i += 64) {
                long off = u64(ranges, i), size = u64(ranges, i + 8), type = u64(ranges, i + 16);
                NspCrypto.range(off, size, Long.MAX_VALUE, "NCZ extent");
                need(size > 0 && (i == 0 || off == end), "Gap or overlap in NCZ ranges");
                need(type == 1 || type >= 3 && type <= 6, "Unsupported NCZ encryption type");
                end = off + size;
            }
            long body = end - HEADER;
            need(body > 0 && end - output.length() <= space, "Invalid NCZ size or insufficient temporary space");
            byte[] prefix = Nsp.rd(src, 0, HEADER, "NCA header");
            long p = HEADER + 16L + ranges.length, unit = 0;
            byte[] block = null;
            if (magic(Nsp.rd(src, p, 8, "NCZ stream"), "NCZBLOCK")) {
                block = Nsp.rd(src, p, 24, "NCZ block header");
                int exp = block[11] & 255;
                need(block[8] == 2 && block[9] == 1 && block[10] == 0 && exp >= 9 && exp <= 32, "Invalid NCZ block format");
                unit = 1L << exp;
            }
            long have = output.length();
            if (have != end) have = block == null || have <= HEADER || have > end ? 0 : HEADER + (have - HEADER) / unit * unit;
            output.setLength(have);
            output.seek(0);
            if (have == 0) {
                output.write(prefix);
                report.unpacked(prefix.length);
                hash.update(prefix);
                have = HEADER;
            } else {
                byte[] kept = new byte[1 << 20];
                for (long at = 0; at < have;) {
                    Nsp.checkStopped(stopped);
                    int n = (int) Math.min(kept.length, have - at);
                    output.readFully(kept, 0, n);
                    hash.update(kept, 0, n);
                    report.checked(n);
                    at += n;
                }
                progress.accept(have);
                if (have == end) return end;
            }
            long first = have;
            Sink sink = new Sink() {
                long position = first;
                int at;
                @Override public void write(byte[] b, int n) throws IOException {
                    Nsp.checkStopped(stopped);
                    int o = 0;
                    while (o < n) {
                        need(at < ranges.length, "NCZ expanded past the final range");
                        long start = u64(ranges, at), end = start + u64(ranges, at + 8);
                        if (position >= end) { at += 64; continue; }
                        int take = (int)Math.min(n - o, (position < start ? start : end) - position);
                        long type = u64(ranges, at + 16);
                        if (position >= start && (type == 3 || type == 4)) {
                            byte[] key = Arrays.copyOfRange(ranges, at + 32, at + 48);
                            try { NspCrypto.ctr(key, Arrays.copyOfRange(ranges, at + 48, at + 56), position, b, o, take); }
                            finally { Arrays.fill(key, (byte)0); }
                        }
                        position += take;
                        o += take;
                    }
                    hash.update(b, 0, n);
                    output.write(b, 0, n);
                    report.unpacked(n);
                    progress.accept(n);
                }
            };
            if (block != null) {
                long blocks = u32(block, 12);
                need(u64(block, 16) == body && blocks == 1 + (body - 1) / unit, "Invalid NCZ block count");
                long table = p + 24;
                NspCrypto.range(table, 4 * blocks, src.size, "NCZ block sizes");
                p = table + 4 * blocks;
                byte[] sizes = new byte[16 << 10], raw = new byte[CHUNK];
                for (long i = 0; i < blocks; i++) {
                    int slot = (int)(i % (sizes.length / 4)) * 4;
                    if (slot == 0) src.read(table + 4 * i, sizes, 0, (int)Math.min(sizes.length, 4 * (blocks - i)));
                    long stored = u32(sizes, slot), expected = Math.min(unit, body - unit * i);
                    NspCrypto.range(p, stored, src.size, "NCZ block");
                    need(stored > 0 && stored <= expected, "Invalid NCZ stored block size");
                    if (HEADER + unit * i + expected <= first) { p += stored; continue; }
                    if (stored == expected) {
                        for (long k = 0; k < stored;) {
                            int n = (int)Math.min(stored - k, raw.length);
                            src.read(p + k, raw, 0, n);
                            sink.write(raw, n);
                            k += n;
                        }
                    } else ZstdStream.inflate(src, p, stored, expected, sink);
                    p += stored;
                }
                need(p == src.size, "Trailing bytes after NCZ blocks");
            } else ZstdStream.inflate(src, p, src.size - p, body, sink);
            need(output.length() == end, "NCZ output size mismatch");
            return end;
        } finally {
            Arrays.fill(ranges, (byte)0);
        }
    }
}
