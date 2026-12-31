package dev.nxnative.android.play;

import android.os.Bundle;
import android.view.WindowManager;

/**
 * The lower screen while a game ends (ThorLowerScreen.coverEnd): black, in the launcher's process, over the game's own cover, which must go before its process does.
 * Without it the device's lower-screen home app came forward while the game still held its memory, and Android closed it again.
 */
public final class LowerEnd extends ProgramLaunch {
    private static LowerEnd shown;

    @Override protected void onCreate(Bundle saved) {
        mayKill = false;   // the top screen's part: a game whose start of the other program was refused plays on (GameActivity.handOver)
        super.onCreate(saved);
        shown = this;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE);   // keys stay with the top screen
    }

    /** ProgramLaunch on the top screen goes on; a cover not created yet, or without that screen, ends by its own wait */
    static void close() { if (shown != null) shown.finishAndRemoveTask(); }

    @Override void ended() { finishAndRemoveTask(); }

    @Override void home() { finishAndRemoveTask(); }

    @Override protected void onDestroy() {
        if (shown == this) shown = null;
        super.onDestroy();
    }
}
