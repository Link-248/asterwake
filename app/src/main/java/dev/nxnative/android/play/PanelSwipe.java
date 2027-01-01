package dev.nxnative.android.play;

import android.view.MotionEvent;

/** One inward swipe from the end edge opens the panel once. */
public final class PanelSwipe {
    private final int inward;
    private final float distance;
    private float down = -1;

    public PanelSwipe(boolean rtl, float density) {
        inward = rtl ? 1 : -1;
        distance = 24 * density;
    }

    public boolean opens(int action, float x) {
        if (action == MotionEvent.ACTION_DOWN) down = x;
        else if (action == MotionEvent.ACTION_MOVE && down >= 0 && inward * (x - down) > distance) {
            down = -1;
            return true;
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) down = -1;
        return false;
    }
}
