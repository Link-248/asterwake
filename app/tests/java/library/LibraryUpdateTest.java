package dev.nxnative.android.library;

import android.app.Application;
import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.base.App;

import java.io.*;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import static java.nio.charset.StandardCharsets.US_ASCII;

public class LibraryUpdateTest {
    static final String title = "A".repeat(16);
    static final File job = new File("job.json"), pack = new File("pack");

    // One complete module. The old and new libraries differ only by version.
    static File library(String version) throws IOException {
        File file = new File(pack, "shaders/v-" + version + "/dmsh_vk.lib");
        Files.createDirectories(file.getParentFile().toPath());
        ByteBuffer b = ByteBuffer.allocate(232).order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(ShaderLibs.MAGIC).putInt(ShaderLibs.VERSION);
        b.position(24).put(version.getBytes(US_ASCII));
        b.position(40).put(title.getBytes(US_ASCII));
        b.position(56).put("123456abcdef".getBytes(US_ASCII));
        b.position(72).putInt(1).putInt(128).putInt(0).putInt(192).putInt(1).putInt(192).putLong(208).putLong(24);
        b.position(116).put(BuildConfig.NX_DMSH_VK_ABI.getBytes(US_ASCII));
        b.putLong(128, 1).put(145, (byte) 1).putInt(196, 20).putInt(200, 20);
        Files.write(file.toPath(), b.array());
        return file;
    }

    static File choose() {
        return PackCheck.olderWhileBuilding(App.context, pack, new File("game"), title);
    }

    static File update(boolean published, long created, String fields) throws IOException {
        StringBuilder steps = new StringBuilder();
        if (published) for (String name : Job.STEPS) {
            if (steps.length() > 0) steps.append(',');
            steps.append('"').append(name).append("\":{\"state\":\"done\"}");
        }
        Files.writeString(job.toPath(), """
                {"format":2,"pack":"pack","title_id":"%s","created":%d,"steps":{%s},%s}
                """.formatted(title, created, steps, fields));
        return choose();
    }

    public static void main(String[] args) throws Exception {
        BuildConfig.NX_PROFILES = title + "\tFixture\t1\tunknown\t0";
        App.context = new Application();
        File current = library(BuildConfig.NX_DMSH_VK_CHAIN);
        File old = library("0".repeat(12));
        String paused = "\"state\":\"paused\"";
        assert Pack.libraryProblem(pack, title) == null && old.equals(Pack.olderLibrary(pack, title));
        assert choose() == null;
        Job.remember(App.context, job);
        // A completed pass allows Play to use the previous version during replacement.
        File dir = GpuCacheLease.cacheDirectory(App.context.getExternalFilesDir(null), title, null);
        Files.createDirectories(dir.toPath());
        File record = ComputeProgress.file(App.context, dir, title);
        for (String suffix : new String[]{"", ".parts"})
            Files.writeString(new File(record + suffix).toPath(), "1 1234567890abcdef 2 2 0\n");
        long had = current.lastModified();
        assert update(false, had, paused) == null;
        assert update(true, had, paused) == null;
        assert update(false, 1, paused) == null;
        assert old.equals(update(true, 1, paused));
        Files.delete(record.toPath());
        assert update(true, 1, paused) == null;
        String built = ",\"old_built\":\"" + old.getParentFile().getName() + "\"";
        assert old.equals(update(true, 1, paused + built));
        assert old.equals(update(true, had, paused + built + ",\"shader_cache\":\"kept\""));
        assert update(true, 1, paused + ",\"old_built\":\"v-other\"") == null;
        assert update(true, 1, paused + built + ",\"gpu_complete\":true") == null;
        assert update(true, 1, paused + built + ",\"gpu_recheck\":true") == null;
        assert update(true, 1, "\"state\":\"failed\"" + built) == null;
        Files.delete(current.toPath());
        assert update(true, 1, paused + built) == null;
    }
}
