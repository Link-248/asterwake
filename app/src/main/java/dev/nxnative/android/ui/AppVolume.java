package dev.nxnative.android.ui;

import dev.nxnative.android.base.Words;

/**
 * The app's volume, 0 to 100 % in 5 % steps (100 by default): Settings' default (every game and the UI sounds), each game's own (Game settings), the in-game panel's
 * live slider (SidePanel › General, Native.audioVolume) and the game's start (DM_AUDIO_VOLUME). Pure Java: checked on the JVM (PanelJvmTest)
 */
public final class AppVolume {
    private AppVolume() {}

    public static final int MIN = 0, MAX = 100, STEP = 5, DEFAULT = 100;
    static final int STEPS = (MAX - MIN) / STEP;

    /** A stored percent kept to MIN..MAX */
    public static int clamp(int pct) { return Math.max(MIN, Math.min(MAX, pct)); }

    /** The slider step nearest to pct */
    public static int stepOf(int pct) { return Math.round((clamp(pct) - MIN) / (float) STEP); }

    /** The percent of a slider step */
    public static int pctOfStep(int step) { return clamp(MIN + Math.max(0, Math.min(STEPS, step)) * STEP); }

    /** The gain, 0 muted to 1 full, for Native.audioVolume and UiSound */
    public static float gain(int pct) { return clamp(pct) / 100f; }

    /** "Muted" at 0, "<n> %" otherwise */
    public static String label(int pct) {
        int v = clamp(pct);
        return v == 0 ? Words.s("common_muted", "Muted") : percent(v);
    }

    /** "<n> %" */
    public static String percent(int pct) { return pct + " %"; }

    /** The names of every slider step, Muted first */
    public static String[] names() {
        String[] out = new String[STEPS + 1];
        for (int i = 0; i <= STEPS; i++) out[i] = label(pctOfStep(i));
        return out;
    }

    /** The game's start line, or null at full volume (the host's default) */
    public static String envLine(int pct) {
        int v = clamp(pct);
        return v >= MAX ? null : "DM_AUDIO_VOLUME=" + v;
    }
}
