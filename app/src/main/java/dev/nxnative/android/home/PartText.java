package dev.nxnative.android.home;

import dev.nxnative.android.base.Words;

/** What the player reads when an update or DLC is added to a game. Versions are the files' own numbers (0 the base game), -1 for none. No Android classes */
public final class PartText {
    private PartText() {}

    /**
     * name: the game; updateName: the added file's update in words (null: it holds DLC only), update: its version; needs: the game version its DLC asks for (0: none told);
     * played: the version the game is prepared as (-1: not prepared yet); newest: the newest version the game has now
     */
    public static String added(String name, String updateName, long update, long needs, long played, long newest) {
        if (update >= 0) {
            if (played < 0) return Words.s("update_added_first", "%2$s was added to %1$s. Both are prepared together.", name, updateName);
            if (update <= played) return Words.s("update_not_newer", "%1$s already plays this update or a newer one, so nothing changes.", name);
            return Words.s("update_added", "%2$s was added to %1$s and is prepared in the background. Until that is done you can play the version you have. Your saves stay.", name, updateName);
        }
        if (needs > newest) return Words.s("dlc_needs_update", "This DLC for %1$s needs a newer update of the game. Add that update and prepare it, and the DLC is there.", name);
        if (needs > played && played >= 0) return Words.s("dlc_needs_prepare", "This DLC for %1$s needs the update that is already added but not prepared yet. Prepare the update to use it.", name);
        return Words.s("dlc_added", "%1$s now has this DLC. It is in the game the next time you start it. Your saves stay.", name);
    }

    /** Whether the update can be prepared now: the message then has that button */
    public static boolean offers(long update, long needs, long played, long newest) {
        return update >= 0 ? played < 0 || update > played : needs <= newest && needs > played && played >= 0;
    }
}
