package dev.nxnative.android.formats;

import java.io.*;
import java.nio.file.Files;
import java.util.Arrays;

public class CopySpaceTest {
    static class Volume extends File {
        long room;
        Volume(File root, String name, long bytes) { super(root, name); room = bytes; }
        public long getUsableSpace() { return CopyPlan.RESERVE + room - length(); }
    }
    public static void main(String[] args) throws Exception {
        File root = new File(".");
        assert CopyPlan.fits(Long.MAX_VALUE, CopyPlan.RESERVE) != null;
        int chunk = 1 << 20;
        byte[] data = new byte[chunk + 1];
        for (long size : new long[]{0, data.length}) {
            Volume f = new Volume(root, "game-" + size, chunk);
            try { new CopyPlan().copy(() -> new ByteArrayInputStream(data), f, size, true, () -> false, n -> {}); throw new AssertionError(size); }
            catch (IOException expected) { assert expected.getMessage().contains("space"); }
            assert f.length() == chunk;
            f.room++;
            long n = new CopyPlan().copy(() -> new ByteArrayInputStream(data), f, size, true, () -> false, wrote -> {});
            assert n == data.length && Arrays.equals(data, Files.readAllBytes(f.toPath()));
        }
    }
}
