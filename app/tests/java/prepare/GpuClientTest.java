package dev.nxnative.android.prepare;

import java.io.File;
import java.nio.file.Files;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicBoolean;
import static dev.nxnative.android.prepare.Compiler.await;
import static dev.nxnative.android.prepare.GpuPrepareService.*;

public class GpuClientTest {
    static FutureTask<Result> start(Compiler c, AtomicBoolean cancel) {
        FutureTask<Result> f = new FutureTask<>(() -> run(c, c.job, cancel::get));
        Thread worker = new Thread(f);
        worker.setDaemon(true);
        worker.start();
        return f;
    }

    static void nativeResults() {
        for (int code : new int[]{0, 1, -3, -28}) {
            android.os.Bundle data = new android.os.Bundle();
            String expected = switch (code) {
                case 0 -> "complete";
                case 1 -> "again";
                case -28 -> "storage";
                default -> "failed";
            };
            assert importOutcome(data, code).equals(expected);
            assert data.getInt("nativeError") == Math.min(0, code);
        }
        assert importFailure(new android.os.Bundle(), 1).equals("failed") : "log failure is not a retry";
    }

    static void replies() throws Exception {
        for (String mode : List.of("complete", "busy", "failed", "again", "storage", "cancel")) {
            Compiler c = new Compiler();
            AtomicBoolean cancel = new AtomicBoolean();
            FutureTask<Result> f = start(c, cancel);
            await(c.requested);
            if (mode.equals("cancel")) cancel.set(true);
            else c.finish(mode);
            await(c.stop);
            await(c.unbound);
            assert !f.isDone() : "finished before compiler exit";
            cancel.set(false);
            c.binder.die();
            Result r = f.get(3, TimeUnit.SECONDS);
            assert !r.disconnected && c.job.gpuLossStart() == 0;
            assert r.complete == mode.equals("complete");
            if (r.complete) assert r.message.equals("compiled");
            assert r.cancelled == (mode.equals("busy") || mode.equals("cancel"));
            assert r.again == mode.equals("again");
            assert r.storageFull == mode.equals("storage");
            assert c.job.json().contains("\"gpu_error\":-28") == (mode.equals("failed") || mode.equals("storage"));
        }
    }

    static void binding() throws Exception {
        Compiler c = new Compiler();
        FutureTask<Result> f = start(c, new AtomicBoolean());
        await(c.requested);
        c.binder.die();
        Result r = f.get(3, TimeUnit.SECONDS);
        assert !r.cancelled && !r.complete && r.again && r.disconnected;
        assert r.message.contains("process exited before returning a result") && r.message.contains("job/logs/gpu.log");
        assert c.job.gpuLossStart() > 0 && c.job.gpuLossEnd() >= c.job.gpuLossStart();
        await(c.unbound);

        for (String mode : List.of("null", "refused")) {
            c = new Compiler();
            c.mode = mode;
            r = start(c, new AtomicBoolean()).get(3, TimeUnit.SECONDS);
            await(c.unbound);
            assert !r.again && r.message.contains(mode.equals("null") ? "empty binding" : "could not bind");
            assert c.job.gpuLossStart() == 0;
        }
        c = new Compiler();
        c.mode = "delayed";
        AtomicBoolean cancel = new AtomicBoolean();
        f = start(c, cancel);
        var late = c.delayed.poll(3, TimeUnit.SECONDS);
        assert late != null;
        cancel.set(true);
        await(c.unbound);
        assert f.get(3, TimeUnit.SECONDS).cancelled;
        late.onServiceConnected(null, c.binder);
        assert c.requested.getCount() == 1;
        c = new Compiler();
        assert start(c, new AtomicBoolean(true)).get(3, TimeUnit.SECONDS).cancelled;
        assert c.unbound.getCount() == 1 && c.requested.getCount() == 1;
    }

    static void stalls() throws Exception {
        StallWatch watch = new StallWatch();
        long at = 0;
        for (int progress = 0; progress < 2; progress++) {
            Map<Integer,Integer> steps = new TreeMap<>();
            for (int seconds = 0; seconds <= 1210; seconds++) {
                int step = watch.poll(progress, at += 1000);
                if (step != 0) steps.put(seconds, step);
            }
            assert steps.equals(Map.of(300, 300000, 1200, 1200000)) : steps;
        }
        watch.poll(3, 0);
        assert watch.poll(3, 7200000) == 0 : "phone was frozen";
        File task = new File("task"), thread = new File(task, "7");
        assert thread.mkdirs();
        Files.writeString(new File(thread, "stat").toPath(), "7 (nx) gpu) R 1 1 0 0 -1 0 0 0 0 0 4100 100 0 0");
        assert threads(task).equals("nx) gpu R 42") && threads(new File(task, "none")).equals("not readable");
    }

    static void stalledCompiler() throws Exception {
        Compiler c = new Compiler();
        StallWatch watch = new StallWatch();
        for (int sec = 0; sec < 1200; sec++) watch.poll(c.job.gpuSeen(), (sec - 1200) * 1000L);
        android.os.Process.kill = pid -> {
            assert pid == c.manager.process.pid;
            c.binder.die();
        };
        FutureTask<Result> pass = new FutureTask<>(() -> run(c, c.job, () -> false, watch));
        Thread worker = new Thread(pass);
        worker.setDaemon(true);
        worker.start();
        Result result = pass.get(3, TimeUnit.SECONDS);
        assert result.disconnected && result.again && result.message.contains("no progress for");
        assert c.job.gpuLossStart() > 0;
    }

    public static void main(String[] args) throws Exception {
        nativeResults();
        stalledCompiler();
        replies();
        binding();
        stalls();
    }
}
