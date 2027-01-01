package dev.nxnative.android.prepare;

import android.os.Bundle;
import java.io.File;
import java.nio.*;
import java.nio.file.Files;
import java.util.Set;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;
import static dev.nxnative.android.prepare.Compiler.await;
import static dev.nxnative.android.prepare.GpuPrepareService.*;

public class CaptureTest {
    Compiler process = new Compiler();
    AtomicBoolean play = new AtomicBoolean();
    AtomicLong clock = new AtomicLong(), observed = new AtomicLong(-1);
    File output;
    FutureTask<Result> run;

    static String required;
    File scratch;
    CaptureTest(File root, String scenario) throws Exception {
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

    public static void main(String[] args) throws Exception {
        File root = new File(".");
        args = new String[6];
        for (int i = 1; i < args.length; i++) args[i] = output(root, i);
        required = args[1];
        CaptureTest idle = new CaptureTest(root, "idle");
        assert new File(idle.output, "required.glslc.partial").createNewFile();
        Files.write(new File(idle.output, required).toPath(), new byte[80]);
        idle.tick(CaptureWatch.IDLE_MS - 1);
        assert idle.process.stop.getCount() == 1;
        idle.tick(CaptureWatch.IDLE_MS);
        assert idle.exit().message.contains("no new compiler output");

        CaptureTest active = new CaptureTest(root, "active");
        for (int ms = 30_000; ms <= CaptureWatch.MAX_MS; ms += 30_000) {
            String other = args[1 + ms / 30_000];
            if (other.equals(required)) other = args[5];
            Files.copy(new File(root, other).toPath(), new File(active.output, other).toPath());
            active.tick(ms);
            if (ms < CaptureWatch.MAX_MS) assert active.process.stop.getCount() == 1;
        }
        assert active.exit().message.contains("time limit");

        // without a list of what is to come: whole only when this start brought something, and then nothing more
        File found = new File(root, "found");
        assert found.mkdir();
        Files.copy(new File(root, args[1]).toPath(), new File(found, args[1]).toPath());
        assert !new CaptureWatch(found, null, 0).poll(CaptureWatch.IDLE_MS).complete;
        CaptureWatch one = new CaptureWatch(found, null, 0), late = new CaptureWatch(found, null, 0);
        Files.copy(new File(root, args[2]).toPath(), new File(found, args[2]).toPath());
        assert one.poll(1000) == null && one.poll(1000 + CaptureWatch.IDLE_MS).complete;
        assert !late.poll(CaptureWatch.MAX_MS).complete;

        CaptureTest preempt = new CaptureTest(root, "preempt");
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

        CaptureTest complete = new CaptureTest(root, "complete");
        Files.copy(new File(root, required).toPath(), new File(complete.output, required).toPath());
        assert complete.exit().complete;

        CaptureTest crash = new CaptureTest(root, "crash");
        crash.process.binder.die();
        Result failed = crash.run.get(2, TimeUnit.SECONDS);
        assert !failed.complete && !failed.cancelled;

        CaptureTest stalled = new CaptureTest(root, "stalled");
        android.os.Process.kill = pid -> {};
        stalled.tick(CaptureWatch.MAX_MS);
        assert !stalled.run.get(3, TimeUnit.SECONDS).complete && stalled.scratch.isDirectory();
    }
}
