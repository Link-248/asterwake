package android.os;

public class Handler {
    public interface Callback { boolean handleMessage(Message m); }
    final Callback callback;
    final Looper loop;
    public Looper getLooper() { return loop; }
    public Handler() { this(Looper.getMainLooper()); }
    public Handler(Looper l) { this(l, null); }
    public Handler(Looper l, Callback callback) { this.callback = callback; loop = l; }
    public boolean post(Runnable r) { loop.execute(r); return true; }
    private record Task(Handler owner, Runnable action, long due, long order) {}
    private static final java.util.concurrent.PriorityBlockingQueue<Task> tasks =
            new java.util.concurrent.PriorityBlockingQueue<>(8, java.util.Comparator.comparingLong(Task::due).thenComparingLong(Task::order));
    private static final java.util.concurrent.atomic.AtomicLong order = new java.util.concurrent.atomic.AtomicLong();
    public boolean postDelayed(Runnable r, long ms) {
        return postAtTime(r, SystemClock.uptimeMillis() + ms);
    }
    public boolean postAtTime(Runnable r, long at) {
        return tasks.add(new Task(this, r, Math.max(at, SystemClock.uptimeMillis()), order.getAndIncrement()));
    }
    public boolean hasCallbacks(Runnable r) { return tasks.stream().anyMatch(t -> t.owner == this && t.action == r); }
    public void removeCallbacks(Runnable r) { tasks.removeIf(t -> t.owner == this && t.action == r); }
    public void removeCallbacksAndMessages(Object token) { tasks.removeIf(t -> t.owner == this); }
    static long next() { Task t = tasks.peek(); return t == null ? Long.MAX_VALUE : t.due; }
    static void runNext() { tasks.remove().action.run(); }
    public static Runnable takeDelayed() throws InterruptedException {
        Task t = tasks.poll(3, java.util.concurrent.TimeUnit.SECONDS);
        if (t == null) throw new AssertionError("expected a delayed callback");
        return t.action;
    }
    public static void clearDelayed() { tasks.clear(); }
}
