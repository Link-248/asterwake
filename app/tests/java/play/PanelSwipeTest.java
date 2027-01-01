package dev.nxnative.android.play;

import static android.view.MotionEvent.*;

public class PanelSwipeTest {
    public static void main(String[] args) {
        for (int dx : new int[]{-1, 1}) {
            PanelSwipe swipe = new PanelSwipe(dx > 0, 1);
            int x = dx > 0 ? 0 : 800;
            assert !swipe.opens(ACTION_DOWN, x);
            assert swipe.opens(ACTION_MOVE, x + 25 * dx);
            assert !swipe.opens(ACTION_MOVE, x + 60 * dx);
            for (int end : new int[]{ACTION_UP, ACTION_CANCEL}) {
                assert !swipe.opens(ACTION_DOWN, x);
                assert !swipe.opens(ACTION_MOVE, x - 50 * dx);
                assert !swipe.opens(ACTION_MOVE, x + 24 * dx);
                assert !swipe.opens(end, x);
                assert !swipe.opens(ACTION_MOVE, x + 60 * dx);
            }
        }
    }
}
