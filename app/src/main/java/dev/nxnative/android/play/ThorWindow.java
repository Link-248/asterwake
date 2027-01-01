package dev.nxnative.android.play;

import android.os.Handler;
import android.view.SurfaceView;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;

/** The top game window on a dual-screen device. */
public final class ThorWindow {
    private final GameActivity game;
    private final Handler ui;
    private final Runnable keysBack;

    public ThorWindow(GameActivity game, Handler ui) {
        this.game = game;
        this.ui = ui;
        keysBack = () -> { if (game.resumedNow()) ThorLowerScreen.returnKeys(game); };
    }

    public void attach(SurfaceView view) { surface = view; }
    public void reset() { lastWindowPresent = -1; }

    private SurfaceView surface;
    private long lastWindowPresent = -1, nextWindowSample;
    public void refresh() {
        if (surface == null) return;
        if (!game.resumedNow() || game.stopped() || game.paused() || !surface.isShown() || !surface.getHolder().getSurface().isValid()) {
            lastWindowPresent = -1;
            return;
        }
        long now = android.os.SystemClock.uptimeMillis();
        if (now < nextWindowSample) return;
        nextWindowSample = now + 1000;
        long presented = Native.gamePresent();
        // The Thor checks the fullscreen Activity window's frame stats. The SurfaceView's
        // window drawing punches the transparent viewport through to the separate Vulkan layer.
        if (lastWindowPresent >= 0 && presented > lastWindowPresent) surface.invalidate();
        lastWindowPresent = presented;
    }

    // Keys (Back, a keyboard's; the Thor's pad goes to the top screen either way) go to the screen in front. Touching a window over the lower one that is no activity, as
    // AYN's assistant is, puts that screen in front; when it closes only ThorLowerScreen is left there, whose window takes no key: the game runs on, and the first key ends
    // in "isn't responding" (issue 19). Android says so at the touch, by the cover becoming the top resumed activity: the game's screen comes to the front again
    private static final int KEYS_BACK_MS = 500;   // well under the 5 s a key waits before Android says the app is not responding

    public void topChanged(boolean isTop) {
        ui.removeCallbacks(keysBack);
        if (!isTop) ui.postDelayed(keysBack, KEYS_BACK_MS);
    }
}
