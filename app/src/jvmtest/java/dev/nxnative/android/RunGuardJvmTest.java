package dev.nxnative.android;

import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import dev.nxnative.android.base.RunGuard;

/** RunGuard on the JVM, driven by app/tests/test_android_gametask.py: prints "ok &lt;n&gt;" when every check holds, else the first failure (exit 1) */
public final class RunGuardJvmTest {
    private static int n;

    private static void check(boolean ok, String what) {
        if (!ok) { System.out.println("FAIL " + what); System.exit(1); }
        n++;
    }

    private static void end(boolean timeout) throws InterruptedException {
        CompletableFuture<Void> record = new CompletableFuture<>();
        AtomicReference<Runnable> alarm = new AtomicReference<>();
        CountDownLatch entered = new CountDownLatch(1), release = new CountDownLatch(1), ended = new CountDownLatch(1);
        AtomicInteger stops = new AtomicInteger();
        AtomicReference<Thread> worker = new AtomicReference<>();
        RunGuard.saveBeforeEnd(record, () -> {
            worker.set(Thread.currentThread());
            entered.countDown();
            try { if (!release.await(5, TimeUnit.SECONDS)) throw new AssertionError("caller still blocked"); } catch (InterruptedException e) { throw new AssertionError(e); }
        }, () -> { stops.incrementAndGet(); ended.countDown(); }, (r, ms) -> {
            check(ms == 3000, "keep the existing cache-save time");
            alarm.set(r);
        });
        check(alarm.get() == null && entered.getCount() == 1, "wait for the exit record before saving");
        record.complete(null);
        check(entered.await(2, TimeUnit.SECONDS) && worker.get() != Thread.currentThread(), "save is off the calling thread");
        check(stops.get() == 0, "never stop during the save before its deadline");
        if (timeout) { alarm.get().run(); check(stops.get() == 1, "deadline ends a stuck save"); }
        release.countDown();
        check(ended.await(2, TimeUnit.SECONDS), "a completed save ends the run");
        worker.get().join(2000);
        alarm.get().run();
        check(!worker.get().isAlive() && stops.get() == 1, "end only once in either order");
    }

    public static void main(String[] a) throws InterruptedException {
        end(false);
        end(true);
        check(!RunGuard.otherRunning(false, null, "0100000000010000"), "no host: a start");
        check(!RunGuard.otherRunning(false, "0100000000010000", "0100000000020000"), "a host that is not running: a start");
        check(!RunGuard.otherRunning(true, "0100000000010000", "0100000000010000"), "the same game: attach");
        check(RunGuard.otherRunning(true, "0100000000010000", "0100000000020000"), "another game while one runs: stop it first");
        check(RunGuard.otherRunning(true, "0100000000010000", null), "an intent without a title while one runs: the running game");
        check(!RunGuard.otherRunning(true, null, "0100000000020000"), "running but no title known: as before");
        check(RunGuard.startsGame(false, false, false, false), "a new launch starts a run");
        check(RunGuard.startsGame(false, true, true, false), "restore during accelerator helper starts a run");
        check(RunGuard.startsGame(false, true, false, true), "restore during accelerator setup starts a run");
        check(!RunGuard.startsGame(false, true, false, false), "restoring a dead game keeps its exit record");
        check(!RunGuard.startsGame(true, true, true, true) && !RunGuard.startsGame(true, false, false, false), "attach keeps the running game");
        check(RunGuard.endsProcess(true, false), "finished: the process ends");
        check(!RunGuard.endsProcess(true, true), "finished for a configuration change: recreated");
        check(RunGuard.nextProgram(2, 0, false) == 2 && RunGuard.nextProgram(0, 2, true) == 0, "ExecuteProgram: the program asked for");
        check(RunGuard.nextProgram(RunGuard.RESTART, 2, false) == 2 && RunGuard.nextProgram(RunGuard.RESTART, 0, true) == 0, "a restart: the same program");
        check(RunGuard.nextProgram(RunGuard.ENDED, 2, true) == 0, "a game that a collection's menu started ended: the menu again");
        check(RunGuard.nextProgram(RunGuard.ENDED, 2, false) == -1 && RunGuard.nextProgram(RunGuard.ENDED, 0, true) == -1, "the player's own start, or program 0, ended: nothing starts");
        check(RunGuard.startsAgain(false) && !RunGuard.startsAgain(true), "a missing program: one start again, however long the next request takes");
        check(!RunGuard.homeGoesOn(true, 0) && RunGuard.homeGoesOn(true, 1) && RunGuard.homeGoesOn(false, 0), "a restart without a pack ends at Home: Home does not start the game");
        check(!RunGuard.endsProcess(false, false), "destroyed, not finished (Don't keep activities): recreated, the game runs on");
        long gb = 1L << 30;
        check(!RunGuard.memoryBack(-1, 3 * gb, 0, 2000), "the first look at the memory: look again");
        check(!RunGuard.memoryBack(3 * gb, 5 * gb, 200, 2000), "the game's memory still comes back: wait");
        check(RunGuard.memoryBack(9 * gb, 9 * gb + 1024, 600, 2000) && RunGuard.memoryBack(9 * gb, 8 * gb, 600, 2000), "no more comes back: go on");
        check(RunGuard.memoryBack(3 * gb, 5 * gb, 2000, 2000), "never longer than the limit");
        check(RunGuard.nextGame("dev.nxnative.android.GameActivity", false), "a game started while the last one ended: Home stays away");
        check(RunGuard.nextGame("dev.nxnative.android.ProgramLaunch", false), "the next game's own wait: Home stays away");
        check(!RunGuard.nextGame("dev.nxnative.android.ProgramLaunch", true), "only the wait that asks: Home shows");
        check(!RunGuard.nextGame("dev.nxnative.android.LowerEnd", false) && !RunGuard.nextGame("dev.nxnative.android.ThorLowerScreen", false), "the lower screen's pages are no game");
        System.out.println("ok " + n);
    }
}
