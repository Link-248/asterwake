package dev.nxnative.android.library;

import android.content.Context;
import dev.nxnative.android.BuildConfig;
import java.io.*;
import java.nio.file.Files;
import java.util.List;

public class JobFilesTest {
    static File job(String name, String state) throws IOException {
        File f = new File(name + ".json").getAbsoluteFile();
        String json = "{\"format\":2,\"created\":7,\"state\":\"" + state + "\"}";
        Job.of(f, json).save();
        return f;
    }

    static void receipts() throws IOException {
        Context c = new Context();
        File first = job("first", "paused"), next = job("next", "running"), last = job("last", "running");
        Job.remember(c, first);
        Job.remember(c, first);
        assert Job.receipts(c).isEmpty();
        Job.remember(c, next);
        assert Job.receipts(c).equals(List.of(first.getPath()));
        assert Job.remembered(c).equals(next);
        File receipt = Job.completedDir(c).listFiles()[0];
        assert Job.readCompleted(receipt).file.equals(first);
        Files.delete(receipt.toPath());
        job("next", "done");
        Job.remember(c, last);
        assert Job.receipts(c).isEmpty();
        job("last", "failed");
        Job.remember(c, null);
        assert Job.receipts(c).isEmpty();
        Job.remember(c, last);
        Files.delete(last.toPath());
        Job.remember(c, first);
        assert Job.receipts(c).isEmpty();
    }

    static void ownership() throws IOException {
        File file = new File("shared/job.json");
        String data = "/storage/emulated/0/Android/data/";
        String own = data + BuildConfig.APPLICATION_ID + "/files/packs/A";
        for (String key : List.of("pack", "shader_cache", "adopted")) {
            String json = "{\"format\":2,\"" + key + "\":\"" + own + "\"}";
            Job.of(file, json).save();
            assert Job.read(file) != null;
            String foreign = json.replace(own, data + "another.app/files/packs/A");
            try { Job.of(file, foreign).save(); throw new AssertionError(key); }
            catch (IOException e) { assert e.getMessage().contains("another app (another.app)"); }
            assert Files.readString(file.toPath()).contains(own);
            Files.writeString(file.toPath(), foreign);
            try { Job.read(file); throw new AssertionError(key); }
            catch (IOException e) { assert e.getMessage().contains("another app (another.app)"); }
        }
        try {
            Job.queued(new File(data + "another.app/job.json"), "{\"format\":2}");
            throw new AssertionError("accepted a foreign job");
        } catch (IOException e) { assert e.getMessage().contains("Copy the game file"); }
    }

    public static void main(String[] args) throws Exception {
        dev.nxnative.android.base.App.context = new android.app.Application();
        receipts();
        ownership();
    }
}
