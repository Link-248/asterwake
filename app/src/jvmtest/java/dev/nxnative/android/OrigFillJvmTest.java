package dev.nxnative.android;

import java.io.*;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.Random;

public class OrigFillJvmTest {
    private static final String ID = "00112233445566778899aabbccddeeff";
    private static final int SIZE = 4096;

    /** A code segment with repeats, so the LZ4 block has matches as well as literals */
    private static byte[] code() {
        byte[] c = new byte[SIZE];
        new Random(7).nextBytes(c);
        for (int i = 1024; i < 3072; i++) c[i] = c[i - 512];
        return c;
    }

    /** An LZ4 block: greedy matches of 4 bytes or more, the last sequence literals only */
    private static byte[] lz4(byte[] in) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        int lit = 0, i = 0;
        while (i < in.length) {
            int best = 0, bd = 0;
            for (int d = 1; d <= Math.min(i, 65535) && i + 4 <= in.length - 5; d++) {
                int m = 0;
                while (i + m < in.length - 5 && in[i + m] == in[i + m - d]) m++;
                if (m > best) { best = m; bd = d; }
            }
            if (best < 4) { i++; continue; }
            sequence(o, in, lit, i, best, bd);
            i += best;
            lit = i;
        }
        sequence(o, in, lit, in.length, 0, 0);
        return o.toByteArray();
    }

    private static void sequence(ByteArrayOutputStream o, byte[] in, int from, int to, int match, int dist) {
        int lit = to - from, m = match - 4;
        o.write(Math.min(lit, 15) << 4 | (match == 0 ? 0 : Math.min(m, 15)));
        for (int r = lit - 15; lit >= 15; r -= 255) { o.write(Math.min(r, 255)); if (r < 255) break; }
        o.write(in, from, lit);
        if (match == 0) return;
        o.write(dist & 0xff); o.write(dist >> 8);
        for (int r = m - 15; m >= 15; r -= 255) { o.write(Math.min(r, 255)); if (r < 255) break; }
    }

    private static void put32(byte[] b, int o, long v) { for (int i = 0; i < 4; i++) b[o + i] = (byte) (v >> 8 * i); }

    /** An NSO of one code segment (compressed or not) with a SHA-256 in the header */
    private static byte[] nso(byte[] code, String id, boolean compressed) throws Exception {
        byte[] seg = compressed ? lz4(code) : code;
        byte[] n = new byte[0x100 + seg.length];
        n[0] = 'N'; n[1] = 'S'; n[2] = 'O'; n[3] = '0';
        put32(n, 0xc, (compressed ? 1 : 0) | 8);
        put32(n, 0x10, 0x100); put32(n, 0x18, code.length); put32(n, 0x60, seg.length);
        for (int i = 0; i < 16; i++) n[0x40 + i] = (byte) Integer.parseInt(id.substring(2 * i, 2 * i + 2), 16);
        System.arraycopy(MessageDigest.getInstance("SHA-256").digest(code), 0, n, 0xa0, 32);
        System.arraycopy(seg, 0, n, 0x100, seg.length);
        return n;
    }

    private static File pack(byte[] patched, String id) throws IOException {
        File dir = Files.createTempDirectory("origfill-test").toFile();
        Files.write(new File(dir, "main.patched.bin").toPath(), patched);
        Files.write(new File(dir, "main.changed.tsv").toPath(), ("# BUILD_ID\t" + id + "\n0x10\t0x8\n0x400\t0x40\n0xff0\t0x10\n").getBytes("UTF-8"));
        return dir;
    }

    private static boolean refused(File dir, byte[] nso) throws IOException {
        try {
            OrigFill.fill(dir, "main", () -> new ByteArrayInputStream(nso), "main");
            return false;
        } catch (OrigFill.Refused e) {
            return true;
        }
    }

    public static void main(String[] args) throws Exception {
        byte[] code = code();
        int[][] runs = {{0x10, 8}, {0x400, 0x40}, {0xff0, 0x10}};
        ByteArrayOutputStream want = new ByteArrayOutputStream();
        byte[] patched = code.clone();
        for (int[] r : runs) {
            want.write(code, r[0], r[1]);
            Arrays.fill(patched, r[0], r[0] + r[1], (byte) 0xaa);
        }
        for (boolean compressed : new boolean[] {true, false}) {
            File dir = pack(patched, ID);
            byte[] module = nso(code, ID, compressed);
            long n = OrigFill.fill(dir, "main", () -> new ByteArrayInputStream(module), "main");
            assert n == want.size();
            assert Arrays.equals(Files.readAllBytes(new File(dir, "main.orig.bin").toPath()), want.toByteArray());
            assert !new File(dir, "main" + OrigFill.PART).exists();
            assert OrigFill.fill(dir, "main", () -> { throw new IOException("not read"); }, "main") == -1;   // there already: left as it is
        }
        File other = pack(patched, ID);
        assert refused(other, nso(code, "ffeeddccbbaa99887766554433221100", true));   // another build
        byte[] bad = patched.clone();
        bad[0x200] ^= 1;   // outside the runs
        File changed = pack(bad, ID);
        assert refused(changed, nso(code, ID, true));
        byte[] excl = code.clone(), exclPatched = patched.clone();
        put32(excl, 0x300, 0xC85F7D09L); put32(exclPatched, 0x300, 0xC85FFD09L);   // ldxr x9, [x8] → ldaxr (the rewriter's, not in the table)
        File ordered = pack(exclPatched, ID);
        byte[] exclModule = nso(excl, ID, true);
        assert OrigFill.fill(ordered, "main", () -> new ByteArrayInputStream(exclModule), "main") == want.size();
        byte[] notExcl = exclPatched.clone(); put32(code, 0x320, 0x12345678L); put32(notExcl, 0x320, 0x1234D678L);   // bit 15 set on a word that is no exclusive
        System.arraycopy(code, 0x320, excl, 0x320, 4);
        assert refused(pack(notExcl, ID), nso(excl, ID, true));
        for (File d : new File[] {other, changed}) assert !new File(d, "main.orig.bin").exists() && !new File(d, "main" + OrigFill.PART).exists();
        System.out.println("origfill: OK");
    }
}
