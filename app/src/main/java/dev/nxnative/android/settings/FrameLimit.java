package dev.nxnative.android.settings;

import android.content.Context;
import dev.nxnative.android.Native;

/** Frame limit choices shared by Game settings and the in-game panel. */
public final class FrameLimit {
    private FrameLimit() {}

    /** First row follows the default. A timing plan also offers the game's own rate last. */
    public static Integer choice(int row, boolean timing, int[] rates) {
        return row == 0 ? null : timing && row == rates.length + 1 ? -1 : rates[row - 1];
    }

    public static boolean usesLimit(Context c, String id, boolean measured) {
        return measured || Prefs.limited(id) || Prefs.ownRateCaps(c, id);
    }

    public static int[] rates(Context c, String id, boolean measured) {
        return measured ? Prefs.PACE_CAPS : Prefs.paceCaps(c, id);
    }

    /** Save a panel choice and apply it to this run if its limiter is active. */
    public static void select(Context c, String id, int rate, boolean measured, boolean hostPaced) {
        // PACE_CAPS labels 0 as 60. Saving 0 on a measured run would restore the game's own rate on restart.
        if (measured && rate == 0) rate = 60;
        if (Prefs.fpsProfile(id)) {
            Prefs.fpsCap(c, id, rate);
            String[] status = Native.fpsCapStatus().split(" ");
            if (status.length > 3 && Integer.parseInt(status[3]) > 0) Native.fpsLimitSet(rate);
            return;
        }
        // With the game's own interval, 0 returns control to the game. A paced run has a fastest rate of 60.
        Prefs.fpsCap(c, id, rate == 0 && Prefs.ownRateCaps(c, id) ? null : rate);
        Native.fpsLimitSet(rate > 0 ? rate : Prefs.paced(id) || hostPaced ? 60 : 0);
    }

    public static boolean pending(Context c, String id, int chosen, int held) {
        return chosen > 0 && held == 0 && Prefs.fpsProfile(id) && Setting.FPS_CAP.own(c, id);
    }
}
