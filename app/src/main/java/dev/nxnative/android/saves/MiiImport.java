package dev.nxnative.android.saves;

import dev.nxnative.android.formats.Streams;

import java.io.BufferedInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/** Reads a console Mii database from a file or an exported ZIP, without extracting paths. */
final class MiiImport {
    private static final int STORE_SIZE = 0x44, DATABASE_SIZE = 0x1a98;
    private static final long ZIP_LIMIT = 256L * 1024 * 1024;
    // In CharInfo offset order. Each entry is the source word, bit offset and width.
    private static final int[][] FIELDS = {
        {0, 0, 0}, {5, 8, 4}, {1, 7, 1}, {0, 8, 7}, {0, 16, 7}, {0, 0, 0}, {0, 0, 0},
        {5, 12, 4}, {5, 16, 4}, {5, 20, 4}, {5, 24, 4}, {0, 0, 8}, {0, 24, 7}, {0, 23, 1},
        {2, 8, 6}, {1, 0, 7}, {4, 21, 3}, {4, 13, 3}, {4, 5, 3}, {5, 28, 4}, {2, 24, 5},
        {3, 0, 5}, {1, 8, 7}, {6, 0, 4}, {3, 29, 3}, {6, 4, 4}, {6, 8, 4}, {6, 12, 4},
        {3, 8, 5}, {6, 16, 4}, {3, 16, 5}, {2, 16, 6}, {1, 16, 7}, {6, 20, 4}, {3, 21, 3}, {3, 24, 5},
        {1, 24, 7}, {3, 13, 3}, {3, 5, 3}, {6, 24, 4}, {4, 0, 5},
        {5, 0, 5}, {2, 0, 7}, {2, 29, 3}, {4, 8, 5},
        {0, 15, 1}, {6, 28, 4}, {4, 16, 5}, {4, 24, 5}
    };

    private MiiImport() {}

    static List<byte[]> read(InputStream source) throws IOException {
        BufferedInputStream input = new BufferedInputStream(source);
        input.mark(4);
        int a = input.read(), b = input.read(), c = input.read(), d = input.read();
        input.reset();
        if (a != 'P' || b != 'K' || c != 3 || d != 4)
            return parse(Streams.readUpTo(input, DATABASE_SIZE + 1));

        long skipped = 0;
        byte[] buffer = new byte[8192];
        try (ZipInputStream zip = new ZipInputStream(input)) {
            for (ZipEntry entry; (entry = zip.getNextEntry()) != null; ) {
                String path = entry.getName().replace((char) 92, '/');
                String file = path.substring(path.lastIndexOf('/') + 1);
                if (!entry.isDirectory() && file.equalsIgnoreCase("MiiDatabase.dat")) {
                    byte[] bytes = Streams.readUpTo(zip, DATABASE_SIZE + 1);
                    if (validHeader(bytes)) return parse(bytes);
                    skipped += bytes.length;
                }
                while (skipped <= ZIP_LIMIT) {
                    int n = zip.read(buffer);
                    if (n == -1) break;
                    skipped += n;
                }
                if (skipped > ZIP_LIMIT) throw new IOException("ZIP scan limit exceeded");
            }
        }
        throw new IOException("ZIP has no Mii database");
    }

    private static boolean validHeader(byte[] bytes) {
        if (bytes.length != DATABASE_SIZE) return false;
        int version = DATABASE_SIZE - 4;
        return bytes[0] == 'N' && bytes[1] == 'F' && bytes[2] == 'D' && bytes[3] == 'B'
                && bytes[version] == 1 && (bytes[version + 1] & 0xff) <= MiiStore.MAX;
    }

    private static List<byte[]> parse(byte[] bytes) throws IOException {
        if (!validHeader(bytes)) throw new IOException("Invalid Mii database");
        ByteBuffer data = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        int count = bytes[DATABASE_SIZE - 3] & 0xff;
        List<byte[]> miis = new ArrayList<>();
        for (int slot = 0; slot < count; slot++) {
            int start = 4 + slot * STORE_SIZE;
            byte[] mii = new byte[MiiStore.SIZE];
            System.arraycopy(bytes, start + 0x30, mii, 0, 16);
            boolean hasId = false;
            for (int i = 0; i < 16; i++) hasId |= mii[i] != 0;
            String name = MiiStore.nickname(data, start + 0x1c);
            if (!hasId || name.isEmpty() || MiiStore.index(miis, mii) >= 0) continue;
            MiiStore.rename(mii, name);
            for (int i = 0; i < FIELDS.length; i++) {
                int[] f = FIELDS[i];
                int value = (data.getInt(start + 4 * f[0]) >>> f[1]) & ((1 << f[2]) - 1);
                MiiStore.set(mii, 38 + i, i == 27 ? value + 3 : value);
            }
            miis.add(mii);
        }
        return miis;
    }
}
