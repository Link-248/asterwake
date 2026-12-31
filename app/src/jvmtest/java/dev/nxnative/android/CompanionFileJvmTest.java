package dev.nxnative.android;

import java.io.*;
import java.nio.file.Files;
import java.util.zip.*;
import static java.nio.charset.StandardCharsets.UTF_8;

public class CompanionFileJvmTest {
    private static final String ID = "010000000000AB00";
    private static byte[] archive(String version, String id, int minimum, String extra) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(bytes)) {
            entry(zip, "package.json", "{\"title_id\":\"" + ID + "\",\"version\":\"" + version + "\"}");
            entry(zip, "dualscreen/manifest.json", "{\"title_id\":\"" + id + "\",\"min_runtime\":" + minimum + "}");
            if (extra != null) entry(zip, extra, "fixture");
        }
        return bytes.toByteArray();
    }
    private static void entry(ZipOutputStream zip, String name, String data) throws IOException {
        zip.putNextEntry(new ZipEntry(name)); zip.write(data.getBytes(UTF_8)); zip.closeEntry();
    }
    private static void install(File root, byte[] zip) throws Exception {
        CompanionFile.read(root, new ByteArrayInputStream(zip), "fixture.dsmod.zip").install(root);
    }
    public static void main(String[] args) throws Exception {
        File root = Files.createTempDirectory("companion-test").toFile();
        try {
            assert CompanionFile.active(root, ID) == null;
            install(root, archive("1.0", ID, 25, null));
            File first = CompanionFile.active(root, ID);
            assert first != null && CompanionFile.version(first).equals("1.0");
            for (byte[] invalid : new byte[][]{archive("2", ID, 26, null), archive("2", "010000000000BB00", 25, null),
                    archive("2", ID, 25, "../outside"), archive("..", ID, 25, null)}) {
                try { install(root, invalid); throw new AssertionError(); } catch (IOException expected) { }
                assert first.equals(CompanionFile.active(root, ID));
                assert root.list().length == 1;
            }
            install(root, archive("2", ID, 25, null));
            assert CompanionFile.version(CompanionFile.active(root, ID)).equals("2");
            install(root, archive("1.0", ID, 25, "dualscreen/art"));
            assert new File(CompanionFile.active(root, ID), "dualscreen/art").isFile();
            assert first.isDirectory() && !new File(first, "dualscreen/art").exists();
        } finally { Mods.deleteTree(root); }
        System.out.println("companion import: OK");
    }
}
