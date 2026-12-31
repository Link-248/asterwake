package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.ui.HintBar;
import dev.nxnative.android.ui.Look;
import dev.nxnative.android.ui.Skin;
import dev.nxnative.android.ui.Sky;
import dev.nxnative.android.ui.Slab;
import dev.nxnative.android.ui.Slant;
import dev.nxnative.android.ui.Tabs;
import dev.nxnative.android.ui.Ui;

import android.annotation.SuppressLint;
import android.graphics.Insets;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowMetrics;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;
import java.util.function.IntConsumer;
import java.util.function.Supplier;

/**
 * A page of the Groups look: its sections' names across the top, the open one's rows below them. A game's page has the game's picture with its name and buttons
 * and takes its colours; Asterwake's settings have a colour for each section. Wide, a panel at the end says what the chosen row is for.
 */
@SuppressLint("ViewConstructor")
public class GroupsPage extends FrameLayout implements Ui.Setting.RowPage {
    private static final int LIVE_MS = 700, SLIDE_MS = 200;
    private static final float WHO = 236, ROWS_AT = 232, ROWS_TOP = 54, SIDE_PANEL = 214, SETTINGS_PANEL = 262, PHONE_ART = 330, PHONE_TABS = 60, BACK = 48;
    /** The page and section shown last: the next one's marker glides from there */
    private static String shown = "";
    private static int shownPart;

    /** One section: its name, a line on what is in it, and its colours (null: the game's) */
    static final class Part {
        final String name, about;
        final int[] look;
        Part(String name, String about, int[] look) { this.name = name; this.about = about; this.look = look; }
    }

    private static final class Act {
        final Supplier<String> label;
        final String letter;
        final int key;
        final OnClickListener act;
        Slab.Btn btn;
        Act(Supplier<String> label, String letter, int key, OnClickListener act) { this.label = label; this.letter = letter; this.key = key; this.act = act; }
    }

    final LinearLayout pane;
    public final Ui.PadScroll scroll;

    final MainActivity a;
    private final List<Part> parts;
    private final int open;
    private final IntConsumer pick;
    private final String name;
    private final Supplier<String> line;
    public final Runnable back;
    private final List<Act> acts = new ArrayList<>();
    private final Rect placed = new Rect();
    Insets edge = Insets.NONE;
    Slab s;
    float across, high;
    public Slant art;
    Drawable cover;
    private TextView lineText, helpTitle, helpText, helpValue;
    private Ui.Setting touched;

    private final Runnable live = new Runnable() {
        @Override public void run() {
            tick();
            postDelayed(this, LIVE_MS);
        }
    };

    /** What can change while the page is open: the buttons' words, a button without words being away */
    void tick() {
        for (Act x : acts) if (x.btn != null) {
            String words = x.label.get();
            if (words != null && !TextUtils.equals(x.btn.getText(), words)) x.btn.setText(words);
            if (x.btn.getVisibility() != (words == null ? GONE : VISIBLE)) x.btn.setVisibility(words == null ? GONE : VISIBLE);
        }
        String says = line.get();
        if (lineText != null) { say(lineText, says == null ? "" : says); lineText.setVisibility(lineText.length() == 0 ? GONE : VISIBLE); }
        help();
    }

    /** @param line what stands under the page's name */
    GroupsPage(MainActivity a, List<Part> parts, int open, IntConsumer pick, String name, Supplier<String> line, Runnable back) {
        super(a);
        this.a = a;
        this.parts = parts;
        this.open = open;
        this.pick = pick;
        this.name = name;
        this.line = line;
        this.back = back;
        setClipChildren(false);
        scroll = new Ui.PadScroll(a) {
            @Override public View focusSearch(View focused, int dir) {   // down stays in the section, unless a button stands under all of it (GroupsWork)
                View to = super.focusSearch(focused, dir);
                return dir != View.FOCUS_DOWN || to == null || holds(to) || !canScrollVertically(1) && below(to) ? to : focused;
            }

            private boolean below(View v) {
                int[] own = new int[2], other = new int[2];
                getLocationInWindow(own);
                v.getLocationInWindow(other);
                return other[1] >= own[1] + getHeight();
            }
        };
        scroll.setClipToPadding(false);
        scroll.setVerticalScrollBarEnabled(false);
        scroll.setOverScrollMode(View.OVER_SCROLL_NEVER);
        scroll.setVerticalFadingEdgeEnabled(true);
        scroll.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> v.setClipBounds(new Rect(-s.px(16), 0, r - l + s.px(16), b - t)));   // rows lean over the sides, but end above and below
        pane = new LinearLayout(a);
        pane.setClipToPadding(false);
        pane.setClipChildren(false);
        pane.setOrientation(LinearLayout.VERTICAL);
        scroll.addView(pane, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        measureWindow();
        scroll.setFadingEdgeLength(s.px(16));
        Ui.Setting.hush = s.wide;   // the panel says what the selected row does
        Look.wideRows = parts.isEmpty() || settings();
        if (settings()) Look.set(parts.get(open).look, true);
    }

    /** Asterwake's own pages have colours of their own, a game's page has the game's */
    private boolean settings() { return !parts.isEmpty() && parts.get(open).look != null; }

    private boolean holds(View v) {
        for (android.view.ViewParent p = v == null ? null : v.getParent(); p != null; p = p.getParent()) if (p == scroll) return true;
        return false;
    }

    /** A button of the page, the first one being the main one. A letter is shown and its key works only where there is a controller. */
    void act(Supplier<String> label, String letter, int key, OnClickListener act) { acts.add(new Act(label, letter, key, act)); }

    /** The game's picture, and the page's colours from it */
    void cover(String id, Drawable d) {
        cover = d;
        Look.set(Look.of(id, d), true);
        if (art != null) art.show(d, true);
    }

    public boolean key(KeyEvent e) {
        for (Act x : acts) if (x.key == e.getKeyCode() && x.btn != null && x.btn.getVisibility() == VISIBLE) {
            if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) x.btn.performClick();
            return true;
        }
        return false;
    }

    // ---- Where everything is ----

    private boolean measureWindow() {
        WindowMetrics m = a.getWindowManager().getCurrentWindowMetrics();
        Rect r = new Rect(m.getBounds());
        if (getWidth() > 0 && getHeight() > 0) r.set(0, 0, getWidth(), getHeight());
        else r.offsetTo(0, 0);
        WindowInsets in = getRootWindowInsets() == null ? m.getWindowInsets() : getRootWindowInsets();
        Insets e = in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        if (s != null && r.equals(placed) && e.equals(edge)) return false;
        placed.set(r);
        edge = e;
        s = new Slab(a, r.width(), r.height());
        across = r.width() / s.unit;
        high = r.height() / s.unit;
        return true;
    }

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        Look.on(this);
        if (getChildCount() == 0) {   // attached again while it fades out (PageTurn): it stays as it is
            measureWindow();
            arrange();
            enter();
        }
        post(live);
        getViewTreeObserver().addOnPreDrawListener(follow);
    }

    @Override protected void onDetachedFromWindow() {
        removeCallbacks(live);
        getViewTreeObserver().removeOnPreDrawListener(follow);
        super.onDetachedFromWindow();
    }

    @Override protected void onSizeChanged(int w, int h, int ow, int oh) { super.onSizeChanged(w, h, ow, oh); post(this::again); }
    @Override public WindowInsets onApplyWindowInsets(WindowInsets in) { post(this::again); return super.onApplyWindowInsets(in); }

    private void again() {
        if (!isAttachedToWindow() || !measureWindow()) return;
        View f = scroll.findFocus();
        boolean elsewhere = f == null && hasFocus();
        arrange();
        if (f != null) f.requestFocus();
        else if (elsewhere) focusMain();
    }

    /** The main button, the first one that is there */
    boolean focusMain() {
        for (Act x : acts) if (x.btn != null && x.btn.getVisibility() == VISIBLE) return x.btn.requestFocus();
        return false;
    }

    private void arrange() {
        removeAllViews();
        for (Act x : acts) x.btn = null;
        art = null;
        lineText = helpTitle = helpText = helpValue = null;
        addView(new Sky(a, true), new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        body();
        Slab.Btn leave = Slab.Btn.icon(s, R.drawable.line_back, Tx.s(R.string.common_back), v -> back.run());
        if (art != null) leave.setBackground(new Skin(s, Skin.Kind.PANEL, 11));   // over a picture of any brightness
        s.put(this, leave, (art == null ? 4 : 10) + edge.left / s.unit, (art == null ? 4 : 8) + edge.top / s.unit, BACK, BACK - 4);
        tick();
    }

    void body() {
        if (settings()) settingsBody();
        else if (s.wide) wideBody();
        else phoneBody();
    }

    /** The marker under the names, on its way from the section before this one */
    private void tabs(float x, float y, float w) {
        List<String> names = new ArrayList<>();
        for (Part p : parts) names.add(p.name);
        int from = shown.equals(name) && shownPart < parts.size() ? shownPart : open;
        Tabs t = new Tabs(s, names, null, s.wide ? 9 : 12, from, pick);
        t.put(this, x, y, w);
        t.post(() -> t.open(open, true));
    }

    /** A new section's rows slide in from its side */
    private void enter() {
        int from = shown.equals(name) ? Integer.signum(open - shownPart) : 0;
        shown = name;
        shownPart = open;
        if (from == 0 || !android.animation.ValueAnimator.areAnimatorsEnabled()) return;
        pane.setTranslationX(from * (s.rtl ? -1 : 1) * s.px(24));
        pane.setAlpha(.3f);
        pane.animate().translationX(0).alpha(1).setDuration(SLIDE_MS).setInterpolator(Look.EASE).start();
    }

    private void rows(float x, float y, float w) {
        float under = 14 + edge.bottom / s.unit;
        pane.setPadding(0, 0, 0, s.px(under));
        s.put(this, scroll, x, y, w, high - y);
    }

    private void settingsBody() {
        float left = edge.left / s.unit, top = edge.top / s.unit, end = edge.right / s.unit;
        if (s.wide) {
            tabs(left + 52, top + 2, across - left - end - 60);
            float w = across - left - end - SETTINGS_PANEL - 24;
            rows(left + 10, top + ROWS_TOP, w);
            panel(left + 10 + w + 6, SETTINGS_PANEL);
            return;
        }
        TextView title = s.words(name, 20, Slab.HEAVY, 1);
        title.setAccessibilityHeading(true);
        title.setGravity(Gravity.CENTER_VERTICAL);
        s.put(this, title, 56, top + 4, across - 72, 44);
        tabs(8, top + PHONE_TABS - 4, across - 16);
        rows(10, top + 112, across - 20);
    }

    private void wideBody() {
        float left = edge.left / s.unit, top = edge.top / s.unit, end = edge.right / s.unit;
        art = new Slant(s, -60, -8, 24, -8, 22, 6.1f, 0).edges(5, 0, 11, 0).fade(Slant.FOOT).head(60 + edge.top / s.unit);
        art.show(cover, false);
        s.put(this, art, 0, 0, WHO + left, high);
        LinearLayout info = info(20, 2);
        for (int i = 0; i < acts.size(); i++) info.addView(button(i), under(i == 0 ? 10 : 6));
        LayoutParams lp = new LayoutParams(s.px(168), LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.START);
        lp.setMarginStart(s.px(14 + left));
        lp.bottomMargin = s.px(16) + edge.bottom;
        addView(info, lp);
        art.above(info);
        tabs(left + 244, top + 2, across - left - end - 250);
        float w = across - left - end - ROWS_AT - SIDE_PANEL - 12;
        rows(left + ROWS_AT, top + ROWS_TOP, w);
        panel(left + ROWS_AT + w + 4, SIDE_PANEL);
    }

    private void phoneBody() {
        float top = edge.top / s.unit, tall = Math.min(PHONE_ART, high * .42f) + top;
        art = new Slant(s, -20, -40, -20, 34, 26, 0, 5.5f).edges(0, 5, 0, 11).fade(Slant.FOOT).head(edge.top / s.unit);
        art.show(cover, false);
        s.put(this, art, 0, 0, across, tall);
        LinearLayout info = info(28, 2), row = new LinearLayout(a);
        row.setClipChildren(false);
        for (int i = 0; i < acts.size(); i++) {
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, s.px(48 * Math.max(1, s.text * .9f)), i == 0 ? 1.5f : 1);
            if (i > 0) lp.setMarginStart(s.px(8));
            row.addView(button(i), lp);
        }
        info.addView(row, under(10));
        LayoutParams lp = new LayoutParams(LayoutParams.MATCH_PARENT, s.px(tall - 50), Gravity.TOP);
        lp.setMargins(s.px(16) + edge.left, 0, s.px(16) + edge.right, 0);
        info.setGravity(Gravity.BOTTOM);
        addView(info, lp);
        art.above(info);
        tabs(8, tall + 8, across - 16);
        rows(10, tall + 60, across - 20);
    }

    /** The page's name and the line under it */
    private LinearLayout info(float size, int lines) {
        LinearLayout info = new LinearLayout(a);
        info.setOrientation(LinearLayout.VERTICAL);
        info.setClipChildren(false);
        TextView title = s.words(name, size, Slab.HEAVY, lines + 1);
        title.setAccessibilityHeading(true);
        info.addView(title);
        lineText = s.words("", 14, Slab.BOLD, 2);
        lineText.setEllipsize(null);
        info.addView(lineText, under(3));
        return info;
    }

    LinearLayout.LayoutParams under(float gap) {
        LinearLayout.LayoutParams lp = Ui.fill();
        lp.topMargin = s.px(gap);
        return lp;
    }

    Slab.Btn button(int i) { return button(i, 6); }

    Slab.Btn button(int i, float padding) {
        Act x = acts.get(i);
        x.btn = new Slab.Btn(s, "", i == 0 ? Skin.Kind.MAIN : Skin.Kind.PLAIN, i == 0 ? 20 : 15, padding, x.act);
        x.btn.setMinHeight(s.px(i == 0 || !s.wide ? 48 : 44));
        x.btn.setMaxLines(2);
        x.btn.setEllipsize(null);
        s.shrink(x.btn);
        if (HintBar.hasPad(a) && x.letter != null) x.btn.letter(x.letter);
        return x.btn;
    }

    final String name() { return name; }
    final int actCount() { return acts.size(); }

    // ---- The panel that explains the chosen row ----

    private void panel(float x, float w) {
        Slant glass = new Slant(s, 14, 0, -40, 0, 22, 5.5f, 0).edges(-5, 0, 0, 0);
        float y = ROWS_TOP + 2 + edge.top / s.unit, h = high - y + 8;   // to the screen's edge, as the picture at the other side
        s.put(this, glass, x, y, w + 14 + edge.right / s.unit, h);
        LinearLayout in = new LinearLayout(a);
        in.setOrientation(LinearLayout.VERTICAL);
        in.addView(helpTitle = s.words("", 18, Slab.BOLD, 3));
        in.addView(helpValue = s.words("", 16, Slab.BOLD, 4), under(6));
        in.addView(helpText = s.words("", 14, Slab.SEMI, 14), under(8));
        in.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);   // a screen reader hears it at the row
        s.put(this, in, x + 46, y + 16, w - 56, h - 32 - edge.bottom / s.unit);
        helpText.setTextColor(0xffe6e0ee);
    }

    /** The panel follows the selected row */
    private final android.view.ViewTreeObserver.OnPreDrawListener follow = () -> { help(); return true; };

    private void help() {
        if (helpTitle == null) return;
        View f = scroll.findFocus();
        if (f instanceof Ui.Setting.Row) touched = null;
        else if (isInTouchMode()) pressed(pane);
        Ui.Setting on = f instanceof Ui.Setting.Row r ? r.of : touched;
        Part p = parts.get(open);
        say(helpTitle, on == null ? p.name : on.title.getText().toString());
        String now = on != null ? on.now() : settings() && line.get() != null ? line.get() : "";
        say(helpValue, now);
        helpValue.setVisibility(now.isEmpty() ? GONE : VISIBLE);
        if (helpValue.getCurrentTextColor() != Look.hi()) helpValue.setTextColor(Look.hi());
        say(helpText, on == null ? p.about : on.helper().toString());
    }

    /** Under a finger no row keeps the focus: the last one touched is the one the panel explains */
    private void pressed(ViewGroup in) {
        for (int i = 0; i < in.getChildCount(); i++) {
            View v = in.getChildAt(i);
            if (v instanceof Ui.Setting.Row r) { if (r.isPressed()) touched = r.of; }
            else if (v instanceof ViewGroup g) pressed(g);
        }
    }

    static void say(TextView t, String words) { if (!TextUtils.equals(t.getText(), words)) t.setText(words); }

    @Override public boolean explains() { return s.wide; }
}
