package dev.nxnative.android.ui;

/** How often the sky behind Home (Sky) moves */
final class SkyPace {
    private SkyPace() {}

    /** Milliseconds between two steps of the sky behind Home (Sky), 0 when it stands still. The stars move so slowly that 20 steps a second look smooth, and 10 pass while a game is prepared */
    static int step(boolean seen, boolean animations, boolean saving, boolean preparing) {
        return !seen || !animations || saving ? 0 : preparing ? 100 : 50;
    }
}
