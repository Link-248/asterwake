package android.os;

public class Handler {
    public interface Callback { boolean handleMessage(Message m); }
    final Callback callback;
    public Handler(Looper l) { this(l, null); }
    public Handler(Looper l, Callback callback) { this.callback = callback; }
    public boolean post(Runnable r) { Looper.main.execute(r); return true; }
}
