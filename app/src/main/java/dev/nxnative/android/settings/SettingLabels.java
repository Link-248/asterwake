package dev.nxnative.android.settings;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;

/** Words and choices that the settings pages and the in-game panel show alike */
public final class SettingLabels {
    private SettingLabels() {}

    public static int indexOfPct(int pct) { for (int i = 0; i < Profile.RENDER_PCTS.length; i++) if (Profile.RENDER_PCTS[i] == pct) return i; return -1; }

    /** "As in Settings: x" while the game has no value of its own, else the value */
    public static String ownLabel(boolean own, String value) { return own ? value : Tx.s(R.string.game_as_in_settings, value); }

    /** Fast or Sharp, for a game without a profile written by hand: Sharp, Fast, and Handheld, the console's own handheld mode (graphics scale 0: the game picks its size, often between the two), for a Switch 2 game or where an earlier version set it */
    public static String[] pictureSizes(android.content.Context c, String id) {
        String sharp = Tx.s(R.string.game_size_sharp), fast = Tx.s(R.string.game_size_fast);
        return id != null && id.startsWith("04") || Prefs.sizeChoice(c, id) == 2 || Prefs.sizeDefault(c, id) == 2 ? new String[] {sharp, fast, Profile.modeName(1)} : new String[] {sharp, fast};
    }

    public static String pictureSizeDefault(android.content.Context c, String id) { return Tx.s(R.string.game_default_value, pictureSizes(c, id)[Prefs.sizeDefault(c, id)]); }

    /** What the two are; for a game that starts Fast by itself and had room to spare, the hint to try Sharp */
    public static String pictureSizeNote(android.content.Context c, String id) { return Tx.s(Prefs.sizeChoice(c, id) < 0 && Prefs.pictureNote(c, id) == 3 ? R.string.game_size_room : R.string.game_size_note); }
}
