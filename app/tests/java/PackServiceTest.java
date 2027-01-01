package dev.nxnative.android;

import android.app.Application;
import android.content.Intent;
import android.os.SystemClock;
import dev.nxnative.android.base.App;
import dev.nxnative.android.library.*;
import java.nio.file.Files;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import static dev.nxnative.android.PackService.*;

public class PackServiceTest {
    static final PackService service = new PackService();

    static Intent intent(String action, Job j) {
        return new Intent(action).setIdentifier(identifier(j)).putExtra(EXTRA_JOB, j.file.getPath());
    }

    static void queue() throws Exception {
        Job a = Jobs.publish("a", "A"), b = Jobs.publish("b", "B"), c = Jobs.publish("c", "C");
        String first = a.file.getPath(), second = b.file.getPath(), third = c.file.getPath();
        c.automatic(true);
        c.save();
        PrepareQueue.write(PrepareLine.queueFile(service), List.of(second, third), first,
                path -> path.equals(second) ? b.json() : path.equals(first) ? a.json() : c.json(), true);
        assert joinsChargingQueue(service, c, false) && joinsChargingQueue(service, a, true);
        assert !joinsChargingQueue(service, a, false);
        service.start(intent(ACTION_QUEUE_FIRST, c));
        assert service.stopped && service.stops.equals(List.of(1));
        assert PrepareLine.queued(service).equals(List.of(third, second)) && !Job.read(c.file).automatic();
        assert PrepareLine.awaitingCharge(service) && PrepareLine.active(service).equals(first);
        service.start(intent(ACTION_CANCEL_QUEUED, c).setIdentifier(identifier(b)));
        assert PrepareLine.queued(service).size() == 2;
        service.start(intent(ACTION_CANCEL_QUEUED, c));
        assert PrepareLine.queued(service).equals(List.of(second));
        Files.delete(b.file.toPath());
        assert queuedJob(service, second).sameRequest(b);
        service.start(new Intent(ACTION_DROP).putExtra(EXTRA_PACK, b.pack().getPath()).putExtra(EXTRA_DUMP, b.dump().getPath()));
        assert PrepareLine.queued(service).isEmpty() && first.equals(PrepareLine.active(service));
        service.start(intent(ACTION_PAUSE, a).setIdentifier(identifier(b)));
        assert Job.read(a.file).state().equals("running");
        service.start(new Intent(ACTION_DROP).putExtra(EXTRA_DUMP, a.dump().getPath()).putExtra(EXTRA_PACK, "elsewhere"));
        assert PrepareLine.active(service) == null;
    }

    // Stand in for a worker blocked in a long native operation.
    static void renewal() throws Exception {
        var field = PackService.class.getDeclaredField("worker");
        field.setAccessible(true);
        CountDownLatch release = new CountDownLatch(1);
        Thread worker = new Thread(() -> {
            try { release.await(); } catch (InterruptedException e) { throw new AssertionError(e); }
        });
        field.set(service, worker);
        worker.start();
        var wake = service.power.lock;
        wake.acquire(1000);
        try {
            long first = wake.expires;
            SystemClock.advance(499);
            assert wake.expires == first;
            SystemClock.advance(1);
            assert wake.expires > first;
            wake.release();
            SystemClock.advance(500);
            assert !wake.isHeld();
        } finally {
            release.countDown();
            worker.join();
        }
        wake.acquire(1000);
        SystemClock.advance(1000);
        assert !wake.isHeld();
        service.onDestroy();
        assert !busy();
    }

    static void charging() {
        var jobs = new ChargingPrepare();
        var first = new android.app.job.JobParameters(1);
        var second = new android.app.job.JobParameters(2);
        assert jobs.onStartJob(first) && !jobs.onStartJob(second);
        var old = jobs.connections.get(0);
        assert !jobs.onStopJob(second) && jobs.connections.contains(old);
        assert !jobs.onStopJob(first) && jobs.connections.isEmpty();
        assert jobs.scheduler.pending.id() == 2 && jobs.scheduler.pending.charging() && jobs.scheduler.pending.delay() == 60000;
        assert jobs.onStartJob(second);
        old.onServiceConnected(null, null);
        assert jobs.connections.size() == 1 && jobs.finished == null;
        jobs.connections.get(0).onServiceConnected(null, null);
        assert jobs.finished == second && jobs.connections.isEmpty();
    }

    static void attempts() throws Exception {
        for (String step : List.of("split", "shaders")) {
            Job j = Jobs.create(step, "A");
            j.start(step);
            j.stepProgress(step, 8000, 20000, "translate");
            j.lowMemory(step);
            j.save();
            j = Job.read(j.file);
            assert j.start(step) == 2;
            j.crash(step, "lost");
            j.stepProgress(step, 8399, 20000, "translate");
            assert j.starts(step) == 2;
            j.stepProgress(step, 8400, 20000, "translate");
            assert j.starts(step) == 1 && j.crash(step) == null;
            j.endedAll();
            assert j.starts(step) == 0 && j.memoryLimited(step);
            j.stepState(step, "done");
            assert !j.memoryLimited(step);
        }
    }

    public static void main(String[] args) throws Exception {
        App.context = new Application();
        SystemClock.freeze();
        queue();
        attempts();
        charging();
        renewal();
    }
}
