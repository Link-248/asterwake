package dev.nxnative.android.formats;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;

/** InputStream.readAllBytes / readNBytes are API 33 on Android (Java 9 methods the platform got with Android 13): the same on Android 12 */
public final class Streams {
    private Streams() {}

    public static byte[] readAll(InputStream in) throws IOException { return readUpTo(in, Integer.MAX_VALUE); }

    /**
     * Writes a file that a rename then puts in place of the current one, and has it on storage first: otherwise a sudden restart can leave the new name with zero
     * bytes at full length and the older content gone (a Pixel's list of waiting games, 2026-12-24)
     */
    public static void writeSynced(java.io.File f, byte[] b) throws IOException {
        try (java.io.FileOutputStream out = new java.io.FileOutputStream(f)) {
            out.write(b);
            out.getFD().sync();
        }
    }

    /** At most max bytes (fewer at the end of the stream), as InputStream.readNBytes(max) */
    public static byte[] readUpTo(InputStream in, int max) throws IOException {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        byte[] b = new byte[8192];
        int left = max;
        while (left > 0) {
            int n = in.read(b, 0, Math.min(b.length, left));
            if (n < 0) break;
            o.write(b, 0, n);
            left -= n;
        }
        return o.toByteArray();
    }
}
