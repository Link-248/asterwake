package dev.nxnative.android;

import android.content.Context;
import java.io.*;
import java.nio.file.Files;
import java.util.zip.*;
import static java.nio.charset.StandardCharsets.UTF_8;

/** CompanionFile.installBundled over a stand-in Context whose assets are a folder (app/tests/test_android_companion.py). */
public class CompanionBundleJvmTest {
    private static final String ID = "010015100B514000";

    static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }

    static void pack(File dir, String version) throws IOException {
        File f = new File(dir, "companions/" + ID + "-WonderDS-" + version + ".dsmod.zip");
        f.getParentFile().mkdirs();
        try (ZipOutputStream zip = new ZipOutputStream(new FileOutputStream(f))) {
            zip.putNextEntry(new ZipEntry("package.json")); zip.write(("{\"title_id\":\"" + ID + "\",\"version\":\"" + version + "\"}").getBytes(UTF_8)); zip.closeEntry();
            zip.putNextEntry(new ZipEntry("dualscreen/manifest.json")); zip.write(("{\"title_id\":\"" + ID + "\",\"min_runtime\":15}").getBytes(UTF_8)); zip.closeEntry();
        }
    }

    static String installed(File data) {
        File dir = CompanionFile.active(new File(data, "companions"), ID);
        return dir == null ? null : CompanionFile.version(dir);
    }

    public static void main(String[] args) throws Exception {
        check("1.0.2".equals(CompanionFile.bundledVersion(ID + "-SuperMarioWonderDS-1.0.2.dsmod.zip")), "the version from a package's name");
        check(CompanionFile.bundledVersion("notes.txt") == null && CompanionFile.bundledVersion("0100-x-1.0.dsmod.zip") == null, "not a package name");
        check(CompanionFile.newer("1.0.10", "1.0.9") && !CompanionFile.newer("1.0.9", "1.0.10"), "numbers by value");
        check(!CompanionFile.newer("1.0", "1.0.0") && !CompanionFile.newer("1.0.0", "1.0"), "a missing part is 0");
        check(CompanionFile.newer("1.1.0", "1.0.3"), "a later minor release");

        File t = Files.createTempDirectory("companion-bundle").toFile();
        try {
            File data = new File(t, "data"), v1 = new File(t, "apk1"), v2 = new File(t, "apk2");
            pack(v1, "1.0.1"); pack(v2, "1.0.2");
            CompanionFile.installBundled(new Context(data, v1));
            check("1.0.1".equals(installed(data)), "none installed: the bundled package is installed");
            CompanionFile.installBundled(new Context(data, v2));
            check("1.0.2".equals(installed(data)), "an older one installed: the newer bundled package replaces it");
            CompanionFile.installBundled(new Context(data, v1));
            check("1.0.2".equals(installed(data)), "a newer one installed (imported): the older bundled package leaves it");
            check(new File(data, "companions").list((d, n) -> n.startsWith(".import-")).length == 0, "no staging folder left");
            CompanionFile.installBundled(new Context(data, new File(t, "none")));
            check("1.0.2".equals(installed(data)), "an APK without packages changes nothing");
        } finally { Mods.deleteTree(t); }
        System.out.println("ok");
    }
}
