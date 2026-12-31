package dev.nxnative.android.ui;

import android.animation.ValueAnimator;
import android.annotation.SuppressLint;
import android.graphics.Bitmap;
import android.graphics.BitmapShader;
import android.graphics.Canvas;
import android.graphics.ColorMatrix;
import android.graphics.ColorMatrixColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffXfermode;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.drawable.Drawable;
import android.view.View;

/** A large picture in a leaning frame with round corners and two coloured edges; the picture itself stands straight. Without a picture: glass over the sky. */
@SuppressLint("ViewConstructor")
public final class Slant extends View {
    public static final int CLEAR = 0, FOOT = 1, START = 2;   // where the ground's colour comes through the picture
    private static final float EDGE = .045f;   // of the picture's height: where it melts into its soft copy
    private static final ColorMatrixColorFilter GREY = grey();

    private final Slab s;
    private final float left, top, right, bottom, radius, skewX, skewY;
    private float edgeX, edgeY, edge2X, edge2Y;
    private int fade;
    private float head;
    private int foot;   // pixels at the bottom that words cover
    private final Whole whole = new Whole();
    private Drawable now, before;
    private float shown = 1, done = -1;
    private ValueAnimator turn;
    private final Path shape = new Path(), moved = new Path();
    private final Matrix m = new Matrix();
    private final RectF box = new RectF();
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

    /** The frame's distances from this view's sides in design units (below 0: beyond them), and how it leans in degrees, sideways or along the slope */
    public Slant(Slab s, float left, float top, float right, float bottom, float radius, float sideways, float slope) {
        super(s.c);
        this.s = s;
        this.left = left;
        this.top = top;
        this.right = right;
        this.bottom = bottom;
        this.radius = radius;
        skewX = (float) Math.tan(Math.toRadians(sideways));
        skewY = (float) Math.tan(Math.toRadians(slope));
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
    }

    /** How far the bright edge and the second one stand out */
    public Slant edges(float x, float y, float x2, float y2) {
        edgeX = x;
        edgeY = y;
        edge2X = x2;
        edge2Y = y2;
        return this;
    }

    public Slant fade(int which) { fade = which; return this; }

    /** What the picture keeps free at the top, in design units: buttons lie there */
    public Slant head(float room) { head = room; return this; }

    /** The picture ends where these words begin (a column in the same parent), so none of it lies under them */
    public void above(android.view.ViewGroup words) {
        words.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
            int room = getBottom() - t - words.getChildAt(0).getTop();
            if (room == foot) return;
            foot = room;
            invalidate();
        });
    }

    /** Coloured as far as the work has come, grey behind it. Below 0: all in colour */
    public void done(float part) { if (part != done) { done = part; invalidate(); } }

    public void show(Drawable d, boolean animate) {
        if (d == now) return;
        before = now;
        now = d;
        if (turn != null) turn.cancel();
        shown = 1;
        if (animate && ValueAnimator.areAnimatorsEnabled()) {
            turn = ValueAnimator.ofFloat(0, 1).setDuration(Look.WIPE_MS);
            turn.setInterpolator(Look.EASE);
            turn.addUpdateListener(t -> { shown = (float) t.getAnimatedValue(); if (shown >= 1) before = null; invalidate(); });
            turn.start();
        } else before = null;
        invalidate();
    }

    @Override protected void onDraw(Canvas k) {
        box.set(s.px(left), s.px(top), getWidth() - s.px(right), getHeight() - s.px(bottom));
        m.setSkew(-skewX, -skewY, box.centerX(), box.centerY());
        if (s.rtl) m.postScale(-1, 1, getWidth() / 2f, 0);
        shape.reset();
        shape.addRoundRect(box, s.px(radius), s.px(radius), Path.Direction.CW);
        shape.transform(m);
        edge(k, edge2X, edge2Y, Look.two());
        edge(k, edgeX, edgeY, Look.hi());
        paint.setColor(now == null && before == null ? Look.part(Look.panel(), .93f) : Look.deep());
        k.drawPath(shape, paint);
        int n = k.save();
        k.clipPath(shape);
        shape.computeBounds(box, true);
        box.intersect(-s.px(80), 0, getWidth() + s.px(80), getHeight());
        if (now == null && before == null) glass(k);
        else {
            if (before != null && shown < 1) picture(k, before, 1);
            if (now != null) picture(k, now, shown);
            fade(k);
        }
        k.restoreToCount(n);
        if (now != null || before != null) return;
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(1.5f * s.unit);
        paint.setColor(Look.line());
        k.drawPath(shape, paint);
        paint.setStyle(Paint.Style.FILL);
    }

    private void edge(Canvas k, float x, float y, int colour) {
        if (x == 0 && y == 0) return;
        shape.offset(s.px(s.rtl ? -x : x), s.px(y), moved);
        paint.setColor(colour);
        k.drawPath(moved, paint);
    }

    private void glass(Canvas k) {
        paint.setShader(new LinearGradient(box.left, box.top, box.left + box.width() * .4f, box.top + box.height() * .6f, Look.part(Look.flood(), .34f), Look.flood() & 0xffffff, Shader.TileMode.CLAMP));
        k.drawRect(box, paint);
        paint.setShader(null);
    }

    private void picture(Canvas k, Drawable d, float alpha) {
        int n = alpha < 1 ? k.saveLayerAlpha(box, Math.round(alpha * 255)) : k.save();
        whole.place(d, getWidth(), getHeight());
        if (done >= 0) {
            whole.draw(k, d, box, GREY);
            work(k, d);
        } else whole.draw(k, d, box, null);
        k.restoreToCount(n);
    }

    /** The coloured part ends in a leaning line */
    private void work(Canvas k, Drawable d) {
        float w = getWidth(), h = getHeight(), lean = skewX * h / 2, x = (w - s.px(right)) * done, line = s.px(5);
        moved.reset();
        moved.moveTo(-w, 0);
        moved.lineTo(x + lean, 0);
        moved.lineTo(x - lean, h);
        moved.lineTo(-w, h);
        moved.close();
        if (s.rtl) { m.setScale(-1, 1, w / 2, 0); moved.transform(m); }
        int n = k.save();
        k.clipPath(moved);
        whole.draw(k, d, box, null);
        k.restoreToCount(n);
        paint.setColor(Look.hi());
        paint.setStrokeWidth(line);
        if (s.rtl) k.drawLine(w - x - lean, 0, w - x + lean, h, paint); else k.drawLine(x + lean, 0, x - lean, h, paint);
    }

    private void fade(Canvas k) {
        int deep = Look.deep(), none = deep & 0xffffff;
        float w = getWidth(), h = getHeight();
        if (head > 0) {   // calm behind the buttons at the top
            paint.setShader(new LinearGradient(0, 0, 0, s.px(head + 14), Look.part(deep, .8f), none, Shader.TileMode.CLAMP));
            k.drawRect(box, paint);
            paint.setShader(null);
        }
        if (fade == CLEAR) return;
        paint.setShader(fade == FOOT ? new LinearGradient(0, foot == 0 ? h * .42f : h - foot - s.px(8), 0, foot == 0 ? h * .76f : h - foot * .45f, none, deep, Shader.TileMode.CLAMP)
                : new LinearGradient(s.rtl ? w * .62f : w * .38f, 0, s.rtl ? w * .08f : w * .92f, h * .3f, deep, none, Shader.TileMode.CLAMP));
        k.drawRect(box, paint);
        paint.setShader(null);
    }

    /** The game's picture without a cut: as large as the leaning frame leaves room for, and a soft copy of itself around it */
    private final class Whole {
        private final RectF at = new RectF();
        private final Paint soft = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.ANTI_ALIAS_FLAG), mask = new Paint();

        Whole() { mask.setXfermode(new PorterDuffXfermode(PorterDuff.Mode.DST_IN)); }

        /** The frame's side at a height, counted as if read from left to right */
        private float side(float x, float y, float h) { return x - skewX * (y - (s.px(top) + h - s.px(bottom)) / 2); }

        void place(Drawable d, float w, float h) {
            float slope = Math.abs(skewY) * w / 2, y = Math.max(0, s.px(top) + (top > 0 ? slope : 0)) + s.px(head), low = Math.min(h - (foot == 0 ? 0 : foot + s.px(4)), h - s.px(bottom) - (bottom > 0 ? slope : 0));
            float ratio = Math.max(1, d.getIntrinsicWidth()) / (float) Math.max(1, d.getIntrinsicHeight()), high = low - y, from = 0, wide = 0;
            for (int i = 0; i < 4; i++) {   // the lean takes from the width what the height gives
                float start = fade == FOOT ? y : (y + low - high) / 2;
                from = Math.max(0, side(s.px(left), start, h));
                wide = Math.min(w, side(w - s.px(right), start + high * .7f, h)) - from;
                high = Math.min(low - y, wide / ratio);
            }
            float broad = high * ratio, x = fade == START ? from + wide - broad : from + (wide - broad) / 2, up = fade == FOOT ? y : (y + low - high) / 2;
            if (s.rtl) x = w - x - broad;
            at.set(x, up, x + broad, up + high);
        }

        void draw(Canvas k, Drawable d, RectF all, ColorMatrixColorFilter filter) {
            soft.setColorFilter(filter);
            Bitmap copy = SoftCopy.of(d);
            BitmapShader on = new BitmapShader(copy, Shader.TileMode.MIRROR, Shader.TileMode.MIRROR);   // goes on where the picture ends, in the same colours
            if (all.width() > 1.6f * at.width()) {   // much wider than the picture: one large copy, or the picture would stand there again and again
                float size = Math.max(all.width() / copy.getWidth(), all.height() / copy.getHeight());
                m.setScale(size, size);
                m.postTranslate(all.centerX() - copy.getWidth() * size / 2, all.centerY() - copy.getHeight() * size / 2);
            } else {
                m.setScale(at.width() / copy.getWidth(), at.height() / copy.getHeight());
                m.postTranslate(at.left, at.top);
            }
            on.setLocalMatrix(m);
            soft.setShader(on);
            k.drawRect(all, soft);
            int n = k.saveLayer(at, null);
            d.setBounds(Math.round(at.left), Math.round(at.top), Math.round(at.right), Math.round(at.bottom));
            d.setColorFilter(filter);
            d.draw(k);
            d.setColorFilter(null);
            float x = EDGE * at.height() / at.width();
            mask.setShader(new LinearGradient(at.left, 0, at.right, 0, new int[] {0, -1, -1, 0}, new float[] {0, x, 1 - x, 1}, Shader.TileMode.CLAMP));
            k.drawRect(at, mask);
            mask.setShader(new LinearGradient(0, at.top, 0, at.bottom, new int[] {0, -1, -1, 0}, new float[] {0, EDGE, 1 - 2 * EDGE, 1}, Shader.TileMode.CLAMP));
            k.drawRect(at, mask);
            k.restoreToCount(n);
        }
    }

    private static ColorMatrixColorFilter grey() {
        ColorMatrix c = new ColorMatrix(), dark = new ColorMatrix();
        c.setSaturation(0);
        dark.setScale(.4f, .4f, .4f, 1);
        c.postConcat(dark);
        return new ColorMatrixColorFilter(c);
    }
}
