package dev.nxnative.android.library;

import android.app.Application;
import android.content.Context;
import android.content.pm.PackageManager;
import dev.nxnative.android.base.App;
import dev.nxnative.android.settings.*;
import java.io.File;
import java.nio.file.*;

public class ComputeProgressTest {
    static class Room extends File {
        static long free;
        Room() { super("external"); }
        public long getUsableSpace() { return free; }
    }
    static final Context context = new Application() {
        public File getExternalFilesDir(String type) { return new Room(); }
    };
    static final File cache = GpuCacheLease.cacheDirectory(context.getExternalFilesDir(null), "TITLE", null);
    static final String stamp = "1 1234567890abcdef ";

    public static void main(String[] args) throws Exception {
        App.context = (Application) context;
        Files.createDirectories(cache.toPath());
        AdvancedSettings.set(context, "DM_VK_PARTS", "TITLE", "0");
        cursor();
        AdvancedSettings.set(context, "DM_VK_PARTS", "TITLE", "1");
        saved();
        receipts();
        room();
        interrupted();
    }
    static void cursor() throws Exception {
        File file = new File("cursor");
        assert ComputeProgress.read(file) == null;
        for (String bad : new String[]{"", "2 1234567890abcdef 1 2 0", stamp+"2 1 0", stamp+"1 2 2", stamp+"1 0 0"}) {
            Files.writeString(file.toPath(), bad);
            assert ComputeProgress.read(file) == null;
        }
        Files.writeString(file.toPath(), stamp+"0 0 0");
        assert ComputeProgress.read(file).percent().equals("100%");
        Files.writeString(file.toPath(), stamp+"2900 8092 0");
        assert ComputeProgress.read(file).detail().equals("Building graphics for play · 35% · 2,900 of 8,092 done");
        Files.writeString(file.toPath(), stamp+"2900 8092 0\nlanes32\n");
        assert ComputeProgress.read(file).detail().equals("Building graphics for play · 35% · 2,900 of 8,092 done");
        Files.writeString(file.toPath(), stamp+"2900 8092 0\nlanes32 4100 0\n");
        assert ComputeProgress.read(file).detail().equals("Building graphics for play · 35% · 2,900 of 8,092 done");
        Files.writeString(file.toPath(), stamp+"8091 8092 0");
        assert ComputeProgress.read(file).percent().equals("99%");
        assert ComputeProgress.forBuild(context, "TITLE", null) == null;
        Files.writeString(ComputeProgress.file(context, cache, "TITLE").toPath(), stamp+"100 8092 0");
        ComputeProgress atStart = ComputeProgress.forBuild(context, "TITLE", null);
        assert atStart.done == 100;
        // The start's boot hold went on with the pass: the overlay said "Compute paused, 19%" for a whole session with every compute shader made (Ocarina on Dev 801)
        Files.writeString(ComputeProgress.file(context, cache, "TITLE").toPath(), stamp+"6000 8092 0");
        assert atStart.now(context, "TITLE", null).done == 6000;
        // What was not needed is told apart from what is missing. A record of before the reasons were noted says neither
        Path record = ComputeProgress.file(context, cache, "TITLE").toPath(), left = Path.of(record + ".left");
        Files.writeString(record, stamp+"5999 5999 847");
        ComputeProgress all = ComputeProgress.forBuild(context, "TITLE", null);
        assert all.left == -1 && all.lacks() && all.detail().equals("Graphics preparation · 5,152 built · 847 skipped · 0 waiting");
        Files.writeString(left, "");
        all = ComputeProgress.forBuild(context, "TITLE", null);
        assert !all.lacks() && all.allBuilt() && all.detail().equals("Graphics preparation · 5,152 built · 847 not needed · 0 waiting");
        Files.writeString(left, "000000000000000f -1 r\n0000000000000016 -1 c\n");
        all = ComputeProgress.forBuild(context, "TITLE", null);
        assert all.left == 2 && all.lacks() && !all.allBuilt() && all.detail().equals("Graphics preparation · 5,152 built · 845 not needed · 0 waiting · 2 left out");
        Files.delete(left);
        Files.delete(ComputeProgress.file(context, cache, "TITLE").toPath());
        assert atStart.now(context, "TITLE", null) == atStart;

        Files.writeString(ComputeProgress.file(context, cache, "TITLE").toPath(), stamp+"8092 8092 0");
        assert !ComputeProgress.forBuild(context, "TITLE", null).measures();
    }
    static void saved() throws Exception {
        ComputeProgress.Saved saved = new ComputeProgress.Saved();
        assert saved.advanced(context, "TITLE", null);
        File baseRecord = ComputeProgress.file(context, cache, "TITLE");
        File plan = new File(baseRecord + ".parts"), recipes = new File(baseRecord + ".logged");
        // With no previous cache and no compute shaders, the very first saved part counts.
        Files.delete(baseRecord.toPath());
        ComputeProgress.Saved empty = new ComputeProgress.Saved();
        assert !empty.advanced(context, "TITLE", null);
        Files.writeString(plan.toPath(), stamp+"100 16000 0");
        ComputeProgress.Saved orphan = new ComputeProgress.Saved();
        assert !orphan.advanced(context, "TITLE", null);
        Files.writeString(baseRecord.toPath(), stamp+"0 0 0");
        assert empty.advanced(context, "TITLE", null) : "first parts";
        assert !orphan.advanced(context, "TITLE", null) : "previous parts";
        Files.writeString(baseRecord.toPath(), stamp+"8092 8092 0");
        Files.writeString(plan.toPath(), stamp+"0 20000 0");
        assert !saved.advanced(context, "TITLE", null);
        Files.writeString(plan.toPath(), stamp+"1 20000 0");
        assert saved.advanced(context, "TITLE", null);
        for (String counts : new String[]{"1 20000 0", "3 20000 2", "0 24000 0", "1 24000 0", "broken"}) {
            Files.writeString(plan.toPath(), stamp+counts);
            assert !saved.advanced(context, "TITLE", null) : counts;
        }
        Files.writeString(plan.toPath(), stamp+"2 24000 0");
        assert saved.advanced(context, "TITLE", null);
        Files.writeString(recipes.toPath(), stamp+"1 700 0");

        renewal(baseRecord, plan, recipes, saved);
    }
    static void renewal(File baseRecord, File plan, File recipes, ComputeProgress.Saved saved) throws Exception {
        assert saved.advanced(context, "TITLE", null);
        // Rechecking stored parts can replace an old full record long after compute
        // starts. This can happen even with the same compute cache and plan size.
        for (boolean replace : new boolean[]{false, true}) {
            Files.writeString(baseRecord.toPath(), stamp+"8092 8092 0");
            Files.writeString(plan.toPath(), stamp+"16000 16000 0");
            Files.writeString(recipes.toPath(), stamp+"700 700 0");
            ComputeProgress.Saved renewal = new ComputeProgress.Saved();
            renewal.advanced(context, "TITLE", null);
            if (replace) Files.writeString(baseRecord.toPath(), "1 fedcba0987654321 0 4000 0");
            assert !renewal.advanced(context, "TITLE", null);
            Files.writeString(recipes.toPath(), stamp+"0 700 0");
            assert !renewal.advanced(context, "TITLE", null);
            for (int pass = 1; pass <= 27; pass++) {
                Files.writeString(plan.toPath(), stamp+(pass * 100)+" 16000 0");
                assert renewal.advanced(context, "TITLE", null) == (pass > 1) : "renewal " + pass;
            }
            for (String counts : new String[]{"broken", "0 18000 0", "2700 18000 0", "2800 18000 100", "16000 16000 0", "2700 16000 0"}) {
                Files.writeString(plan.toPath(), stamp+counts);
                assert !renewal.advanced(context, "TITLE", null) : counts;
            }
            Files.writeString(recipes.toPath(), stamp+"1 700 0");
            assert renewal.advanced(context, "TITLE", null);
            assert !renewal.advanced(context, "TITLE", null);
        }
        Files.writeString(baseRecord.toPath(), stamp+"8092 8092 0");
        Files.delete(plan.toPath()); Files.delete(recipes.toPath());
        assert !saved.advanced(context, "TITLE", null);
        // The first launch can replace a previous library's large cursor. A new identity
        // alone earns nothing. New work in the replacement library must count from zero.
        String replacement = "1 fedcba0987654321 ";
        Files.writeString(baseRecord.toPath(), replacement+"0 4000 0");
        assert !saved.advanced(context, "TITLE", null);
        for (int pass = 1; pass <= 27; pass++) {
            Files.writeString(baseRecord.toPath(), replacement+(pass * 100)+" 4000 0");
            assert saved.advanced(context, "TITLE", null) : pass;
        }
        for (String identity : new String[]{stamp, replacement, stamp, replacement}) {
            Files.writeString(baseRecord.toPath(), identity+"2700 4000 0");
            assert !saved.advanced(context, "TITLE", null);
        }
        Files.writeString(baseRecord.toPath(), stamp+"8092 8092 0");

    }
    static void receipts() throws Exception {
        Job published = Jobs.publish("game", "TITLE");
        published.finishGpu(context);
        published.state("done", null, null);
        published.save();
        assert published.homeGpuPass(context);
        Setting.EXTRA_LINES.set(context, "TITLE", "DM_VK_PARTS=0");
        assert !published.homeGpuPass(context) : "requeued a successful pass with parts disabled";
        AdvancedSettings.set(context, "DM_VK_PARTS", "TITLE", null);
        published = Job.read(published.file);
        assert !published.homeGpuPass(context) : "ignored the override after reopening the job";
        PackageManager.info.lastUpdateTime++;
        assert published.homeGpuPass(context) : "an app update still needs a pass";
        PackageManager.info.lastUpdateTime--;
        Files.writeString(ComputeProgress.file(context, cache, "TITLE").toPath(), stamp+"8091 8092 0");
        assert published.homeGpuPass(context) : "unfinished compute work still needs a pass";
        Files.writeString(ComputeProgress.file(context, cache, "TITLE").toPath(), stamp+"8092 8092 0");
        Path global = context.getExternalFilesDir(null).toPath().resolve("env.txt"), local = context.getExternalFilesDir(null).toPath().resolve("env-TITLE.txt");
        Files.writeString(global, "DM_VK_PARTS=1");
        assert !published.homeGpuPass(context);
        Files.writeString(local, "DM_VK_PARTS=1 # build parts");
        assert published.homeGpuPass(context);
        Files.delete(local);
        AdvancedSettings.set(context, "DM_VK_PARTS", "TITLE", "0");
        Setting.EXTRA_LINES.set(context, "TITLE", "DM_VK_PARTS=1");
        Files.delete(global);
        assert published.homeGpuPass(context);
        Setting.EXTRA_LINES.set(context, "TITLE", "");
        AdvancedSettings.set(context, "DM_VK_PARTS", "TITLE", "1");
        Files.writeString(global, "DM_VK_PARTS=1\nDM_VK_PARTS=0 # skip parts");
        assert !published.homeGpuPass(context);
        Files.delete(global);
        assert published.homeGpuPass(context);

    }
    static void room() throws Exception {
        File left = new File(ComputeProgress.file(context, cache, "TITLE") + ".parts"), why = new File(left + ".short");
        Files.writeString(left.toPath(), stamp+"19235 19235 19235"); Room.free = 100L << 30;
        assert ComputeProgress.partsRoom(context, "TITLE", null) == 0 && !ComputeProgress.partsFitNow(context, "TITLE", null);   // the store's own limit: room does not help
        Files.writeString(why.toPath(), "1"); long need = ComputeProgress.partsRoom(context, "TITLE", null);
        assert need > 3L << 30 && need < 4L << 30 : need;
        assert ComputeProgress.partsFitNow(context, "TITLE", null); Room.free = need - 1; assert !ComputeProgress.partsFitNow(context, "TITLE", null);
        // pt_room checks whole MiB. Even one skipped part needs 2049 MiB free before the pass can make progress.
        Files.writeString(left.toPath(), stamp+"50 50 1");
        Room.free = (2049L << 20) - 4096;
        assert !ComputeProgress.partsFitNow(context, "TITLE", null) : "the next pass would skip the same part again";
        Room.free = 2049L << 20;
        assert ComputeProgress.partsFitNow(context, "TITLE", null);
        Files.writeString(left.toPath(), stamp+"19235 19235 0"); assert ComputeProgress.partsRoom(context, "TITLE", null) == 0;   // made since
        Files.delete(why.toPath()); Files.delete(left.toPath());
        // No share until the parts are counted, then one that never falls (Ocarina on the Pixel: 60 %, an hour later 38 %)
        File counting = ComputeProgress.file(context, cache, "TITLE"), laterParts = new File(counting + ".parts"); float last = -1;
        for (int[] r : new int[][]{{100, 5999, -1, 0}, {5999, 5999, -1, 0}, {5999, 5999, 0, 45429}, {5999, 5999, 20000, 45429}, {5999, 5999, 45429, 45429}}) {
            Files.writeString(counting.toPath(), stamp+r[0]+" "+r[1]+" 0"); if (r[2] >= 0) Files.writeString(laterParts.toPath(), stamp+r[2]+" "+r[3]+" 0");
            ComputeProgress p = ComputeProgress.forBuild(context, "TITLE", null);
            assert r[2] < 0 ? p.share() == -1 && !p.percent().contains("%") && !p.detail().contains("%") : p.share() > last && p.percent().contains("%") : p.detail();
            last = p.share();
        }
        assert last == 1;

    }
    static void interrupted() throws Exception {
        Job job = Jobs.publish("renew", "TITLE");
        assert job.publishedPack() && job.homeGpuPass(context);
        job.startGpuRecheck();
        assert job.startGpuAttempt() == 1;
        job.gpuRetry();
        job.save();
        job = Job.read(job.file);
        assert job.startGpuAttempt() == 2;
        job.deferGpuForPlay();
        job.save();
        job = Job.read(job.file);
        assert job.gpuRecheck() && job.interruptedGpuPass() && job.gpuStarts() == 0;
        for (String reason : new String[]{"game", "battery", "thermal", "charger", "timeout", "user", "storage", "refused"}) {
            job.state("paused", reason, null);
            assert job.interruptedGpuPass() == !job.stopped() : reason;
        }
        job.pauseGpuByUser();
        job.save();
        job = Job.read(job.file);
        assert !job.homeGpuPass(context) && job.gpuUserPaused();
        job.resumeGpuByUser();
        assert job.gpuStarts() == 0;
        job.finishGpu(context);
        job.state("done", null, null);
        assert job.gpuComplete() && !job.gpuRecheck() && !job.lostPack();
        assert ComputeProgress.builtOnce(context, job.pack(), "TITLE");
        File record = ComputeProgress.file(context, cache, "TITLE");
        Files.writeString(record.toPath(), stamp+"1 100 0");
        assert ComputeProgress.builtOnce(context, job.pack(), "TITLE") && !ComputeProgress.allBuilt(context, job.pack(), "TITLE");
        Files.writeString(record.toPath(), "1 fedcba0987654321 1 100 0");
        assert !ComputeProgress.builtOnce(context, job.pack(), "TITLE");
        Files.delete(new File(job.pack(), "main.android.key").toPath());
        assert job.lostPack() && !job.publishedPack() && !job.homeGpuPass(context);
        job.state("running", null, null);
        assert !job.lostPack();
    }
}
