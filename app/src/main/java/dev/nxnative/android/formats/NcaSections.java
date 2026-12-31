package dev.nxnative.android.formats;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.Arrays;

import dev.nxnative.android.formats.NspCrypto.View;
import static dev.nxnative.android.formats.Nsp.need;
import static dev.nxnative.android.formats.NspCrypto.range;
import static dev.nxnative.android.formats.Nup.u32;
import static dev.nxnative.android.formats.Nup.u64;

/** Random-access storage layers used only while converting a dump. */
final class NcaSections implements Nsp.Layers {
    private static final int NODE = 0x4000;
    private long tableBytes;

    private static int count(byte[] h, int at) throws IOException {
        need(u32(h, at + 16) == 0x52544b42 && u32(h, at + 20) == 1, "Invalid BKTR table header");
        long count = u32(h, at + 24);
        need(count <= Integer.MAX_VALUE, "Too many BKTR entries");
        return (int) count;
    }

    // Index fixed-size records in the entry sets directly, without allocating an object for each one.
    private static final class Table {
        final byte[] nodes;
        final int stride, per, count;
        final long size;

        Table(byte[] nodes, int stride, int count) throws IOException {
            this.nodes = nodes;
            this.stride = stride;
            this.count = count;
            per = (NODE - 16) / stride;
            size = u64(nodes, 8);
            long sets = (count + (long)per - 1) / per;
            need(u32(nodes, 0) == 0 && sets == u32(nodes, 4) && sets <= (NODE - 16) / 8 && size > 0, "Invalid BKTR root");
            for (int i = 0; i < sets; i++) {
                int bucket = (i + 1) * NODE;
                int entries = Math.min(per, count - i * per);
                need(u32(nodes, bucket) == i && u32(nodes, bucket + 4) == entries, "Invalid BKTR bucket header");
                need(u64(nodes, 16 + 8 * i) == start(i * per), "Invalid BKTR bucket offset");
                need(u64(nodes, bucket + 8) == start((i * per) + entries), "Invalid BKTR bucket end");
            }
            need(start(0) == 0, "BKTR table does not start at zero");
            for (int i = 0; i < count; i++) need(start(i) < start(i + 1), "Unordered BKTR offsets");
        }
        int at(int i) { return NODE * (1 + i / per) + 16 + stride * (i % per); }
        long start(int i) { return i == count ? size : u64(nodes, at(i)); }
        long physical(int i) { return u64(nodes, at(i) + 8); }
        int index(long pos) {
            int lo = 0, hi = count;
            while (hi - lo > 1) {
                int mid = (hi + lo) >>> 1;
                if (start(mid) <= pos) lo = mid;
                else hi = mid;
            }
            return lo;
        }
        View mapped(Run reader) {
            return new View(size, (p, b, o, n) -> {
                for (int i = index(p); n > 0; i++) {
                    int take = (int)Math.min(n, start(i + 1) - p);
                    reader.read(i, p - start(i), b, o, take);
                    p += take;
                    o += take;
                    n -= take;
                }
            });
        }
    }
    private interface Run { void read(int i, long delta, byte[] b, int off, int n) throws IOException; }

    private Table table(byte[] h, int at, View source, int stride) throws IOException {
        int count = count(h, at);
        int per = (NODE - 16) / stride;
        long offset = u64(h, at), length = u64(h, at + 8);
        long sets = (count + (long)per - 1) / per;
        long bytes = (sets + 1) * NODE;
        range(offset, length, source.size, "BKTR table");
        need(count > 0 && sets <= (NODE - 16) / 8 && bytes <= length, "Invalid BKTR table size or entry count");
        tableBytes += bytes;
        need(tableBytes <= (64L << 20), "BKTR tables exceed the import memory limit");
        return new Table(Nsp.rd(source, offset, bytes, "BKTR table"), stride, count);
    }

    private static byte[] generation(byte[] iv, int generation) {
        byte[] counter = iv.clone();
        ByteBuffer.wrap(counter).putInt(4, generation);
        return counter;
    }

    @Override public View storage(byte[] h, int fh, View nca, long start, long span,
                                   byte[] key, byte[] iv, View base) throws IOException {
        boolean sparse = NspCrypto.nonzero(h, fh + 0x148, 0x30);
        boolean patch = h[fh + 4] == 4;
        need(patch == NspCrypto.nonzero(h, fh + 0x100, 0x40), "Inconsistent NCA patch information");
        if (sparse) {
            need(!patch, "Combined sparse and patch storage is unsupported");
            int at = fh + 0x148, gen = Nup.u16(h, fh + 0x170);
            long physical = u64(h, fh + 0x168), tableOff = u64(h, at);
            need(gen != 0, "Invalid sparse generation");
            if (count(h, at) == 0) return new View(span, (p, b, o, n) -> Arrays.fill(b, o, o + n, (byte)0));
            need(physical >= 0xc00 && physical <= nca.size, "Invalid sparse physical offset");
            View bytes = nca.slice(physical, nca.size - physical);
            Table map = table(h, at, NspCrypto.decrypted(bytes, key, generation(iv, gen << 16), physical), 20);
            need(map.size <= span, "Sparse map exceeds virtual section");
            for (int i = 0; i < map.count; i++) {
                long type = u32(map.nodes, map.at(i) + 16);
                need(type <= 1, "Invalid sparse storage index");
                if (type == 0) range(map.physical(i), map.start(i + 1) - map.start(i), tableOff, "Sparse extent");
            }
            return map.mapped((i, d, b, o, n) -> {
                if (u32(map.nodes, map.at(i) + 16) == 1) Arrays.fill(b, o, o + n, (byte)0);
                else {
                    bytes.read(map.physical(i) + d, b, o, n);
                    if (key != null) NspCrypto.ctr(key, iv, start + map.start(i) + d, b, o, n);
                }
            });
        }
        View section = nca.slice(start, span);
        View plain = NspCrypto.decrypted(section, key, iv, start);
        if (!patch) return plain;
        need(base != null, "BKTR section has no matching base section");
        long reloc = u64(h, fh + 0x100), sub = u64(h, fh + 0x120);
        Table map = table(h, fh + 0x100, plain, 20);
        Table ctr = table(h, fh + 0x120, plain, 16);
        need(reloc + u64(h, fh + 0x108) == sub && (ctr.size == sub || ctr.size == reloc), "Invalid BKTR table boundaries");
        for (int i = 0; i < ctr.count; i++) need(u32(ctr.nodes, ctr.at(i) + 8) <= 1, "Invalid BKTR encryption flag");
        View changed = ctr.mapped((i, d, b, o, n) -> {
            long p = ctr.start(i) + d;
            section.read(p, b, o, n);
            if (ctr.nodes[ctr.at(i) + 8] == 0)
                NspCrypto.ctr(key, generation(iv, (int)u32(ctr.nodes, ctr.at(i) + 12)), start + p, b, o, n);
        });
        for (int i = 0; i < map.count; i++) {
            long which = u32(map.nodes, map.at(i) + 16);
            need(which <= 1, "Invalid BKTR storage index");
            range(map.physical(i), map.start(i + 1) - map.start(i), which == 0 ? base.size : reloc, "BKTR extent");
        }
        return map.mapped((i, d, b, o, n) -> {
            View src = u32(map.nodes, map.at(i) + 16) == 0 ? base : changed;
            src.read(map.physical(i) + d, b, o, n);
        });
    }

    @Override public View data(byte[] h, int fh, View level) throws IOException {
        if (!NspCrypto.nonzero(h, fh + 0x178, 0x28)) return level;
        Table map = table(h, fh + 0x178, level, 24);
        long limit = u64(h, fh + 0x178);
        for (int i = 0; i < map.count; i++) {
            int at = map.at(i), type = map.nodes[at + 16] & 255;
            long raw = map.start(i + 1) - map.start(i), stored = u32(map.nodes, at + 20);
            if (type == 0) range(map.physical(i), raw, limit, "Uncompressed extent");
            else if (type == 3) {
                range(map.physical(i), stored, limit, "LZ4 block");
                need(raw <= (64 << 20) && stored > 0 && stored <= raw + raw / 255 + 16, "Invalid LZ4 block size");
            } else need(type == 1, "Unknown NCA compression type");
        }
        return map.mapped(new Run() {
            @Override public void read(int i, long d, byte[] b, int o, int n) throws IOException {
                int at = map.at(i), type = map.nodes[at + 16];
                if (type == 0) level.read(map.physical(i) + d, b, o, n);
                else if (type == 1) Arrays.fill(b, o, o + n, (byte)0);
                else {
                    if (cachedMap != map || cachedIndex != i) {
                        cachedBlock = null;
                        cachedMap = null;
                        byte[] src = new byte[(int)u32(map.nodes, at + 20)];
                        level.read(map.physical(i), src, 0, src.length);
                        cachedBlock = Nup.lz4(src, (int)(map.start(i + 1) - map.start(i)), false);
                        cachedMap = map;
                        cachedIndex = i;
                    }
                    System.arraycopy(cachedBlock, (int)d, b, o, n);
                }
            }
        });
    }

    private Table cachedMap;
    private int cachedIndex;
    private byte[] cachedBlock;
}
