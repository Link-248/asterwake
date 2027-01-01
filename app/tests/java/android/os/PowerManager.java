package android.os;

public class PowerManager {
    public final WakeLock lock = new WakeLock();
    public WakeLock newWakeLock(int flags, String name) { return lock; }
    public int getCurrentThermalStatus() { return 0; }
    public float getThermalHeadroom(int seconds) { return 0; }
    public static class WakeLock {
        public long expires;
        public void setReferenceCounted(boolean on) {}
        public void acquire(long ms) { expires = SystemClock.elapsedRealtime() + ms; }
        public boolean isHeld() { return expires > SystemClock.elapsedRealtime(); }
        public void release() { expires = 0; }
    }
}
