package dev.nxnative.android.ui;

import android.animation.ValueAnimator;
import android.view.View;
import android.widget.FrameLayout;

import java.util.ArrayList;
import java.util.List;

/**
 * From one page to the next in the Groups look: the old page stays in sight until the new one is drawn (a page is built with its first layout, so its first frame is
 * empty), then fades, and the large picture glides from its old place to its new one. The old page takes no taps and no focus meanwhile. Animations switched off: a plain cut
 */
public final class PageTurn {
    private static final long FADE_MS = 170, FLY_MS = 240;
    private static final int WAIT = 12;   // frames, at most: a page without a picture is ready with its first layout

    private final FrameLayout frame;
    private final List<View> old = new ArrayList<>();
    private Slant was;
    private final int[] from = new int[2], to = new int[2];

    private PageTurn(FrameLayout frame) { this.frame = frame; }

    /** Takes the page (every view above the first) out of the frame; art: its large picture, or null */
    public static PageTurn leave(FrameLayout frame, Slant art) {
        PageTurn t = new PageTurn(frame);
        boolean moves = Ui.groups() && ValueAnimator.areAnimatorsEnabled() && frame.isLaidOut();
        frame.getOverlay().clear();   // a turn that was still under way
        if (moves && art != null && art.isLaidOut()) {
            t.was = art;
            art.getLocationInWindow(t.from);
        }
        while (frame.getChildCount() > 1) {
            View v = frame.getChildAt(1);
            frame.removeViewAt(1);
            if (!moves) continue;
            t.old.add(v);
            frame.getOverlay().add(v);
        }
        return t;
    }

    /** The new page is in the frame; art: gives its large picture once it is built, or null */
    public void enter(java.util.function.Supplier<Slant> art) {
        if (!old.isEmpty()) frame.postOnAnimation(() -> wait(art, WAIT));
    }

    private void wait(java.util.function.Supplier<Slant> art, int left) {
        Slant now = art.get();
        boolean built = now != null && now.isLaidOut() && now.getWidth() > 0;
        if (!built && left > 0) { frame.postOnAnimation(() -> wait(art, was == null ? Math.min(left - 1, 3) : left - 1)); return; }
        if (built && was != null) fly(now);
        for (View v : old) v.animate().alpha(0).setDuration(FADE_MS).withEndAction(() -> frame.getOverlay().remove(v)).start();
    }

    private void fly(Slant now) {
        now.getLocationInWindow(to);
        float size = was.getHeight() / (float) now.getHeight();
        was.setVisibility(View.INVISIBLE);
        now.setPivotX(0);
        now.setPivotY(0);
        now.setTranslationX(from[0] - to[0]);
        now.setTranslationY(from[1] - to[1]);
        now.setScaleX(size);
        now.setScaleY(size);
        now.animate().translationX(0).translationY(0).scaleX(1).scaleY(1).setDuration(FLY_MS).setInterpolator(Look.EASE).start();
    }
}
