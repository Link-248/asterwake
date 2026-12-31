package dev.nxnative.android.home;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.ui.Look;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Skin;
import dev.nxnative.android.ui.Slab;

import android.animation.ValueAnimator;
import android.annotation.SuppressLint;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.drawable.Drawable;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;

/** The games of one group, each at its place. One ring marks the chosen game and glides from cover to cover. */
@SuppressLint("ViewConstructor")
final class Shelf extends ScrollView {
    static final float TOP = 6;
    private static final int FADE = 26;
    private static final int SLIDE_MS = 200, POP_MS = 240, POP_STEP_MS = 18, POPS = 12;
    private final Slab s;
    private final Inside inside;
    final List<View> cells = new ArrayList<>();

    Shelf(Slab s, float start, float end, float under) {
        super(s.c);
        this.s = s;
        setFocusable(false);
        setVerticalScrollBarEnabled(false);
        setOverScrollMode(OVER_SCROLL_NEVER);
        setVerticalFadingEdgeEnabled(true);
        setFadingEdgeLength(s.px(FADE));
        addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> v.setClipBounds(new Rect(-s.px(16), 0, r - l + s.px(16), b - t)));   // the ring leans over the sides, but games end under the tabs
        inside = new Inside();
        inside.setPaddingRelative(s.px(start), s.px(TOP), s.px(end), s.px(under));
        addView(inside, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT));
    }

    @Override protected float getTopFadingEdgeStrength() { return Math.min(1, getScrollY() / (float) s.px(FADE)); }

    void add(View v, float x, float y, float w, float h) {
        s.put(inside, v, x, y, w, h);
        cells.add(v);
    }

    /** Something over a cell that only a finger reaches */
    void over(View v, FrameLayout.LayoutParams at) { inside.addView(v, at); }

    void ring(View at, boolean animate) { inside.ring(at, animate); }
    /** Fainter while a controller is somewhere else */
    void away(boolean is) { if (inside.away != is) { inside.away = is; inside.invalidate(); } }

    /** The next cell that way, or null at the edge */
    View next(View from, int dx, int dy) {
        View best = null;
        float far = Float.MAX_VALUE;
        for (View v : cells) {
            int across = v.getLeft() + v.getWidth() / 2 - from.getLeft() - from.getWidth() / 2, down = v.getTop() - from.getTop();
            if (v == from || dy == 0 ? v == from || down != 0 || across * dx <= 0 : down * dy <= 0) continue;
            float d = Math.abs(down) * 1000f + Math.abs(across);
            if (d < far) { far = d; best = v; }
        }
        return best;
    }

    /** Comes in from the side the player went to, the covers one after another */
    void enter(int from) {
        if (!ValueAnimator.areAnimatorsEnabled()) return;
        inside.setTranslationX(from * (s.rtl ? -1 : 1) * s.px(24));
        inside.animate().translationX(0).setDuration(SLIDE_MS).setInterpolator(Look.EASE).start();
        for (int i = 0; i < Math.min(POPS, cells.size()); i++) {
            View v = cells.get(i);
            v.setAlpha(0);
            v.setScaleX(.9f);
            v.setScaleY(.9f);
            v.animate().alpha(1).scaleX(1).scaleY(1).setStartDelay(i * POP_STEP_MS).setDuration(POP_MS).setInterpolator(Look.EASE).start();
        }
    }

    private final class Inside extends FrameLayout {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF ring = new RectF(), from = new RectF(), to = new RectF();
        private View at;
        private boolean away;
        private ValueAnimator move;

        Inside() { super(s.c); setClipChildren(false); setClipToPadding(false); setWillNotDraw(false); }

        void ring(View v, boolean animate) {
            at = v;
            if (v.getWidth() == 0) return;   // placed with the layout
            to.set(v.getLeft(), v.getTop(), v.getRight(), v instanceof Cover c && !c.line ? v.getTop() + v.getWidth() : v.getBottom());
            if (move != null) move.cancel();
            if (!animate || ring.isEmpty() || !ValueAnimator.areAnimatorsEnabled()) { ring.set(to); invalidate(); return; }
            from.set(ring);
            RectF end = new RectF(to);
            move = ValueAnimator.ofFloat(0, 1).setDuration(Look.GLIDE_MS);
            move.setInterpolator(Look.EASE);
            move.addUpdateListener(a -> {
                float t = (float) a.getAnimatedValue();
                ring.set(from.left + (end.left - from.left) * t, from.top + (end.top - from.top) * t, from.right + (end.right - from.right) * t, from.bottom + (end.bottom - from.bottom) * t);
                invalidate();
            });
            move.start();
        }

        @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {
            super.onLayout(changed, l, t, r, b);
            if (at != null && (changed || ring.isEmpty())) ring(at, false);
        }

        @Override protected void onDraw(Canvas k) {
            if (at == null || ring.isEmpty()) return;
            boolean line = at instanceof Cover c && c.line;
            float out = 3 * s.unit, off = 6 * s.unit, r = (line ? Cover.LINE_RADIUS + 3 : Cover.RADIUS + 3) * s.unit;
            if (!line) {
                float x = s.rtl ? -off : off;
                paint.setColor(Look.part(Look.two(), away ? .45f : 1));
                k.drawRoundRect(ring.left + x, ring.top + off, ring.right + x, ring.bottom + off, r, r, paint);
            }
            paint.setColor(Look.part(Look.hi(), away ? .6f : 1));
            k.drawRoundRect(ring.left - out, ring.top - out, ring.right + out, ring.bottom + out, r, r, paint);
        }
    }

    /** The game that is being prepared, as a card among the covers: it leads to those that wait */
    static final class Card extends FrameLayout implements PadFocus.OwnRing, Look.Inked {
        private static final android.graphics.PorterDuffXfermode FADE = new android.graphics.PorterDuffXfermode(android.graphics.PorterDuff.Mode.DST_IN);
        private final Slab s;
        private final Skin skin;
        private final TextView head, name, says;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path clip = new Path();
        private GroupsHome.Item item;
        private float done = -1;

        Card(Slab s) {
            super(s.c);
            this.s = s;
            skin = new Skin(s, Skin.Kind.PANEL, Cover.LINE_RADIUS).lean(0);
            setWillNotDraw(false);
            setFocusable(true);
            setDefaultFocusHighlightEnabled(false);
            Slab.press(this, .97f);
            head = s.words(Tx.s(R.string.groups_ready), 13, Slab.BOLD, 1);
            name = s.words("", 16, Slab.BOLD, 1);
            says = s.words("", 13, Slab.BOLD, 2);
            head.setEllipsize(null);
            says.setEllipsize(null);
            s.shrink(head);
            s.shrink(says);
            android.widget.LinearLayout low = new android.widget.LinearLayout(s.c);
            low.setOrientation(android.widget.LinearLayout.VERTICAL);
            low.addView(name);
            low.addView(says);
            LayoutParams top = new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT), foot = new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT, android.view.Gravity.BOTTOM);
            top.setMargins(s.px(14), s.px(5), s.px(14), 0);
            foot.setMargins(s.px(14), 0, s.px(14), s.px(20));
            addView(head, top);
            addView(low, foot);
            ink();
        }

        /** @param others how many wait after it */
        void tell(GroupsHome.Item i, String state, float part, int others) {
            item = i;
            String what = Tx.s(i.ready && !GroupsHome.asks(i.g) ? R.string.state_play : R.string.groups_ready) + (others > 0 ? " · " + Tx.s(R.string.prepare_waiting_name, others) : "");
            if (!what.contentEquals(head.getText())) head.setText(what);
            name.setText(i.name);
            says.setText(state);
            done = part;
            setContentDescription(what + ", " + i.name + ", " + state);
            invalidate();
        }

        @Override public void ink() { if (head != null) head.setTextColor(Look.hi()); }

        @Override protected void onSizeChanged(int w, int h, int ow, int oh) {
            super.onSizeChanged(w, h, ow, oh);
            clip.reset();
            clip.addRoundRect(0, 0, w, h, s.px(Cover.LINE_RADIUS), s.px(Cover.LINE_RADIUS), Path.Direction.CW);
        }

        @Override protected void onDraw(Canvas k) {
            int w = getWidth(), h = getHeight();
            skin.setBounds(0, 0, w, h);
            skin.draw(k);
            Drawable d = item == null ? null : item.picture();
            if (d != null) {
                int left = s.rtl ? 0 : w - h, right = s.rtl ? h : w, n = k.save();
                k.clipPath(clip);
                d.setBounds(left, 0, right, h);
                k.saveLayerAlpha(left, 0, right, h, 170);
                d.draw(k);
                paint.setShader(new LinearGradient(s.rtl ? right : left, 0, s.rtl ? h * .4f : w - h * .4f, 0, 0, 0xff000000, Shader.TileMode.CLAMP));
                paint.setXfermode(FADE);
                k.drawRect(left, 0, right, h, paint);
                paint.setXfermode(null);
                paint.setShader(null);
                k.restoreToCount(n);
            }
            float x = s.px(14), y = h - s.px(13), wide = w - 2 * x, r = s.px(4);
            meter(k, x, y, wide, 1, Look.chip(), r);
            if (done > 0) meter(k, x, y, wide, done, Look.hi(), r);
            if (!isFocused()) return;
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(s.px(6));
            paint.setColor(Look.hi());
            int n = k.save();
            k.clipPath(clip);
            k.drawPath(clip, paint);
            k.restoreToCount(n);
            paint.setStyle(Paint.Style.FILL);
        }

        private void meter(Canvas k, float x, float y, float wide, float part, int colour, float r) {
            float from = s.rtl ? x + wide * (1 - part) : x;
            paint.setColor(colour);
            k.drawRoundRect(from, y, from + wide * part, y + s.px(8), r, r, paint);
        }
    }
}
