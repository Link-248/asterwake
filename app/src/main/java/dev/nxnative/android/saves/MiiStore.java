package dev.nxnative.android.saves;

import dev.nxnative.android.formats.Streams;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.UUID;

/** The editor and the host share one snapshot of the console's 88-byte CharInfo records. */
public final class MiiStore {
    public static final int SIZE = 88, HEADER_SIZE = 12, MAX = 100, NAME_MAX = 10;
    private static final byte[] MAGIC = {'D', 'M', 'M', 'I', 'I', '1', 0, 0};
    private static final int FIRST_FIELD = 38;
    private static final int[] MAX_VALUE = {
        3, 11, 1, 127, 127, 1, 3, 11, 9, 11, 11, 131, 99, 1,
        59, 99, 7, 6, 7, 12, 18, 23, 99, 8, 6, 11, 12, 18,
        17, 8, 18, 35, 99, 8, 6, 18, 99, 5, 5, 8, 16, 19, 99, 7, 20,
        1, 8, 16, 30
    };

    private MiiStore() {}

    static int min(int offset) { return offset == 65 ? 3 : 0; }
    static int max(int offset) { return MAX_VALUE[offset - FIRST_FIELD]; }
    static int get(byte[] mii, int offset) { return mii[offset] & 0xff; }

    static void set(byte[] mii, int offset, int value) {
        mii[offset] = (byte) Math.max(min(offset), Math.min(max(offset), value));
    }

    static String name(byte[] mii) {
        return nickname(ByteBuffer.wrap(mii).order(ByteOrder.LITTLE_ENDIAN), 16);
    }

    static String nickname(ByteBuffer data, int offset) {
        StringBuilder name = new StringBuilder(NAME_MAX);
        for (int i = 0; i < NAME_MAX; i++) {
            char c = data.getChar(offset + 2 * i);
            if (c == 0) break;
            name.append(c);
        }
        return name.toString();
    }

    static void rename(byte[] mii, String name) {
        int end = Math.min(NAME_MAX, name.length());
        if (end > 0 && Character.isHighSurrogate(name.charAt(end - 1))) end--;
        ByteBuffer data = ByteBuffer.wrap(mii).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = 0; i <= NAME_MAX; i++) data.putChar(16 + i * 2, i < end ? name.charAt(i) : 0);
    }

    static byte[] create(String name) {
        byte[] mii = new byte[SIZE];
        // A neutral starting point using the host's original default settings.
        byte[] fields = {
            0, 0, 0, 64, 64, 0, 0, 0, 0, 0, 0, 33, 1, 0,
            2, 8, 4, 3, 4, 2, 12, 6, 1, 4, 3, 6, 2, 10,
            1, 4, 9, 23, 19, 4, 3, 13, 8, 0, 0, 4, 10, 0, 8, 4, 10,
            0, 4, 2, 20
        };
        System.arraycopy(fields, 0, mii, FIRST_FIELD, fields.length);
        return duplicate(mii, name);
    }

    static byte[] duplicate(byte[] source, String name) {
        byte[] mii = source.clone();
        UUID id = UUID.randomUUID();
        ByteBuffer.wrap(mii).putLong(id.getMostSignificantBits()).putLong(id.getLeastSignificantBits());
        rename(mii, name);
        return mii;
    }

    public static File database(File files) { return new File(files, "miis.bin"); }

    static List<byte[]> load(File files) throws IOException {
        File file = database(files);
        List<byte[]> miis = new ArrayList<>();
        if (!file.exists()) return miis;
        if (file.length() > HEADER_SIZE + MAX * SIZE) throw new IOException("Mii database too large");
        ByteBuffer data = ByteBuffer.wrap(Files.readAllBytes(file.toPath())).order(ByteOrder.LITTLE_ENDIAN);
        if (data.remaining() < HEADER_SIZE) throw new IOException("Incomplete Mii database header");
        byte[] magic = new byte[MAGIC.length];
        data.get(magic);
        int count = data.getInt();
        if (!Arrays.equals(magic, MAGIC) || count < 0 || count > MAX || data.remaining() != count * SIZE)
            throw new IOException("Invalid Mii database");
        while (data.hasRemaining()) {
            byte[] mii = new byte[SIZE];
            data.get(mii);
            miis.add(mii);
        }
        return miis;
    }

    static void save(File files, List<byte[]> miis) throws IOException {
        if (miis.size() > MAX) throw new IOException("Too many Miis");
        ByteBuffer data = ByteBuffer.allocate(HEADER_SIZE + miis.size() * SIZE).order(ByteOrder.LITTLE_ENDIAN);
        data.put(MAGIC).putInt(miis.size());
        for (byte[] mii : miis) data.put(mii);
        Path temp = Files.createTempFile(files.toPath(), "miis-", ".tmp");
        try {
            Streams.writeSynced(temp.toFile(), data.array());
            Files.move(temp, database(files).toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(temp);
        }
    }

    static int index(List<byte[]> miis, byte[] mii) {
        for (int i = 0; i < miis.size(); i++) {
            byte[] entry = miis.get(i);
            int j = 0;
            while (j < 16 && entry[j] == mii[j]) j++;
            if (j == 16) return i;
        }
        return -1;
    }
}
