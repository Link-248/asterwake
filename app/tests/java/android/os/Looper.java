package android.os;

import java.util.concurrent.Executor;

/** Tests can queue callbacks to control when the main thread handles them. */
public class Looper {
    public static Executor main = Runnable::run;
    private static final Looper ui = new Looper();
    public static Looper getMainLooper() { return ui; }
    final java.util.Queue<Runnable> queue = new java.util.ArrayDeque<>();
    boolean quit;
    void execute(Runnable r) { if (this == ui) main.execute(r); else if (!quit) queue.add(r); }
    public void quit() { quit = true; }
}
