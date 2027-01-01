package android.os;

public class SystemClock {
    private static long fixed = -1;
    public static long elapsedRealtime() { return fixed < 0 ? System.nanoTime() / 1000000 : fixed; }
    public static long uptimeMillis() { return elapsedRealtime(); }
    public static void freeze() { fixed = elapsedRealtime(); }
    public static void advance(long ms) {
        if (fixed < 0 || ms < 0) throw new IllegalStateException();
        long end = fixed + ms;
        while (Handler.next() <= end) {
            fixed = Handler.next();
            Handler.runNext();
        }
        fixed = end;
    }
}
