package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import java.io.File;
import java.nio.file.Files;
import org.json.JSONObject;

/** A request with a real work directory and checkpoint. */
public final class Jobs {
    public static Job create(String folder, String id) throws Exception {
        File dir = new File(folder).getAbsoluteFile();
        File work = new File(dir, "work");
        JSONObject fields = new JSONObject().put("format", 2).put("created", 7).put("apk", Job.apk())
                .put("title_id", id).put("name", folder).put("version", 1).put("state", "running")
                .put("dump", new File(dir, "dump").getPath()).put("work", work.getPath()).put("pack", new File(dir, "pack").getPath());
        Job job = Job.of(Job.fileOf(work), fields.toString());
        job.save();
        return job;
    }
    public static Job publish(String folder, String id) throws Exception {
        Job job = create(folder, id);
        File pack = job.pack();
        File lib = new File(pack, "shaders/v-" + BuildConfig.NX_DMSH_VK_CHAIN + "/dmsh_vk.lib");
        Files.createDirectories(lib.getParentFile().toPath());
        Files.writeString(lib.toPath(), "library");
        Files.writeString(new File(pack, "main.patched.bin").toPath(), "module");
        Files.writeString(new File(pack, "main.android.key").toPath(), "ready");
        Files.writeString(new File(pack, "pack.tsv").toPath(),
                "format\t1\ntarget\tandroid\ntitle_id\t" + id + "\nname\tGame\nversion\t1\nromfs\tromfs\nmodules\tmain\n");
        for (String step : Job.STEPS) job.stepState(step, "done");
        job.save();
        return job;
    }
}
