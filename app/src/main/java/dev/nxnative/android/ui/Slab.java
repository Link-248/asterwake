package dev.nxnative.android.ui;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;

import android.animation.AnimatorSet;
import android.animation.ObjectAnimator;
import android.animation.StateListAnimator;
import android.annotation.SuppressLint;
import android.content.Context;
import android.content.res.Configuration;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.TextView;

import java.util.function.BooleanSupplier;

/** The measures, letters and buttons of the Groups look. A design unit is one dp on a screen of the design's size (731 x 411 lying, 412 wide upright) and follows other sizes. */
public final class Slab {
    private static final float WIDE_W = 731, WIDE_H = 411, PHONE_W = 412, SMALLEST = .8f, LARGEST = 1.5f;
    /** How much of the system's larger text the shapes can take; rows and buttons grow with it */
    private static final float MAX_TEXT_SCALE = 1.3f;
    public static final int BOLD = 0, SEMI = 1, HEAVY = 2;
    private static final int PRESS_MS = 90;
    private static Typeface[] faces;

    public final Context c;
    public final boolean wide, rtl;
    /** Pixels in one design unit */
    public final float unit;
    /** The system's text size, as far as this look follows it */
    public final float text;

    /** For an area of this many pixels */
    public Slab(Context c, float w, float h) {
        this.c = c;
        Configuration conf = c.getResources().getConfiguration();
        float dp = c.getResources().getDisplayMetrics().density;
        wide = conf.screenWidthDp >= 600 && w > h;
        unit = Math.max(SMALLEST * dp, Math.min(LARGEST * dp, wide ? Math.min(w / WIDE_W, h / WIDE_H) : w / PHONE_W));
        rtl = conf.getLayoutDirection() == View.LAYOUT_DIRECTION_RTL;
        text = Math.max(1, Math.min(MAX_TEXT_SCALE, conf.fontScale));
    }

    public int px(float units) { return Math.round(units * unit); }

    public static Typeface face(Context c, int weight) {
        if (faces == null) faces = new Typeface[]{c.getResources().getFont(R.font.barlow_bold), c.getResources().getFont(R.font.barlow_semibold), c.getResources().getFont(R.font.barlow_black_italic)};
        return faces[weight];
    }

    public void style(TextView t, float size, int color, int weight) {
        t.setTypeface(face(c, weight));
        t.setTextSize(TypedValue.COMPLEX_UNIT_PX, size * unit * text);
        t.setTextColor(color);
        t.setIncludeFontPadding(false);
        t.setFallbackLineSpacing(false);   // Arabic, Japanese and the like come from the system's font, whose taller lines would not fit
    }

    /** White words, cut after so many lines */
    public TextView words(CharSequence says, float size, int weight, int lines) {
        TextView t = new TextView(c);
        style(t, size, 0xffffffff, weight);
        t.setMaxLines(lines);
        t.setEllipsize(android.text.TextUtils.TruncateAt.END);
        t.setTextAlignment(View.TEXT_ALIGNMENT_VIEW_START);
        t.setText(says);
        return t;
    }

    /** Lets long words of another language shrink to fit a button of a fixed width */
    public void shrink(TextView t) {
        int now = Math.round(t.getTextSize());
        t.setAutoSizeTextTypeUniformWithConfiguration(Math.min(px(11), now - 1), now, 1, TypedValue.COMPLEX_UNIT_PX);
    }

    /** Places a view by its design position, counted from the reading side. A negative size is one of LayoutParams' own. */
    public void put(ViewGroup p, View v, float x, float y, float w, float h) {
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(w < 0 ? (int) w : px(w), h < 0 ? (int) h : px(h), Gravity.TOP | Gravity.START);
        lp.setMarginStart(px(x));
        lp.topMargin = px(y);
        p.addView(v, lp);
    }

    /** Gives a little under a finger */
    public static void press(View v, float to) {
        StateListAnimator l = new StateListAnimator();
        l.addState(new int[]{android.R.attr.state_pressed}, scale(v, to));
        l.addState(new int[0], scale(v, 1));
        v.setStateListAnimator(l);
    }

    private static AnimatorSet scale(View v, float to) {
        AnimatorSet both = new AnimatorSet();
        both.playTogether(ObjectAnimator.ofFloat(v, View.SCALE_X, to), ObjectAnimator.ofFloat(v, View.SCALE_Y, to));
        both.setDuration(PRESS_MS);
        return both;
    }

    /** A button on a leaning shape: words, an icon, or words with a switch at the end */
    @SuppressLint({"ViewConstructor", "AppCompatCustomView"})
    public static final class Btn extends TextView implements PadFocus.OwnRing, Look.Inked {
        private static final float ICON = 24;
        private final Slab s;
        private final Skin.Kind kind;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final float sidePad;
        private String letter = "";
        private boolean dot;
        private Drawable icon;
        private Track track;
        private BooleanSupplier on;

        public Btn(Slab s, CharSequence text, Skin.Kind kind, float size, float sidePad, OnClickListener act) {
            super(s.c);
            this.s = s;
            this.kind = kind;
            this.sidePad = sidePad;
            s.style(this, size, 0xffffffff, kind == Skin.Kind.MAIN ? HEAVY : BOLD);
            setBackground(new Skin(s, kind, 11));
            setGravity(Gravity.CENTER);
            setMaxLines(1);
            setEllipsize(android.text.TextUtils.TruncateAt.END);
            setText(text);
            setDefaultFocusHighlightEnabled(false);
            setFocusable(true);
            setOnClickListener(act);
            press(this, .95f);
            pad();
            ink();
        }

        /** On a button that shrinks its words, a single word shrinks on one line instead of breaking in two. Chinese and Japanese may break anywhere. */
        @Override protected void onTextChanged(CharSequence words, int start, int before, int after) {
            super.onTextChanged(words, start, before, after);
            if (getAutoSizeTextType() == AUTO_SIZE_TEXT_TYPE_NONE || getEllipsize() != null) return;
            boolean whole = words.chars().noneMatch(c -> Character.isWhitespace(c) || c >= 0x3000);
            if (getMaxLines() != (whole ? 1 : 2)) setMaxLines(whole ? 1 : 2);
        }

        public static Btn icon(Slab s, int drawable, String says, OnClickListener act) {
            Btn b = new Btn(s, "", Skin.Kind.BARE, 15, 0, act);
            b.icon = s.c.getDrawable(drawable).mutate();
            b.setContentDescription(says);
            b.setTooltipText(says);
            b.ink();
            return b;
        }

        /** The controller button that does the same, or nothing */
        public Btn letter(String l) {
            letter = l;
            pad();
            invalidate();
            return this;
        }

        /** A switch behind the words; it reads its setting again when it comes back into view */
        public Btn toggle(BooleanSupplier on) {
            this.on = on;
            track = new Track(s.unit);
            pad();
            told();
            return this;
        }

        public void told() {
            if (on == null) return;
            setStateDescription(Tx.s(on.getAsBoolean() ? R.string.game_on : R.string.game_off));
            invalidate();
        }

        @Override public void onVisibilityAggregated(boolean seen) {
            super.onVisibilityAggregated(seen);
            if (seen) told();
        }

        public void dot(boolean on) { dot = on; invalidate(); }

        @Override public void ink() {
            int c = kind == Skin.Kind.MAIN || kind != Skin.Kind.ROW && isFocused() ? Look.deep() : 0xffffffff;
            if (getCurrentTextColor() != c) setTextColor(c);
            if (icon != null) icon.setTint(c);
        }

        private float chip() { return letter.isEmpty() ? 0 : letterPaint().measureText(letter) + getTextSize() * .5f; }

        private Paint letterPaint() {
            paint.setTypeface(face(s.c, BOLD));
            paint.setTextSize(Math.min(getTextSize(), s.px(16)) * .78f);
            return paint;
        }

        private void pad() {
            int side = s.px(sidePad), lead = chip() == 0 ? 0 : Math.round(chip() + getTextSize() * .32f);
            setPaddingRelative(side + lead, 0, side + (track == null ? 0 : track.getIntrinsicWidth() + s.px(8)), 0);
        }

        @Override protected void drawableStateChanged() { super.drawableStateChanged(); if (s != null) { ink(); invalidate(); } }

        @Override protected void onDraw(Canvas k) {
            int w = getWidth(), h = getHeight(), half = s.px(ICON) / 2;
            if (icon != null) {
                icon.setLayoutDirection(getLayoutDirection());
                icon.setBounds(w / 2 - half, h / 2 - half, w / 2 + half, h / 2 + half);
                icon.draw(k);
            }
            if (track != null) {
                int tw = track.getIntrinsicWidth(), x = s.rtl ? s.px(sidePad) : w - s.px(sidePad) - tw;
                track.setBounds(x, 0, x + tw, h);
                track.setState(on.getAsBoolean() ? new int[]{android.R.attr.state_checked} : new int[0]);
                track.setLayoutDirection(getLayoutDirection());
                track.draw(k);
            }
            if (chip() > 0) letter(k, w, h);
            if (dot) { paint.setColor(Look.two()); k.drawCircle(w / 2f + (s.rtl ? -1 : 1) * s.px(12), h / 2f - s.px(11), s.px(4.5f), paint); }
            super.onDraw(k);
        }

        private void letter(Canvas k, float w, float h) {
            float chip = chip(), text = Math.min(getLayout() == null ? 0 : getLayout().getLineWidth(0), w), gap = getTextSize() * .32f, r = Math.min(getTextSize(), s.px(16)) * .6f;
            float x = (w - chip - gap - text) / 2;
            if (s.rtl) x = w - x - chip;
            paint.setColor(getCurrentTextColor());
            k.drawRoundRect(x, h / 2 - r, x + chip, h / 2 + r, r, r, paint);
            Paint p = letterPaint();
            p.setColor(kind == Skin.Kind.MAIN || isFocused() ? Look.hi() : Look.deep());
            k.drawText(letter, x + (chip - p.measureText(letter)) / 2, h / 2 - (p.ascent() + p.descent()) / 2, p);
        }
    }

    /** A switch: a leaning track with a leaning knob that slides over and lights up */
    public static final class Track extends Drawable {
        private static final int SLIDE_MS = 160;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final float unit;
        private float at = -1;   // where the knob is, 0 to 1; below 0 until it is first drawn
        private long last;

        public Track(float unit) { this.unit = unit; }

        @Override public int getIntrinsicWidth() { return Math.round(44 * unit); }
        @Override public int getIntrinsicHeight() { return Math.round(24 * unit); }
        @Override public boolean isStateful() { return true; }
        @Override protected boolean onStateChange(int[] state) { invalidateSelf(); return true; }

        @Override public void draw(Canvas k) {
            boolean checked = false, enabled = getCallback() == null;
            for (int s : getState()) { checked |= s == android.R.attr.state_checked; enabled |= s == android.R.attr.state_enabled; }
            slide(checked);
            Rect b = getBounds();
            boolean rtl = getLayoutDirection() == View.LAYOUT_DIRECTION_RTL;
            float w = 44 * unit, h = 24 * unit, x = b.exactCenterX() - w / 2, y = b.exactCenterY() - h / 2, knob = 18 * unit, edge = 3 * unit, r = 8 * unit;
            int n = k.save();
            k.translate(0, b.exactCenterY());
            k.skew(rtl ? Skin.LEAN : -Skin.LEAN, 0);
            k.translate(0, -b.exactCenterY());
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(Look.mix(Look.part(0xff000000, .55f), Look.hi(), at));
            k.drawRoundRect(x, y, x + w, y + h, r, r, paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(1.5f * unit);
            paint.setColor(Look.line());
            k.drawRoundRect(x, y, x + w, y + h, r, r, paint);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(Look.part(Look.mix(0xffffffff, Look.deep(), at), enabled ? 1 : .5f));
            float way = w - 2 * edge - knob, left = x + edge + (rtl ? way * (1 - at) : way * at);
            k.drawRoundRect(left, y + edge, left + knob, y + edge + knob, 6 * unit, 6 * unit, paint);
            k.restoreToCount(n);
        }

        private void slide(boolean checked) {
            float goal = checked ? 1 : 0;
            long now = android.os.SystemClock.uptimeMillis();
            if (at < 0 || !android.animation.ValueAnimator.areAnimatorsEnabled() || getCallback() == null) at = goal;
            else if (at != goal) {
                float step = Math.min(32, now - last) / (float) SLIDE_MS;
                at = goal > at ? Math.min(goal, at + step) : Math.max(goal, at - step);
                if (at != goal) invalidateSelf();
            }
            last = now;
        }

        @Override public void setAlpha(int a) { }
        @Override public void setColorFilter(ColorFilter f) { }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }
}
