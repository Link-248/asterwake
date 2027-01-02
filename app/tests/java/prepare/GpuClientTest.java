package dev.nxnative.android.prepare;

import android.os.Bundle;
import dev.nxnative.android.library.ComputeProgress;
import dev.nxnative.android.library.GpuCacheLease;
import java.io.File;
import java.nio.*;
import java.nio.file.Files;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;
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

    /** The compiler touches its plan's record while it reads a big library, before there is a count */
    static void planning() throws Exception {
        Compiler c = new Compiler();
        File plan = new File(ComputeProgress.file(c, GpuCacheLease.cacheDirectory(c.getExternalFilesDir(null), c.job.titleId(), c.job.buildKey()), c.job.titleId()) + ".plan");
        StallWatch watch = new StallWatch();
        for (int sec = 0; sec < 1200; sec++) watch.poll(c.job.gpuSeen(), (sec - 1200) * 1000L);
        plan.getParentFile().mkdirs();
        Files.writeString(plan.toPath(), "1");
        android.os.Process.kill = pid -> { throw new AssertionError("a pass that plans was ended"); };
        AtomicBoolean cancel = new AtomicBoolean();
        FutureTask<Result> pass = new FutureTask<>(() -> run(c, c.job, cancel::get, watch));
        Thread worker = new Thread(pass);
        worker.setDaemon(true);
        worker.start();
        await(c.requested);
        Thread.sleep(1500);
        cancel.set(true);
        await(c.unbound);
        c.binder.die();
        assert pass.get(3, TimeUnit.SECONDS).message.indexOf("no progress for") < 0;
    }

    static class Capture {
        Compiler process = new Compiler();
        AtomicBoolean play = new AtomicBoolean();
        AtomicLong clock = new AtomicLong(), observed = new AtomicLong(-1);
        File output;
        FutureTask<Result> run;

        static String required;
        File scratch;
        Capture(File root, String scenario) throws Exception {
            output = new File(root, scenario);
            assert output.mkdir();
            CaptureWatch watch = new CaptureWatch(output, Set.of(required), 0);
            Bundle request = new Bundle();
            request.putString("capture", output.getPath());
            scratch = new File(output, "scratch");
            assert scratch.mkdir();
            request.putString("scratch", scratch.getPath());
            run = new FutureTask<>(() -> run(process, request, play::get, () -> {
                long now = clock.get();
                Result r = watch.poll(now);
                observed.set(now);
                return r;
            }));
            Thread worker = new Thread(run);
            worker.setDaemon(true);
            worker.start();
            await(process.requested);
            tick(0);
        }
        void tick(long ms) throws Exception {
            clock.set(ms);
            long end = System.nanoTime() + TimeUnit.SECONDS.toNanos(2);
            while (observed.get() != ms && System.nanoTime() < end) Thread.sleep(2);
            assert observed.get() == ms;
        }
        Result exit() throws Exception {
            await(process.stop);
            await(process.unbound);
            assert !run.isDone();
            process.binder.die();
            return run.get(2, TimeUnit.SECONDS);
        }
        static String output(File root, int marker) throws Exception {
            byte[] data = new byte[80];
            ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN).putInt(0x19866891).putInt(0x44, data.length);
            data[79] = (byte) marker;
            long hash = 0xcbf29ce484222325L;
            for (byte b : data) hash = (hash ^ (b & 255)) * 0x100000001b3L;
            String name = String.format("%016x.glslc", hash);
            Files.write(new File(root, name).toPath(), data);
            return name;
        }

        static void scenarios() throws Exception {
            File root = new File(".");
            String[] names = new String[6];
            for (int i = 1; i < names.length; i++) names[i] = output(root, i);
            required = names[1];
            Capture idle = new Capture(root, "idle");
            assert new File(idle.output, "required.glslc.partial").createNewFile();
            Files.write(new File(idle.output, required).toPath(), new byte[80]);
            idle.tick(CaptureWatch.IDLE_MS - 1);
            assert idle.process.stop.getCount() == 1;
            idle.tick(CaptureWatch.IDLE_MS);
            assert idle.exit().message.contains("no new compiler output");

            Capture active = new Capture(root, "active");
            for (int ms = 30_000; ms <= CaptureWatch.MAX_MS; ms += 30_000) {
                String other = names[1 + ms / 30_000];
                if (other.equals(required)) other = names[5];
                Files.copy(new File(root, other).toPath(), new File(active.output, other).toPath());
                active.tick(ms);
                if (ms < CaptureWatch.MAX_MS) assert active.process.stop.getCount() == 1;
            }
            assert active.exit().message.contains("time limit");

            // without a list of what is to come: whole only when this start brought something, and then nothing more
            File found = new File(root, "found");
            assert found.mkdir();
            Files.copy(new File(root, names[1]).toPath(), new File(found, names[1]).toPath());
            assert !new CaptureWatch(found, null, 0).poll(CaptureWatch.IDLE_MS).complete;
            CaptureWatch one = new CaptureWatch(found, null, 0), late = new CaptureWatch(found, null, 0);
            Files.copy(new File(root, names[2]).toPath(), new File(found, names[2]).toPath());
            assert one.poll(1000) == null && one.poll(1000 + CaptureWatch.IDLE_MS).complete;
            assert !late.poll(CaptureWatch.MAX_MS).complete;

            Capture preempt = new Capture(root, "preempt");
            AtomicInteger kills = new AtomicInteger();
            android.os.Process.kill = pid -> {
                assert pid == preempt.process.manager.process.pid;
                kills.incrementAndGet();
                preempt.process.binder.die();
            };
            preempt.play.set(true);
            await(preempt.process.stop);
            preempt.play.set(false);
            File tmp = new File(preempt.output, required + ".abCD12");
            assert tmp.createNewFile() && preempt.scratch.isDirectory();
            assert preempt.run.get(3, TimeUnit.SECONDS).cancelled;
            assert kills.get() == 1 && !preempt.scratch.exists() && !tmp.exists();

            Capture complete = new Capture(root, "complete");
            Files.copy(new File(root, required).toPath(), new File(complete.output, required).toPath());
            assert complete.exit().complete;

            Capture crash = new Capture(root, "crash");
            crash.process.binder.die();
            Result failed = crash.run.get(2, TimeUnit.SECONDS);
            assert !failed.complete && !failed.cancelled;

            Capture stalled = new Capture(root, "stalled");
            android.os.Process.kill = pid -> {};
            stalled.tick(CaptureWatch.MAX_MS);
            assert !stalled.run.get(3, TimeUnit.SECONDS).complete && stalled.scratch.isDirectory();
        }
    }

    public static void main(String[] args) throws Exception {
        dev.nxnative.android.base.App.context = new android.app.Application();
        nativeResults();
        stalledCompiler();
        planning();
        replies();
        binding();
        stalls();
        Capture.scenarios();
    }
}
