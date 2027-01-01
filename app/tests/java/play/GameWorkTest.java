package dev.nxnative.android.play;

import java.io.IOException;
import java.util.concurrent.*;
public class GameWorkTest {
    final Thread main = Thread.currentThread();
    final BlockingQueue<Runnable> ui = new LinkedBlockingQueue<>();
    boolean active = true;
    String result;
    final GameWork work = new GameWork(ui::add, () -> active, message -> result = message);
    void next() throws Exception { ui.poll(3, TimeUnit.SECONDS).run(); }
    void open(boolean leave) throws Exception {
        CountDownLatch entered = new CountDownLatch(1), released = new CountDownLatch(1);
        work.load(() -> {
            assert Thread.currentThread() != main;
            entered.countDown();
            assert released.await(3, TimeUnit.SECONDS);
            return "host";
        }, host -> {
            assert Thread.currentThread() == main;
            result = host;
        });
        assert entered.await(3, TimeUnit.SECONDS);
        active = !leave;
        ui.add(released::countDown);
        next();
        next();
        assert leave ? result == null : "host".equals(result);
    }
    public static void main(String[] args) throws Exception {
        new GameWorkTest().open(true);
        new GameWorkTest().open(false);
        GameWorkTest s = new GameWorkTest();
        s.work.load(() -> { throw new IOException("unavailable"); }, unused -> { throw new AssertionError(); });
        s.next();
        assert "unavailable".equals(s.result);
    }
}
