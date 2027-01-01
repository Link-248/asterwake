package dev.nxnative.android.library;

import android.os.StatFs;
import java.io.*;
import java.nio.file.Files;
import java.util.*;

public class PreparationStorageTest {
    static void destinations() throws Exception {
        List<File> volumes = new ArrayList<>();
        for (String dir : List.of("work", "pack", "external", "private", "cache", "override")) {
            File volume = new File(dir).getAbsoluteFile();
            Files.createDirectories(volume.toPath());
            volumes.add(volume);
        }
        File[] paths = volumes.stream().map(d -> new File(d, "new/game")).toArray(File[]::new);
        for (File volume : volumes) {
            StatFs.space.put(volume.getPath(), DumpCheck.NEED_BYTES - 1);
            DumpCheck.Result r = new DumpCheck.Result();
            assert DumpCheck.room(r, true, paths).contains(volume.getPath());
            assert DumpCheck.room(r, false, paths) == null && r.free == DumpCheck.NEED_BYTES - 1;
            StatFs.space.put(volume.getPath(), DumpCheck.NEED_BYTES);
            assert DumpCheck.room(r, true, paths) == null;
        }
    }

    static void writes() throws Exception {
        Job job = Jobs.publish("job", "A");
        String path = job.file.getPath();
        File queue = new File("queue").getAbsoluteFile();
        PrepareQueue.write(queue, List.of(path), null, p -> job.json());
        Files.createDirectory(new File(queue + ".tmp").toPath());
        Files.createDirectory(new File(path + ".tmp").toPath());
        job.state("paused", "storage", null);
        try { job.save(); throw new AssertionError(); } catch (IOException expected) {}
        try { PrepareQueue.write(queue, List.of(), path); throw new AssertionError(); } catch (IOException expected) {}
        assert Job.read(job.file).state().equals("running");
        var line = PrepareQueue.read(queue);
        assert line.equals(List.of("", path));
        String request = PrepareQueue.request(line, path);
        Files.delete(job.file.toPath());
        assert Job.queued(job.file, request).next() == -1;
        Files.delete(new File(job.pack(), "main.android.key").toPath());
        assert Job.queued(job.file, request).next() == 0;
        Files.delete(new File(path + ".tmp").toPath());
        job.state("done", null, null);
        job.save();
        assert Job.queued(job.file, request).state().equals("done");
        Jobs.publish("job", "B");
        try { Job.queued(job.file, request); throw new AssertionError(); }
        catch (IOException e) { assert e.getMessage().contains("different preparation"); }
    }

    public static void main(String[] args) throws Exception {
        destinations();
        writes();
    }
}
