package dev.nxnative.android.ui;

import android.animation.ValueAnimator;
import android.annotation.SuppressLint;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.style.RelativeSizeSpan;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;
import java.util.function.IntConsumer;

/** The names across the top, one of them open; the bright shape under it glides to the next. More names than fit are swiped. */
@SuppressLint("ViewConstructor")
public final class Tabs extends HorizontalScrollView {
    static final float HIGH = 48, RING = 36, MARK = 22, GAP = 3;
    private final Slab s;
    private final Row row;
    private final List<Tab> tabs = new ArrayList<>();
    private int open;

    /** @param counts how many things are under each name, or null */
    public Tabs(Slab s, List<String> names, List<String> counts, float pad, int open, IntConsumer pick) {
        super(s.c);
        this.s = s;
        this.open = open;
        setHorizontalScrollBarEnabled(false);
        setOverScrollMode(OVER_SCROLL_NEVER);
        setFocusable(false);
        setClipToPadding(false);
        setClipChildren(false);   // the chosen name's shape leans over the row's ends
        setHorizontalFadingEdgeEnabled(true);
        setFadingEdgeLength(s.px(20));
        row = new Row();
        for (int i = 0; i < names.size(); i++) {
            int which = i;
            Tab t = new Tab(names.get(i), counts == null ? null : counts.get(i), pad);
            t.setOnClickListener(v -> pick.accept(which));
            tabs.add(t);
            row.addView(t, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.MATCH_PARENT));
        }
        addView(row, new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.MATCH_PARENT));
        for (Tab t : tabs) t.ink();
    }

    /** Puts the names there; with a controller they stand between its L and R, which go to the tab at that side (MainActivity.turnTab) */
    public void put(ViewGroup in, float x, float y, float w) {
        if (tabs.size() < 2 || !HintBar.hasPad(s.c)) { s.put(in, this, x, y, w, HIGH); return; }
        LinearLayout all = new LinearLayout(s.c);
        all.setClipChildren(false);
        int side = s.px(MARK + GAP);
        LinearLayout.LayoutParams names = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.MATCH_PARENT), last = mark();
        names.setMarginEnd(side);   // kept free for the second mark, which then moves back into it
        last.setMarginStart(s.px(GAP) - side);
        all.addView(letter(s.rtl ? "R" : "L"), mark());
        all.addView(this, names);
        all.addView(letter(s.rtl ? "L" : "R"), last);
        ((LinearLayout.LayoutParams) all.getChildAt(0).getLayoutParams()).setMarginEnd(s.px(GAP));
        s.put(in, all, x, y, w, HIGH);
    }

    private LinearLayout.LayoutParams mark() {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(s.px(MARK), s.px(MARK - 2));
        lp.gravity = Gravity.CENTER_VERTICAL;
        return lp;
    }

    private TextView letter(String l) {
        TextView t = s.words(l, 13, Slab.BOLD, 1);
        t.setTextAlignment(TEXT_ALIGNMENT_GRAVITY);
        t.setGravity(Gravity.CENTER);
        android.graphics.drawable.GradientDrawable plate = new android.graphics.drawable.GradientDrawable();
        plate.setColor(0x33ffffff);
        plate.setCornerRadius(s.px(7));
        t.setBackground(plate);
        t.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        return t;
    }

    public TextView at(int i) { return tabs.get(i); }

    void count(int i, String count) { tabs.get(i).says(count); }

    public void open(int i, boolean animate) {
        if (i == open) return;
        open = i;
        for (Tab t : tabs) t.ink();
        row.glide(animate);
        show(animate);
    }

    private void show(boolean animate) {
        TextView t = tabs.get(open);
        int x = t.getLeft() - (getWidth() - t.getWidth()) / 2;
        if (animate) smoothScrollTo(x, 0); else scrollTo(x, 0);
    }

    @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {
        super.onLayout(changed, l, t, r, b);
        edges();
        if (changed) { row.glide(false); show(false); }
    }

    @Override protected void onScrollChanged(int x, int y, int ox, int oy) { super.onScrollChanged(x, y, ox, oy); edges(); }

    /** Names that go on past an end stop there; the chosen one's shape may lean over the first and last */
    private void edges() {
        int over = s.px(6), left = canScrollHorizontally(-1) ? 0 : over, right = canScrollHorizontally(1) ? 0 : over;
        setClipBounds(new android.graphics.Rect(-left, 0, getWidth() + right, getHeight()));
    }

    private final class Tab extends TextView implements PadFocus.OwnRing, Look.Inked {
        private final String name;

        Tab(String name, String count, float pad) {
            super(s.c);
            this.name = name;
            s.style(this, 16, 0xffffffff, Slab.BOLD);
            setGravity(Gravity.CENTER);
            setMaxLines(count == null ? 2 : 1);
            if (count == null && getPaint().measureText(name) > s.px(84)) {
                setMaxWidth(s.px(84 + 2 * pad));
                s.shrink(this);
            }
            setPadding(s.px(pad), 0, s.px(pad), 0);
            setFocusable(true);
            setDefaultFocusHighlightEnabled(false);
            Slab.press(this, .95f);
            says(count);
        }

        void says(String count) {
            if (count == null) { setText(name); return; }
            SpannableStringBuilder t = new SpannableStringBuilder(name).append(' ');
            int from = t.length();
            t.append(count);
            t.setSpan(new RelativeSizeSpan(.78f), from, t.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            if (!t.toString().contentEquals(getText())) setText(t);
        }

        @Override public void ink() {
            boolean on = tabs.indexOf(this) == open;
            setSelected(on);
            setTextColor(on ? Look.deep() : 0xffffffff);
        }

        @Override protected void drawableStateChanged() { super.drawableStateChanged(); if (row != null) row.invalidate(); }
    }

    private final class Row extends LinearLayout {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF ring = new RectF(), from = new RectF();
        private ValueAnimator move;

        Row() { super(s.c); setWillNotDraw(false); }

        void glide(boolean animate) {
            TextView t = tabs.get(open);
            RectF to = new RectF(t.getLeft(), 0, t.getRight(), 0);
            if (move != null) move.cancel();
            if (!animate || ring.isEmpty() && ring.width() == 0 || !ValueAnimator.areAnimatorsEnabled()) { ring.set(to); invalidate(); return; }
            from.set(ring);
            move = ValueAnimator.ofFloat(0, 1).setDuration(Look.GLIDE_MS);
            move.setInterpolator(Look.EASE);
            move.addUpdateListener(a -> {
                float at = (float) a.getAnimatedValue();
                ring.set(from.left + (to.left - from.left) * at, 0, from.right + (to.right - from.right) * at, 0);
                invalidate();
            });
            move.start();
        }

        @Override protected void onDraw(Canvas k) {
            shape(k, ring.left, ring.right, tabs.get(open).isFocused() ? 0xffffffff : Look.hi(), false);
            for (Tab t : tabs) if (t.isFocused()) shape(k, t.getLeft(), t.getRight(), Look.two(), true);
        }

        private void shape(Canvas k, float left, float right, int colour, boolean line) {
            float half = RING * s.unit * Math.max(1, .5f + s.text / 2) / 2, y = getHeight() / 2f, in = line ? 1.5f * s.unit : 0;
            int n = k.save();
            k.translate(0, y);
            k.skew(s.rtl ? Skin.LEAN : -Skin.LEAN, 0);
            paint.setColor(colour);
            paint.setStyle(line ? Paint.Style.STROKE : Paint.Style.FILL);
            paint.setStrokeWidth(3 * s.unit);
            k.drawRoundRect(left + in, -half + in, right - in, half - in, 11 * s.unit, 11 * s.unit, paint);
            k.restoreToCount(n);
        }
    }
}
