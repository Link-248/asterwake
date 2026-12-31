package dev.nxnative.android.play;

/** Accumulates foreground play on a monotonic clock and returns the time due to be saved. */
public final class PlayTime {
    private long since = -1, pending;

    public long sample(long now, boolean playing) {
        if (since >= 0) pending += now - since;
        since = playing ? now : -1;
        if (playing && pending < 15_000) return 0;
        long elapsed = pending;
        pending = 0;
        return elapsed;
    }
}
