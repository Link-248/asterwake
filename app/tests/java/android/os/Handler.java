package android.os;

public class Handler {
    public interface Callback { boolean handleMessage(Message m); }
    final Callback callback;
    public Handler(Looper l) { this(l, null); }
    public Handler(Looper l, Callback callback) { this.callback = callback; }
    public boolean post(Runnable r) { Looper.main.execute(r); return true; }
    public static final java.util.concurrent.BlockingQueue<Runnable> delayed = new java.util.concurrent.LinkedBlockingQueue<>();
    public boolean postDelayed(Runnable r, long ms) { return delayed.add(r); }
}
