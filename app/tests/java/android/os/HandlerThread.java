package android.os;

import java.util.ArrayList;
import java.util.List;

/** A worker completes only when the test releases its in-flight read. */
public class HandlerThread extends Thread {
    public static final List<HandlerThread> started = new ArrayList<>();
    private final Looper loop = new Looper();
    public HandlerThread(String name, int priority) { super(name); }
    public void start() { started.add(this); }
    public Looper getLooper() { return loop; }
    public void complete() { loop.queue.remove().run(); }
    public void run() { assert loop.quit; }
}
