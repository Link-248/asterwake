package dev.nxnative.android.formats;

/**
 * Keeps a copy or check of gigabytes from running at full speed: 10 GB copied and hashed at once on a resting phone made Android close 293 apps in 38 s with 3 GB free (the
 * file cache is turned over faster than Android keeps up with). A pause after each 64 MB, only as far as they went faster than 160 MB/s: slower work never waits.
 * One for each file or run, used by one thread
 */
public final class Pace {
    static final long EVERY = 64L << 20, AT_LEAST_MS = 400, MAX_PAUSE_MS = 200;
    private long bytes, since = System.nanoTime();

    /** The pause after 64 MB that took tookMs */
    static long pause(long tookMs) { return Math.max(0, Math.min(MAX_PAUSE_MS, AT_LEAST_MS - tookMs)); }

    /** n more bytes were copied or read */
    public void did(long n) {
        if ((bytes += n) < EVERY) return;
        long ms = pause((System.nanoTime() - since) / 1_000_000);
        if (ms > 0) {
            try { Thread.sleep(ms); }
            catch (InterruptedException e) { Thread.currentThread().interrupt(); }   // the caller's own check stops the work
        }
        bytes = 0; since = System.nanoTime();
    }
}
