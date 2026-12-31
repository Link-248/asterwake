package dev.nxnative.android;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

public final class MiiJvmTest {
    public static void main(String[] args) throws IOException {
        byte[] raw = new byte[0x1a98];
        ByteBuffer wire = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN);
        wire.putInt(0, 0x4244464e);
        wire.putInt(4, 68 | (64 << 8) | (1 << 15) | (90 << 16));
        wire.putInt(8, 7 << 8);
        wire.putInt(4 + 6 * 4, 12 << 12);
        wire.putChar(4 + 0x1c, (char) 0x732b);
        raw[4 + 0x30] = 1;
        raw[raw.length - 4] = 1;
        raw[raw.length - 3] = 1;
        byte[] imported = MiiImport.read(new ByteArrayInputStream(raw)).get(0);
        check(MiiStore.name(imported).equals("猫"));
        check(imported[0] == 1 && imported[49] == 68 && imported[41] == 64 && imported[42] == 90);
        check(imported[60] == 7 && imported[65] == 15 && imported[83] == 1);

        ByteArrayOutputStream buffer = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(buffer)) {
            zip.putNextEntry(new ZipEntry("sysdata/other.dat"));
            zip.write(new byte[40]);
            zip.putNextEntry(new ZipEntry("sysdata/8000000000000030/MiiDatabase.dat"));
            zip.write(raw);
        }
        check(Arrays.equals(imported, MiiImport.read(new ByteArrayInputStream(buffer.toByteArray())).get(0)));
        try {
            MiiImport.read(new ByteArrayInputStream(Arrays.copyOf(raw, raw.length + 1)));
            throw new AssertionError("Overlong database accepted");
        } catch (IOException expected) { }

        byte[] original = MiiStore.create("A");
        byte[] duplicate = MiiStore.duplicate(original, "B");
        File files = new File(args[0]);
        MiiStore.save(files, List.of(original, duplicate, imported));
        List<byte[]> saved = MiiStore.load(files);
        check(MiiStore.index(saved, duplicate) == 1 && MiiStore.index(saved, original) == 0);
        check(Arrays.equals(saved.get(2), imported));
        saved.remove(0);
        MiiStore.save(files, saved);
        check(MiiStore.load(files).size() == 2);
        System.out.println("ok");
    }

    private static void check(boolean expected) {
        if (!expected) throw new AssertionError();
    }
}
