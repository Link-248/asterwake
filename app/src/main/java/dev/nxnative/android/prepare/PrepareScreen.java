package dev.nxnative.android.prepare;

import dev.nxnative.android.base.Words;

import java.util.Locale;

/**
 * The compiling-shaders screen's words and numbers (platform/android/README.md, In-game notices; pure Java: app/tests/java/prepare/PrepareScreenTest.java runs it on the JVM).
 * While the host holds the game at its first submission to make the pipelines of earlier runs and of the game's profile (vka_pso.c, DM_VK_PREPARE), it answers
 * Native.prepareStatus() with "&lt;checked&gt; &lt;total&gt; &lt;seconds left or -1&gt; &lt;step&gt; &lt;builds being finished after a Skip&gt;" (an older host: the
 * first three); GameActivity shows the screen while that answer is not empty. One count over the hold's steps (recorded, compute pipelines), its total fixed
 * from the start; the step is a small line under it. A first Skip while builds run lets them finish ("Start now" then goes at once).
 * The text is Words' (res/values*&#47;strings.xml, keys boot_hold_*), English without a source.
 */
public final class PrepareScreen {
    private PrepareScreen() {}

    /** The host's answer as {checked, total, seconds left (-1: not known yet), step (0 recorded, 1 compute), builds being finished}; null when there is
     *  no hold to show (empty, or not three or five numbers) */
    public static int[] parse(String s) {
        if (s == null) return null;
        String[] p = s.trim().split("\\s+");
        if (p.length != 3 && p.length != 5) return null;
        try {
            int done = Integer.parseInt(p[0]), total = Integer.parseInt(p[1]), eta = Integer.parseInt(p[2]);
            int step = p.length == 5 ? Integer.parseInt(p[3]) : 0, finishing = p.length == 5 ? Integer.parseInt(p[4]) : 0;
            if (total <= 0 || done < 0) return null;
            return new int[] {Math.min(done, total), total, eta < 0 ? -1 : eta, Math.max(0, Math.min(step, 1)), Math.max(finishing, 0)};
        } catch (NumberFormatException e) {
            return null;
        }
    }

    /** 0..1 for the ring */
    public static float fraction(int[] st) { return st == null || st[1] <= 0 ? 0f : (float) st[0] / st[1]; }

    public static String title() { return Words.s("boot_hold_title", "Preparing graphics"); }

    /** The step under the percentage. */
    public static String step(int[] st) {
        return st != null && st[3] == 1 ? Words.s("boot_hold_step_compute", "Graphics calculations") : Words.s("boot_hold_step_recorded", "Graphics used before");
    }

    public static String percent(int[] st) {
        return java.text.NumberFormat.getPercentInstance().format((st[0] * 100L / st[1]) / 100.0);
    }

    /** "812 of 1,875" */
    static String count(int[] st) {
        return Words.s("boot_hold_count", "%1$s of %2$s", String.format(Locale.US, "%,d", st[0]), String.format(Locale.US, "%,d", st[1]));
    }

    /** The time left, rounded so that it does not jump about: "About 40 s left", "About 2 min left"; "Estimating time left" before the host knows */
    public static String left(int[] st) {
        if (st[4] > 0) return Words.s("boot_hold_finishing", "Finishing work in progress");
        int s = st[2];
        if (s < 0) return Words.s("boot_hold_left_unknown", "Estimating time left");
        if (s < 10) return Words.s("boot_hold_left_soon", "Almost done");
        if (s < 60) return Words.s("boot_hold_left_seconds", "About %1$d s left", (s + 4) / 5 * 5);
        return Words.s("boot_hold_left_minutes", "About %1$d min left", (s + 30) / 60);
    }

    public static String note() { return Words.s("boot_hold_note", "Needed once per graphics driver and again if the game or driver changes."); }

    /** "Start now" once a Skip waits for the builds already running */
    public static String skip(int[] st) { return st != null && st[4] > 0 ? Words.s("boot_hold_start_now", "Start now") : Words.s("boot_hold_skip", "Skip"); }

    /** Under the Skip button: what skipping costs */
    public static String skipNote() { return Words.s("boot_hold_skip_note", "If you skip, the game may stutter at first."); }
}
