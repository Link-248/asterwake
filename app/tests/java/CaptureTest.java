package dev.nxnative.android;

import dev.nxnative.android.prepare.GpuPrepareService;
import java.nio.file.*;
import java.util.Set;

public class CaptureTest {
    static String output(int marker) throws Exception {
        byte[] data = new byte[80];
        java.nio.ByteBuffer.wrap(data).putInt(0x91688619);
        data[0x44] = 80;
        data[79] = (byte) marker;
        long hash = 0xcbf29ce484222325L;
        for (byte b : data) hash = (hash ^ (b & 255)) * 0x100000001b3L;
        String name = "%016x.glslc".formatted(hash);
        Files.write(Path.of(name), data);
        return name;
    }

    public static void main(String[] args) throws Exception {
        String a = output(1), b = output(2);
        Path map = Path.of("shader_map.tsv");
        String row = "vs.bin\t0\tvertex\t0000000000000001\t";
        Files.writeString(map, row + "/glslc_capture/" + a + "#GLSLC@0\n" + row + "/v9/glslc_capture/" + b + "#GLSLC@0\n");
        assert PackService.glslcFiles(map.toFile(), 8).equals(Set.of(a));
        var expected = PackService.glslcFiles(map.toFile(), 9);
        assert expected.equals(Set.of(a, b));
        Path dir = Files.createDirectory(Path.of("capture"));
        Files.copy(Path.of(b), dir.resolve(a));
        var watch = new GpuPrepareService.CaptureWatch(dir.toFile(), expected, 0);
        assert watch.poll(1000) == null;
        Files.copy(Path.of(b), dir.resolve(b));
        assert watch.poll(2000) == null;
        Files.copy(Path.of(a), dir.resolve(a), StandardCopyOption.REPLACE_EXISTING);
        assert watch.poll(3000).complete;
        var discovery = new GpuPrepareService.CaptureWatch(dir.toFile(), null, 0);
        assert discovery.poll(1000) == null;
        String next = output(3);
        Files.copy(Path.of(next), dir.resolve(next));
        assert discovery.poll(5000) == null && discovery.poll(50000).complete;
    }
}
