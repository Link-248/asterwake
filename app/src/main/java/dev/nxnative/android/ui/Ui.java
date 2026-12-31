package dev.nxnative.android.ui;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewParent;
import android.view.WindowInsets;
import android.view.accessibility.AccessibilityNodeInfo;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;

/**
 * The launcher's building blocks, in code like the rest of the launcher (no layouts, no AndroidX), in the banana palette (res/values/colors.xml, values-night for dark
 * mode; themes.xml's Theme.Banana). One small design system so every screen looks the same:
 * <ul>
 * <li>Type: page title 24 sp heavy, heading 18 sp bold, body 15 sp, small 13 sp, section label 12 sp caps; buttons 15 sp semibold, one line.</li>
 * <li>Shapes: cards 20 dp corners with a hairline edge; buttons and icon buttons 14 dp corners (a card's big action 16 dp).</li>
 * <li>Spacing: every page has the same gutter (20 dp, 16 dp on a narrow screen), the same header (Ui.header: 56 dp, 8 dp under the status bar); cards 18 dp inside,
 * 12 dp between cards, 24 dp before a section label.</li>
 * <li>Button and header icons are vector drawables (res/drawable/ic_*.xml) tinted from the palette, so they look the same on every phone; list rows keep their
 * emoji tiles.</li>
 * </ul>
 */
public final class Ui {
    private Ui() {}

    public enum Kind { PRIMARY, TONAL, SOFT, DANGER, QUIET }   // SOFT: an outlined button for use on a tinted surface

    public static final int GAP = 12, SECTION_GAP = 24;

    public static int dp(Context c, float v) { return Math.round(v * c.getResources().getDisplayMetrics().density); }
    public static int col(Context c, int res) { return night == null ? c.getColor(res) : inLook(c, res); }

    public static boolean rtl(Context c) { return c.getResources().getConfiguration().getLayoutDirection() == View.LAYOUT_DIRECTION_RTL; }

    /** The Groups look: a palette colour's place is taken by one of the colours on the screen now (Look) */
    private static int inLook(Context c, int res) {
        int to = night.get(res, res);
        if (to == R.color.groups_night) return Look.night();
        if (to == R.color.groups_lilac) return Look.hi();
        if (to == R.color.groups_row) return Look.panel();
        if (to == R.color.groups_second) return Look.button();
        return c.getColor(to);
    }

    /** Its size in sp: Barlow is narrow, so it is drawn a little larger where the words are written in its letters */
    private static float sp(float size) { return size * letters; }

    // ---- The Groups look: the same building blocks in the colours of the game in front, in Barlow Condensed ----

    private static final float BARLOW = 1.17f;
    private static final java.util.Set<String> OTHER_LETTERS = java.util.Set.of("ru", "uk", "ja", "ko", "zh", "ar");
    private static android.util.SparseIntArray night;   // a palette colour and the one the Groups look has in its place (null: the look is off)
    private static final Typeface[] barlow = new Typeface[3];   // by Slab.BOLD, SEMI and HEAVY
    private static float letters = 1;

    public static boolean groups() { return night != null; }

    /** Turns the Groups look on or off for every view made from now on */
    public static void groups(Context c, boolean on) {
        letters = on && !OTHER_LETTERS.contains(c.getResources().getConfiguration().getLocales().get(0).getLanguage()) ? BARLOW : 1;
        if (!on) { night = null; return; }
        for (int k = 0; k < barlow.length; k++) barlow[k] = Slab.face(c, k);
        int[][] map = {
            {R.color.bn_bg, R.color.groups_night}, {R.color.bn_card, R.color.groups_row}, {R.color.bn_card_stroke, R.color.groups_second},
            {R.color.bn_tint, R.color.groups_second}, {R.color.bn_banana, R.color.groups_lilac}, {R.color.bn_accent, R.color.groups_lilac},
            {R.color.bn_on_banana, R.color.groups_night}, {R.color.bn_text, R.color.groups_white}, {R.color.bn_text_2, R.color.groups_line},
            // The look is dark also on a phone in light mode: the notices' tints and the state colours too, or their white words stand on a pale ground
            {R.color.bn_warn_tint, R.color.groups_warn_tint}, {R.color.bn_danger_tint, R.color.groups_danger_tint}, {R.color.bn_danger, R.color.groups_danger},
            {R.color.bn_leaf, R.color.groups_leaf}, {R.color.bn_on_leaf, R.color.groups_night}, {R.color.bn_banana_deep, R.color.groups_lilac},
        };
        android.util.SparseIntArray colors = new android.util.SparseIntArray(map.length);
        for (int[] m : map) colors.put(m[0], m[1]);
        night = colors;
    }

    public static GradientDrawable round(int fill, float radiusPx, int stroke, int strokePx) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radiusPx);
        if (strokePx > 0) g.setStroke(strokePx, stroke);
        return g;
    }

    /** A touch ripple in peel brown over a shape (the shape is its mask) */
    public static Drawable ripple(Context c, GradientDrawable shape) {
        GradientDrawable mask = new GradientDrawable();   // an opaque copy of the shape: a transparent button (QUIET) still shows its ripple
        mask.setColor(Color.BLACK);
        mask.setCornerRadius(shape.getCornerRadius());
        return new RippleDrawable(ColorStateList.valueOf(groups() ? 0x33FFFFFF : 0x336B4423), shape, mask);
    }

    public static Typeface face(int weight) {
        if (groups()) return barlow[weight >= 800 ? Slab.HEAVY : weight >= 700 ? Slab.BOLD : Slab.SEMI];
        return Typeface.create(Typeface.SANS_SERIF, weight, false);
    }

    /** A vector icon (res/drawable/ic_*.xml) tinted with a palette color */
    public static Drawable icon(Context c, int drawable, int colorRes) {
        Drawable d = c.getDrawable(drawable).mutate();
        d.setTint(col(c, colorRes));
        return d;
    }

    // ---- Text ----

    public static TextView text(Context c, CharSequence s, float sp, int colorRes, int weight) {
        TextView t = new TextView(c);
        t.setText(s);
        t.setTextSize(sp(sp));
        t.setTextColor(col(c, colorRes));
        t.setTypeface(face(weight));
        t.setLineSpacing(0, 1.1f);
        return t;
    }

    static TextView title(Context c, CharSequence s) {
        TextView t = text(c, s, 24, R.color.bn_text, 800);
        t.setLetterSpacing(-0.01f);
        t.setMaxLines(2);   // a long title wraps (two lines) rather than ends in an ellipsis
        t.setEllipsize(TextUtils.TruncateAt.END);
        return t;
    }
    public static TextView heading(Context c, CharSequence s) { return text(c, s, 18, R.color.bn_text, 700); }
    public static TextView body(Context c, CharSequence s) { return text(c, s, 15, R.color.bn_text, 400); }
    public static TextView small(Context c, CharSequence s) { return text(c, s, 13, R.color.bn_text_2, 400); }

    /** A rounded little label (the build tag, a step) */
    public static TextView chip(Context c, CharSequence s) {
        TextView t = text(c, s, 12, R.color.bn_text_2, 600);
        t.setBackground(round(col(c, R.color.bn_tint), dp(c, 999), 0, 0));
        t.setPadding(dp(c, 10), dp(c, 5), dp(c, 10), dp(c, 5));
        return t;
    }

    /** A group's label above its card (the settings page, a sheet) */
    public static TextView section(Context c, CharSequence s) {
        TextView t = text(c, s, 12, R.color.bn_text_2, 700);
        t.setAllCaps(true);
        t.setLetterSpacing(0.08f);
        t.setPadding(dp(c, 4), 0, 0, 0);
        t.setAccessibilityHeading(true);
        t.setTag("section");   // the wide Settings page splits its column at these (MainActivity.buildSettings)
        return t;
    }

    /** A short state: a colored dot and a word (Ready, Shaders needed, …) */
    public static TextView status(Context c, CharSequence s, int colorRes) {
        TextView t = text(c, "", 13, colorRes, 600);
        status(t, s, colorRes);
        return t;
    }

    public static void status(TextView t, CharSequence s, int colorRes) {
        t.setText("●  " + s);
        t.setContentDescription(s);   // the dot is decoration: a screen reader says the state only
        t.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);   // the state changes while the screen shows (Checking… → Ready): said when it does
        t.setTextColor(col(t.getContext(), colorRes));
    }

    /**
     * Details, closed by default: a "Details" text button that opens the technical part of a message (file paths, a tool's last error line, build IDs, the logs'
     * folder) as selectable text with Copy, so the main text stays short and plain and the rest can still be read, copied and sent with a report. set("") hides it all
     */
    public static final class Details extends LinearLayout {
        public final Button toggle;
        public final TextView text;
        public final Button copy;

        Details(Context c) {
            super(c);
            setOrientation(VERTICAL);
            toggle = button(c, Tx.s(R.string.game_details), Kind.QUIET, v -> open(!isOpen()));
            toggle.setPadding(dp(c, 4), 0, dp(c, 4), 0);
            addView(toggle, wrap());
            text = small(c, "");
            text.setTextIsSelectable(true);
            text.setVisibility(GONE);
            addView(text, fill());
            copy = button(c, Tx.s(R.string.common_copy_details), Kind.QUIET, v -> {
                android.content.ClipboardManager cm = c.getSystemService(android.content.ClipboardManager.class);
                if (cm != null) cm.setPrimaryClip(android.content.ClipData.newPlainText("Banana Native details", text.getText()));
                android.widget.Toast.makeText(c, Tx.s(R.string.common_details_copied), android.widget.Toast.LENGTH_SHORT).show();
            });
            copy.setPadding(dp(c, 4), 0, dp(c, 4), 0);
            copy.setVisibility(GONE);
            addView(copy, wrap());
            open(false);
        }

        boolean isOpen() { return text.getVisibility() == VISIBLE; }

        void open(boolean on) {
            text.setVisibility(on ? VISIBLE : GONE);
            copy.setVisibility(on ? VISIBLE : GONE);
            toggle.setText(on ? Tx.s(R.string.common_hide_details) : Tx.s(R.string.common_details));
            toggle.setContentDescription(on ? Tx.s(R.string.common_hide_details) : Tx.s(R.string.common_show_details));
        }

        /** The details to show (the view hides when there are none); an open view stays open */
        public Details set(CharSequence s) {
            boolean none = s == null || s.length() == 0;
            if (!none && !s.toString().contentEquals(text.getText())) text.setText(s);
            setVisibility(none ? GONE : VISIBLE);
            return this;
        }
    }

    public static Details details(Context c, CharSequence s) { return new Details(c).set(s); }

    /**
     * A message with its details apart: the plain text (what happened, what to do) and Details below it (closed). The caller adds the buttons; with none it gets OK
     */
    public static AlertDialog.Builder explain(Activity a, CharSequence title, CharSequence message, CharSequence detail) {
        return explain(a, title, message, detail, null);
    }

    public static AlertDialog.Builder explain(Activity a, CharSequence title, CharSequence message, CharSequence detail, View action) {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(body(a, message));
        if (detail != null && detail.length() > 0) add(box, details(a, detail), 8);
        if (action != null) add(box, action, 8);
        return sheet(a, title, box);
    }

    /** A small warning chip ("! Pack from other tools") whose tap shows the whole sentence in a small dialog */
    public static TextView warnChip(Activity a, CharSequence s, CharSequence title, CharSequence message) {
        TextView t = text(a, "!  " + s, 12, R.color.bn_text, 600);
        t.setBackground(ripple(a, round(col(a, R.color.bn_warn_tint), dp(a, 999), 0, 0)));
        t.setPadding(dp(a, 10), dp(a, 5), dp(a, 12), dp(a, 5));
        t.setSingleLine(true);
        t.setEllipsize(TextUtils.TruncateAt.END);
        t.setContentDescription(Tx.s(R.string.common_tap_for_details, s));
        t.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(title).setMessage(message).setPositiveButton(android.R.string.ok, null).show());
        return t;
    }

    /** A game's tile: the first letter of its name on banana yellow, rounded */
    public static TextView tile(Context c, String name, int sizeDp) {
        String n = name == null ? "" : name.trim();
        TextView t = text(c, n.isEmpty() ? "?" : n.substring(0, n.offsetByCodePoints(0, 1)).toUpperCase(java.util.Locale.ROOT), sizeDp * 0.4f, R.color.bn_on_banana, 800);
        t.setGravity(Gravity.CENTER);
        t.setIncludeFontPadding(false);
        t.setBackground(round(col(c, R.color.bn_banana), dp(c, 22), 0, 0));
        t.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        t.setLayoutParams(new LinearLayout.LayoutParams(dp(c, sizeDp), dp(c, sizeDp)));
        return t;
    }

    /** The picture cut to the box of its visible pixels, drawn in on the sides by a hair so no clear corner is left */
    private static android.graphics.Bitmap visibleBox(android.graphics.Bitmap b) {
        final int N = 64;
        android.graphics.Bitmap sm = android.graphics.Bitmap.createScaledBitmap(b, N, N, true);
        int x0 = N, y0 = N, x1 = -1, y1 = -1;
        for (int y = 0; y < N; y++) for (int x = 0; x < N; x++)
            if (android.graphics.Color.alpha(sm.getPixel(x, y)) > 200) { x0 = Math.min(x0, x); x1 = Math.max(x1, x); y0 = Math.min(y0, y); y1 = Math.max(y1, y); }
        if (x1 < 0 || (x0 == 0 && y0 == 0 && x1 == N - 1 && y1 == N - 1)) return b;
        int w = b.getWidth(), h = b.getHeight();
        int l = x0 * w / N, t = y0 * h / N, r = (x1 + 1) * w / N, bt = (y1 + 1) * h / N;
        int inx = Math.max(1, (r - l) / 24), iny = Math.max(1, (bt - t) / 24);
        l += inx; r -= inx; t += iny; bt -= iny;
        return r - l < 8 || bt - t < 8 ? b : android.graphics.Bitmap.createBitmap(b, l, t, r - l, bt - t);
    }

    /** The average colour of a picture's visible pixels (opaque result) */
    private static int iconBase(android.graphics.Bitmap b) {
        android.graphics.Bitmap sm = android.graphics.Bitmap.createScaledBitmap(b, 16, 16, true);
        long r = 0, g = 0, bl = 0, n = 0;
        for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
            int p = sm.getPixel(x, y);
            if (android.graphics.Color.alpha(p) < 200) continue;
            r += android.graphics.Color.red(p); g += android.graphics.Color.green(p); bl += android.graphics.Color.blue(p); n++;
        }
        return n == 0 ? 0xFF2A2A2E : android.graphics.Color.rgb((int) (r / n), (int) (g / n), (int) (bl / n));
    }

    /** The picture without round corners drawn into it (IconCorners); itself when it has none */
    public static android.graphics.Bitmap whole(android.graphics.Bitmap b) {
        if (b == null || b.getWidth() != b.getHeight() || b.hasAlpha()) return b;
        int side = b.getWidth();
        int[] p = new int[side * side];
        b.getPixels(p, 0, side, 0, 0, side, side);
        int[] full = IconCorners.fill(p, side);
        return full == p ? b : android.graphics.Bitmap.createBitmap(full, side, side, android.graphics.Bitmap.Config.ARGB_8888);
    }

    /** On a device with a controller Android's navigation line (or its buttons) would lie over the page: it stays away until a swipe from the edge brings it back.
     *  Each window decides this while it has the focus, so a pop-up asks for it too */
    public static void hideNavigation(android.view.Window w) {
        if (w == null || !HintBar.hasPad(w.getContext())) return;
        android.view.WindowInsetsController in = w.getDecorView().getWindowInsetsController();
        if (in == null) return;
        in.setSystemBarsBehavior(android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        in.hide(WindowInsets.Type.navigationBars());
    }

    /** Shows a picture (the game's icon) in a tile made by tile(), in place of its letter and with the same rounded corners. Pass null to get the letter back */
    public static void tileIcon(TextView t, android.graphics.Bitmap b) {
        Context c = t.getContext();
        if (b == null) { t.setTextColor(col(c, R.color.bn_on_banana)); t.setBackground(round(col(c, R.color.bn_banana), dp(c, 22), 0, 0)); return; }
        if (b.hasAlpha()) b = visibleBox(b);   // a picture with a clear margin (rounded corners, an inset) is cut to what it shows, so it fills the tile
        android.graphics.drawable.Drawable d = new CoverDrawable(c.getResources(), b);   // cropped to the card's shape (Card style), never stretched
        if (b.hasAlpha()) d = new android.graphics.drawable.LayerDrawable(new android.graphics.drawable.Drawable[]{new android.graphics.drawable.ColorDrawable(iconBase(b)), d});   // a picture with clear parts sits on its own colour, not on the page
        t.setBackground(d);
        t.setTextColor(android.graphics.Color.TRANSPARENT);   // only hidden, so the letter is still there if the tile is reused for another game
        t.setOutlineProvider(new android.view.ViewOutlineProvider() {
            @Override public void getOutline(View v, android.graphics.Outline o) { o.setRoundRect(0, 0, v.getWidth(), v.getHeight(), groups() ? 0 : dp(c, 22)); }
        });
        t.setClipToOutline(true);
    }

    /** A picture that fills its bounds without stretching: scaled to cover them, centred, the overflow cut (a square icon on a portrait or wide card) */
    public static final class CoverDrawable extends android.graphics.drawable.BitmapDrawable {
        private final android.graphics.Rect src = new android.graphics.Rect();
        CoverDrawable(android.content.res.Resources r, android.graphics.Bitmap b) { super(r, b); }
        @Override public void draw(android.graphics.Canvas cv) {
            android.graphics.Bitmap b = getBitmap();
            android.graphics.Rect r = getBounds();
            if (b == null || r.isEmpty()) return;
            float s = Math.max(r.width() / (float) b.getWidth(), r.height() / (float) b.getHeight());
            int w = Math.min(b.getWidth(), Math.round(r.width() / s)), h = Math.min(b.getHeight(), Math.round(r.height() / s));
            src.set((b.getWidth() - w) / 2, (b.getHeight() - h) / 2, (b.getWidth() + w) / 2, (b.getHeight() + h) / 2);
            cv.drawBitmap(b, src, r, getPaint());
        }
    }

    // ---- Containers ----

    /** A card: rounded, a hairline peel edge, vertical, 18 dp inside */
    public static LinearLayout card(Context c) {
        LinearLayout l = new LinearLayout(c);
        l.setOrientation(LinearLayout.VERTICAL);
        l.setBackground(groups() ? new Skin(dp(c, 1), rtl(c), Skin.Kind.PANEL, 14).lean(0) : round(col(c, R.color.bn_card), dp(c, 24), col(c, R.color.bn_card_stroke), dp(c, 1)));
        int p = dp(c, 14);
        l.setPadding(p, p, p, p);
        return l;
    }

    /** A card for list rows (settings, the Readiness check): the rows reach close to its edges */
    public static LinearLayout listCard(Context c) {
        LinearLayout l = card(c);
        l.setPadding(dp(c, 4), dp(c, 3), dp(c, 4), dp(c, 3));
        if (groups()) {   // every row has its own ground
            l.setBackground(null);
            l.setPadding(0, 0, 0, 0);
        }
        return l;
    }

    /** A card inside a card: the tint color, no edge */
    public static LinearLayout inner(Context c, int fillRes) {
        LinearLayout l = new LinearLayout(c);
        l.setOrientation(LinearLayout.VERTICAL);
        l.setBackground(round(col(c, fillRes), dp(c, 18), 0, 0));
        int p = dp(c, 14);
        l.setPadding(p, p, p, p);
        return l;
    }

    public static LinearLayout row(Context c) {
        LinearLayout r = new LinearLayout(c);
        r.setOrientation(LinearLayout.HORIZONTAL);
        r.setGravity(Gravity.CENTER_VERTICAL);
        return r;
    }

    /** The player's choice of touch feedback (NxApp) */
    public static java.util.function.Predicate<Context> haptics = c -> false;

    public static void feedback(View v, int effect) {
        Context c = v.getContext();
        if (v.isEnabled() && c.getPackageName().equals(android.app.Application.getProcessName()) && haptics.test(c))
            v.performHapticFeedback(effect);
    }

    public static View.OnClickListener clickFeedback(View.OnClickListener l) {
        return l == null ? null : v -> { feedback(v, android.view.HapticFeedbackConstants.VIRTUAL_KEY); l.onClick(v); };
    }

    public static LinearLayout.LayoutParams fill() { return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT); }
    public static LinearLayout.LayoutParams wrap() { return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT); }
    public static LinearLayout.LayoutParams weight() { return new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1); }

    /** Adds v to a vertical parent with a gap above it (none for the first child) */
    public static <V extends View> V add(LinearLayout parent, V v, int gapDp) { return add(parent, v, gapDp, fill()); }
    public static <V extends View> V add(LinearLayout parent, V v, int gapDp, LinearLayout.LayoutParams lp) {
        if (parent.getChildCount() > 0) lp.topMargin = dp(parent.getContext(), gapDp);
        parent.addView(v, lp);
        return v;
    }

    static View spacer(Context c) { View v = new View(c); v.setLayoutParams(new LinearLayout.LayoutParams(0, 1, 1)); return v; }

    /** A thin line between a sheet's groups */
    public static View divider(Context c) {
        View v = new View(c);
        v.setBackgroundColor(col(c, R.color.bn_card_stroke));
        v.setLayoutParams(new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(c, 1)));
        return v;
    }

    // ---- Pages ----

    /**
     * A page's scrolling column, added to a frame: the same gutter and top spacing on every screen, clear of the status bar, the navigation bar and a cutout (edge
     * to edge, targetSdk 35), at a readable width centered on a wide window, with a cream scrim under the status bar so scrolled cards never run under the clock.
     * Returns the column to fill.
     */
    public static LinearLayout page(Activity a, FrameLayout frame, int maxWidthDp) { return page(a, frame, maxWidthDp, false); }

    /** The same; with a bar below the page (ReleasePage's Update / Later), which takes the navigation bar's inset itself: the page keeps a plain 16 dp under its last row */
    public static LinearLayout page(Activity a, FrameLayout frame, int maxWidthDp, boolean barBelow) { return page(a, frame, maxWidthDp, barBelow, false); }

    /** A page that never scrolls up or down (Home: its games scroll sideways in their own row): the frame takes no vertical drag and does not move */
    private static final class FixedScroll extends ScrollView {
        FixedScroll(Context c) { super(c); }
        @Override public boolean onInterceptTouchEvent(android.view.MotionEvent e) { return false; }
        @Override public boolean onTouchEvent(android.view.MotionEvent e) { return false; }
        @Override public void scrollTo(int x, int y) { }
        /** The column is exactly as high as the window leaves: a split page's right pane then has a bound and scrolls itself, instead of growing as tall as its rows */
        @Override protected void measureChildWithMargins(View child, int widthSpec, int widthUsed, int heightSpec, int heightUsed) {
            ViewGroup.MarginLayoutParams lp = (ViewGroup.MarginLayoutParams) child.getLayoutParams();
            int w = getChildMeasureSpec(widthSpec, getPaddingLeft() + getPaddingRight() + lp.leftMargin + lp.rightMargin + widthUsed, lp.width);
            int h = Math.max(0, MeasureSpec.getSize(heightSpec) - getPaddingTop() - getPaddingBottom() - lp.topMargin - lp.bottomMargin);
            child.measure(w, MeasureSpec.makeMeasureSpec(h, MeasureSpec.EXACTLY));
        }
        @Override public boolean requestChildRectangleOnScreen(View child, android.graphics.Rect r, boolean immediate) { return false; }
    }

    /**
     * A page's scroll whose bottom the hint bar (HintBar) covers: a row the controller's focus moves to stops room px above the bottom edge, not under the bar
     * (ScrollView only keeps it inside its own edges). The column needs at least room of padding under its last row for the last one to get there
     */
    public static class PadScroll extends ScrollView {
        public int room;
        public PadScroll(Context c) { super(c); }
        @Override protected int computeScrollDeltaToGetChildRectOnScreen(android.graphics.Rect r) {
            int d = super.computeScrollDeltaToGetChildRectOnScreen(r);
            if (getChildCount() == 0) return d;
            int y = getScrollY() + d, under = r.bottom - (y + getHeight() - room);
            int max = Math.max(0, getChildAt(0).getHeight() - (getHeight() - getPaddingTop() - getPaddingBottom()));
            return under <= 0 ? d : d + Math.max(0, Math.min(under, max - y));
        }
    }

    public static LinearLayout page(Activity a, FrameLayout frame, int maxWidthDp, boolean barBelow, boolean fixed) {
        // Edge to edge on every Android: from Android 15 targetSdk 35 makes it so, but before it the window keeps its content clear of the bars itself and
        // consumes the insets, so the listener below never ran and the column had no gutter and no width limit (cards from edge to edge on Android 13)
        a.getWindow().setDecorFitsSystemWindows(false);
        hideNavigation(a.getWindow());
        View scrim = new View(a);
        scrim.setBackgroundColor((col(a, R.color.bn_bg) & 0x00FFFFFF) | 0xEE000000);
        ScrollView scroll = fixed ? new FixedScroll(a) : new PadScroll(a);
        scroll.setFillViewport(true);
        if (fixed) scroll.setVerticalScrollBarEnabled(false);
        scroll.setClipToPadding(false);
        scroll.setScrollBarStyle(View.SCROLLBARS_OUTSIDE_OVERLAY);
        LinearLayout content = new LinearLayout(a);
        content.setOrientation(LinearLayout.VERTICAL);
        scroll.addView(content, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        frame.addView(scroll, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        frame.addView(scrim, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0));
        scroll.setOnApplyWindowInsetsListener((v, in) -> {
            Insets i = in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            int w = a.getResources().getDisplayMetrics().widthPixels;
            int gutter = dp(a, a.getResources().getConfiguration().screenWidthDp < 360 ? 16 : 20);
            int side = Math.max(gutter, (w - i.left - i.right - dp(a, maxWidthDp)) / 2);
            v.setPadding(side + i.left, i.top + dp(a, 8), side + i.right, barBelow ? dp(a, 16) : i.bottom + dp(a, fixed ? 2 : HintBar.ROOM_DP + 4));   // the fixed pages end right above the navigation bar
            if (v instanceof PadScroll) ((PadScroll) v).room = barBelow ? 0 : i.bottom + dp(a, HintBar.ROOM_DP);
            scrim.getLayoutParams().height = i.top;
            scrim.requestLayout();
            return in;
        });
        frame.requestApplyInsets();   // a page built after the first layout gets the insets again (else it starts under the status bar)
        return content;
    }

    /** A page's header, the same on every screen: 56 dp high; a leading view (the banana badge, or a back button), the title, and an optional trailing button */
    public static LinearLayout header(Context c, View leading, CharSequence title, View trailing) { return header(c, leading, title, null, trailing); }

    /** The same, with a small line under the title in the accent yellow (Home: the build identifier, Prefs.buildId), or none when null */
    public static LinearLayout header(Context c, View leading, CharSequence title, CharSequence subtitle, View trailing) {
        LinearLayout h = row(c);
        h.setMinimumHeight(dp(c, 56));
        if (leading != null) h.addView(leading);
        TextView t = title(c, title);
        t.setAccessibilityHeading(true);
        int pad = dp(c, leading != null ? 14 : 4);
        if (subtitle == null) {
            t.setPadding(pad, 0, dp(c, 8), 0);
            h.addView(t, weight());
        } else {
            LinearLayout col = new LinearLayout(c);
            col.setOrientation(LinearLayout.VERTICAL);
            col.setPadding(pad, 0, dp(c, 8), 0);
            col.addView(t);
            TextView s = text(c, subtitle, 11, R.color.bn_accent, 600);
            s.setMaxLines(3);   // the build tag and its commit wrap rather than end in an ellipsis
            s.setEllipsize(TextUtils.TruncateAt.END);
            s.setTextIsSelectable(true);
            col.addView(s);
            h.addView(col, weight());
        }
        if (trailing != null) h.addView(trailing);
        return h;
    }

    /** The back button of a page's header */
    public static ImageView back(Context c, View.OnClickListener l) { return iconButton(c, R.drawable.ic_back, Tx.s(R.string.common_back), Kind.TONAL, l); }

    /**
     * Makes a card one touch target that a D-pad or controller can reach: focusable, with an accent ring while focused (the ring replaces the edge, so nothing moves),
     * and l on a tap or the controller's confirm button. The card's own buttons stay separate stops
     */
    static void focusCard(Context c, LinearLayout card, View.OnClickListener l) {
        android.graphics.drawable.StateListDrawable s = new android.graphics.drawable.StateListDrawable();
        s.addState(new int[]{android.R.attr.state_focused}, round(col(c, R.color.bn_card), dp(c, 24), col(c, R.color.bn_banana_deep), dp(c, 3.5f)));
        s.addState(new int[]{}, card.getBackground());
        card.setBackground(s);
        card.setFocusable(true);
        card.setClickable(true);
        card.setOnClickListener(clickFeedback(l));
    }

    /** A state line as a pill (the tint, a hairline edge), like the state chip of the settings pages; the words and their color are set by status() */
    static TextView pill(TextView t) {
        Context c = t.getContext();
        t.setBackground(round(col(c, R.color.bn_tint), dp(c, 999), col(c, R.color.bn_card_stroke), dp(c, 1)));
        t.setPadding(dp(c, 10), dp(c, 4), dp(c, 12), dp(c, 4));
        return t;
    }

    /** A group's label with an action at its right ("Your games" and Add game) */
    static LinearLayout sectionHeader(Context c, CharSequence label, View action) {
        LinearLayout top = row(c);
        top.addView(section(c, label), weight());
        top.addView(action);
        return top;
    }

    // ---- Buttons ----

    private static void style(Context c, View b, Kind k, float radiusDp) {
        if (groups() && k != Kind.QUIET) {
            b.setBackground(new Skin(dp(c, 1), rtl(c), k == Kind.PRIMARY ? Skin.Kind.MAIN : Skin.Kind.PLAIN, radiusDp * .8f).inside());
            return;
        }
        int fill, stroke = 0;
        switch (k) {
            case PRIMARY: fill = col(c, R.color.bn_banana); break;
            case TONAL: fill = col(c, R.color.bn_tint); break;
            case SOFT: fill = Color.TRANSPARENT; stroke = col(c, R.color.bn_card_stroke); break;
            case DANGER: fill = col(c, R.color.bn_danger_tint); break;
            default: fill = Color.TRANSPARENT; break;
        }
        b.setBackground(ripple(c, round(fill, dp(c, radiusDp), stroke, stroke != 0 ? dp(c, 1.5f) : 0)));
    }

    /** A button's words: dark on the white one that has the focus in the Groups look */
    private static ColorStateList words(Context c, Kind k) {
        int rest = col(c, textColor(k));
        if (!groups() || k == Kind.QUIET) return ColorStateList.valueOf(rest);
        return new ColorStateList(new int[][]{{android.R.attr.state_focused}, {}}, new int[]{0xff160a20, rest});
    }

    private static int textColor(Kind k) {
        switch (k) {
            case PRIMARY: return R.color.bn_on_banana;
            case DANGER: return R.color.bn_danger;
            case QUIET: return R.color.bn_accent;
            default: return R.color.bn_text;
        }
    }

    /**
     * One line that ends in an ellipsis, for a centred label that takes the focus. Not setSingleLine: that scrolls the text sideways (a centred single line sits half
     * a million pixels to the right and the view's scrollX follows it), and Android draws a view's foreground without taking the scroll off, so the controller's
     * focus frame (PadFocus.frame) landed off screen: Play, Reset to defaults and every other button showed no focus
     */
    static void centredLine(TextView t) {
        t.setMaxLines(1);
        t.setEllipsize(TextUtils.TruncateAt.END);
    }

    /**
     * A button: 48 dp high, 14 dp corners, one line (labels are kept short; the button grows to fit its label, and a half-width one ellipsizes rather than wraps).
     * PRIMARY banana yellow, TONAL the soft tint, SOFT an outline, DANGER red-orange on its tint, QUIET text only in the accent. Disabled ones fade
     */
    public static Button button(Context c, CharSequence s, Kind k, View.OnClickListener l) {
        Button b = new Button(c) {
            @Override public void setEnabled(boolean on) { super.setEnabled(on); setAlpha(on ? 1f : 0.42f); }
        };
        b.setText(s);
        b.setAllCaps(false);
        b.setTextSize(15);
        b.setTypeface(face(k == Kind.PRIMARY ? 700 : 600));
        b.setLetterSpacing(0f);
        b.setStateListAnimator(null);
        b.setMinWidth(dp(c, 64));
        b.setMinimumWidth(dp(c, 64));
        b.setMinHeight(dp(c, 48));
        b.setMinimumHeight(dp(c, 48));
        int h = dp(c, k == Kind.QUIET ? 12 : 18);
        b.setPadding(h, 0, h, 0);
        centredLine(b);
        b.setGravity(Gravity.CENTER);
        b.setIncludeFontPadding(false);
        b.setTextColor(words(c, k));
        style(c, b, k, 14);
        b.setOnClickListener(clickFeedback(l));
        return b;
    }

    /** A card's big action (Play, Prepare, Add game): an icon and a label centered, 56 dp high; setText changes the label, setIcon the icon */
    public static final class Action extends LinearLayout {
        final ImageView icon;
        public final TextView label;
        final Kind kind;

        Action(Context c, int drawable, CharSequence s, Kind k, View.OnClickListener l) {
            super(c);
            kind = k;
            setOrientation(HORIZONTAL);
            setGravity(Gravity.CENTER);
            setMinimumHeight(dp(c, 56));
            setPadding(dp(c, 20), 0, dp(c, 20), 0);
            style(c, this, k, 16);
            setClickable(true);
            setFocusable(true);
            icon = new ImageView(c);
            icon.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
            addView(icon, new LinearLayout.LayoutParams(dp(c, 22), dp(c, 22)));
            label = text(c, s, 17, textColor(k), 700);
            label.setTextColor(words(c, k));
            label.setDuplicateParentStateEnabled(true);
            icon.setDuplicateParentStateEnabled(true);
            label.setSingleLine(true);
            label.setIncludeFontPadding(false);
            LinearLayout.LayoutParams lp = wrap();
            lp.setMarginStart(dp(c, 10));
            addView(label, lp);
            setIcon(drawable);
            setContentDescription(s);
            setOnClickListener(l);
        }

        public void setText(CharSequence s) { label.setText(s); setContentDescription(s); }

        public void setIcon(int drawable) {
            icon.setImageDrawable(drawable == 0 ? null : Ui.icon(getContext(), drawable, textColor(kind)));
            if (groups()) icon.setImageTintList(words(getContext(), kind));
            icon.setVisibility(drawable == 0 ? GONE : VISIBLE);
        }

        @Override public void setEnabled(boolean on) { super.setEnabled(on); setAlpha(on ? 1f : 0.42f); }
        @Override public CharSequence getAccessibilityClassName() { return Button.class.getName(); }
        @Override public boolean performClick() {
            if (hasOnClickListeners()) feedback(this, android.view.HapticFeedbackConstants.VIRTUAL_KEY);
            return super.performClick();
        }
    }

    public static Action action(Context c, int drawable, CharSequence s, Kind k, View.OnClickListener l) { return new Action(c, drawable, s, k, l); }

    /** A square icon button, 44 dp, 14 dp corners (a page's back and settings buttons, a card's ⋯) */
    static ImageView iconButton(Context c, int drawable, String description, Kind k, View.OnClickListener l) {
        ImageView v = new ImageView(c);
        v.setImageDrawable(icon(c, drawable, R.color.bn_text));
        v.setScaleType(ImageView.ScaleType.CENTER);
        style(c, v, k, 14);
        if (groups()) v.setImageTintList(words(c, k));
        v.setContentDescription(description);
        v.setClickable(true);
        v.setFocusable(true);
        v.setOnClickListener(clickFeedback(l));
        v.setLayoutParams(new LinearLayout.LayoutParams(dp(c, 44), dp(c, 44)));
        return v;
    }

    /** A card's ⋯ (Manage): borderless */
    public static ImageView more(Context c, String description, View.OnClickListener l) { return iconButton(c, R.drawable.ic_more, description, Kind.QUIET, l); }

    /** Two buttons side by side, each half the width */
    public static LinearLayout pair(Context c, View a, View b) {
        LinearLayout r = row(c);
        r.addView(a, weight());
        if (b != null) {
            LinearLayout.LayoutParams lp = weight();
            lp.setMarginStart(dp(c, 10));
            r.addView(b, lp);
        }
        return r;
    }

    static final int DRONE_BLINK_EVERY_MS = 5000, DRONE_BLINK_MS = 125;

    /**
     * The drone (Home's header): its open-eye frame, and while the system's animations are on one blink frame every 5 s (drawable-nodpi/aster_drone_*.png,
     * 33 x 29 sprite pixels). Drawn at a whole number of screen pixels per sprite pixel, about heightDp tall, with no smoothing, so it stays crisp pixel art
     */
    public static ImageView drone(Context c, int heightDp) {
        ImageView v = new ImageView(c);
        android.graphics.drawable.BitmapDrawable open = pixelArt(c, R.drawable.aster_drone_open), blink = pixelArt(c, R.drawable.aster_drone_blink);
        int scale = Math.max(1, Math.round(dp(c, heightDp) / (float) open.getIntrinsicHeight()));
        android.graphics.drawable.AnimationDrawable eye = new android.graphics.drawable.AnimationDrawable();
        eye.addFrame(open, DRONE_BLINK_EVERY_MS - DRONE_BLINK_MS);
        eye.addFrame(blink, DRONE_BLINK_MS);
        eye.setOneShot(false);
        v.setImageDrawable(eye);
        v.setScaleType(ImageView.ScaleType.FIT_XY);
        v.setLayoutParams(new LinearLayout.LayoutParams(open.getIntrinsicWidth() * scale, open.getIntrinsicHeight() * scale));
        v.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        if (android.animation.ValueAnimator.areAnimatorsEnabled()) v.post(eye::start);   // animations off: the open eye only
        return v;
    }

    /** A nodpi sprite bitmap that scales by repeating pixels (no filtering) */
    public static android.graphics.drawable.BitmapDrawable pixelArt(Context c, int res) {
        android.graphics.drawable.BitmapDrawable d = (android.graphics.drawable.BitmapDrawable) c.getDrawable(res).mutate();
        d.setFilterBitmap(false);
        d.setAntiAlias(false);
        return d;
    }

    /** "asterwake" in the wordmark's pixel font (res/font/bitcount_prop_single.ttf at weight 500). A screen reader skips it: the drone beside it says the name */
    public static TextView wordmark(Context c, float sp) {
        TextView t = text(c, "asterwake", sp, R.color.bn_text, 500);
        t.setTypeface(c.getResources().getFont(R.font.bitcount_prop_single));
        t.setFontVariationSettings("'wght' 500");
        t.setIncludeFontPadding(false);
        t.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        return t;
    }

    public static ProgressBar progress(Context c) {
        ProgressBar bar = new ProgressBar(c, null, android.R.attr.progressBarStyleHorizontal);
        bar.setProgressTintList(ColorStateList.valueOf(col(c, R.color.bn_banana_deep)));
        bar.setProgressBackgroundTintList(ColorStateList.valueOf(col(c, R.color.bn_card_stroke)));
        bar.setScaleY(1.6f);
        return bar;
    }

    // ---- List rows ----

    /**
     * One row of a list card or a sheet: an emoji tile, a one-line title over its value across the whole width (up to three lines: the value, or for a switch what its
     * state does, says(…)), a short status line when the setting needs something (status(…): "Needs Prepare again: …"), its tags on a line of their own (so they never
     * squeeze the text), a muted note, and a chevron (or a switch); the whole row is the touch target (a switch row's tap flips the switch). Compact: 52 dp high, 36 dp tiles
     */
    public static final class Setting {
        public final LinearLayout view;
        public final TextView title, value, status, tag, badge, note;   // tag: Recommended / Changed (Ui.tag); badge: a fixed label such as Experimental; note: a muted line under them
        final TextView tile;
        private final LinearLayout tags;   // the line of the badge and the tag
        public Switch toggle;
        private boolean togglesOnTap;
        private final LinearLayout col;   // the title and the lines under it
        /** The Groups look with a controller: a row is one line, and its helper is shown big beside the buttons while the row has the focus (GroupsPage) */
        public static boolean hush;
        private boolean panel = hush, notice;

        /** A page of rows (GroupsPage): whether a panel beside them says what the selected row does */
        public interface RowPage { boolean explains(); }

        /** A row's view: it knows its setting */
        public static final class Row extends LinearLayout implements Look.Inked {
            public final Setting of;
            Row(Context c, Setting of) { super(c); this.of = of; }
            @Override public void ink() { of.ink(); }
            @Override protected void onAttachedToWindow() {
                super.onAttachedToWindow();
                ink();
                if (!groups()) return;
                // GroupsPage reattaches its rows on resize. A dialog has no panel of its own.
                ViewParent p = getParent();
                while (p != null && !(p instanceof RowPage)) p = p.getParent();
                of.panel(p instanceof RowPage page && page.explains());
            }
            @Override public void onInitializeAccessibilityNodeInfo(AccessibilityNodeInfo info) {
                super.onInitializeAccessibilityNodeInfo(info);
                if (!groups()) return;
                info.setContentDescription(of.description());
                if (of.togglesOnTap) {
                    info.setClassName(Switch.class.getName());
                    info.setCheckable(true);
                    info.setChecked(of.toggle.isChecked());
                    if (!of.toggle.isEnabled()) { info.setEnabled(false); info.setClickable(false); }
                }
            }
            @Override public boolean performClick() {
                if (hasOnClickListeners() && (!of.togglesOnTap || of.toggle.isEnabled()))
                    feedback(this, android.view.HapticFeedbackConstants.CLOCK_TICK);
                return super.performClick();
            }
        }

        private final String help;   // the Groups look's plain line for this row, instead of the row's own note; null: none

        public Setting(Context c, String emoji, String title, View.OnClickListener l) { this(c, emoji, title, 0, l); }
        public Setting(Context c, String emoji, String title, int helpText, View.OnClickListener l) {
            view = new Row(c, this);
            view.setGravity(Gravity.CENTER_VERTICAL);
            view.setPadding(dp(c, 8), dp(c, 4), dp(c, 8), dp(c, 4));
            view.setMinimumHeight(dp(c, 44));
            view.setBackground(ripple(c, round(Color.TRANSPARENT, dp(c, 12), 0, 0)));
            view.setOnClickListener(l);
            tile = text(c, emoji, 15, R.color.bn_text, 400);
            tile.setGravity(Gravity.CENTER);
            tile.setIncludeFontPadding(false);
            tile.setBackground(round(col(c, R.color.bn_tint), dp(c, 11), 0, 0));
            tile.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            view.addView(tile, new LinearLayout.LayoutParams(dp(c, 32), dp(c, 32)));
            col = new LinearLayout(c);
            col.setOrientation(LinearLayout.VERTICAL);
            col.setPadding(dp(c, 12), 0, dp(c, 8), 0);
            help = groups() && helpText != 0 ? Tx.s(helpText) : null;
            this.title = text(c, title, 14, R.color.bn_text, 600);
            this.title.setMaxLines(3);   // one line at the normal font scale (titles are kept short); a large font scale wraps it rather than cut it
            this.title.setEllipsize(TextUtils.TruncateAt.END);
            col.addView(this.title);
            value = small(c, "");
            value.setTextSize(sp(12));
            value.setMaxLines(8);   // a description wraps instead of being cut
            value.setEllipsize(TextUtils.TruncateAt.END);
            value.setVisibility(View.GONE);   // shown by value(…) when there is one
            LinearLayout.LayoutParams vp = fill();
            vp.topMargin = dp(c, 1);
            col.addView(value, vp);
            status = text(c, "", 12, R.color.bn_danger, 600);
            status.setMaxLines(2);
            status.setVisibility(View.GONE);   // shown by status(…)
            LinearLayout.LayoutParams sp = fill();
            sp.topMargin = dp(c, 2);
            col.addView(status, sp);
            tags = row(c);
            badge = Ui.tag(c, "", true);
            badge.setVisibility(View.GONE);
            LinearLayout.LayoutParams bp = wrap();
            bp.setMarginEnd(dp(c, 6));
            tags.addView(badge, bp);
            tag = Ui.tag(c, "", false);
            tag.setVisibility(View.GONE);
            tags.addView(tag, wrap());
            tags.setVisibility(View.GONE);
            LinearLayout.LayoutParams lp = wrap();
            lp.topMargin = dp(c, 3);
            col.addView(tags, lp);
            note = small(c, "");
            note.setMaxLines(8);
            note.setEllipsize(TextUtils.TruncateAt.END);
            note.setVisibility(View.GONE);   // shown by note(…)
            col.addView(note);
            view.addView(col, weight());
            if (groups()) slab(c);
        }

        /** The row in the Groups look: a leaning box of its own, brighter while it has the focus, with a line drawing before the title */
        private void slab(Context c) {
            tile.setBackground(new RowIcon(c, tile.getText()));
            tile.setText("");
            LinearLayout.LayoutParams tl = (LinearLayout.LayoutParams) tile.getLayoutParams();
            tl.width = tl.height = dp(c, 30);
            view.setBackground(new Skin(c.getResources().getDisplayMetrics().density, rtl(c), Skin.Kind.ROW, 11));
            view.setClipToPadding(false);
            view.setClipChildren(false);   // the icon box and the switch lean out of their own views
            view.setPadding(dp(c, 16), dp(c, 5), dp(c, 18), dp(c, 5));
            view.setScreenReaderFocusable(true);
            col.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
            value.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            view.setMinimumHeight(dp(c, panel ? 48 : 62));
            Slab.press(view, .98f);
            title.setTextSize(sp(panel ? 15.5f : 16));
            title.setTypeface(face(700));
            title.setTextColor(col(c, R.color.bn_text));
            value.setTextColor(col(c, R.color.bn_text_2));
            note.setTextColor(col(c, R.color.bn_text_2));
            status.setTextColor(col(c, R.color.groups_danger));
            ink();
            for (View v : new View[] {col, title, value, note, status, tags, badge, tag}) {   // added again: a parent passes its state on only to a child that asked for it before it was added
                ViewGroup in = (ViewGroup) v.getParent();
                int at = in.indexOfChild(v);
                in.removeViewAt(at);
                v.setDuplicateParentStateEnabled(true);
                in.addView(v, at);
            }
            if (help != null) note(help);
        }

        /** The value has the bright colour of the screen */
        private void ink() { value.setTextColor(value.getParent() == view ? Look.hi() : col(view.getContext(), R.color.bn_text_2)); }

        private static final int SHORT = 22;   // letters of a value that still fits beside its title

        /** Shows or hides a line. In the Groups look a short value stands at the row's end, and with a controller the helper lines leave the row */
        private void line(TextView t, CharSequence s) {
            t.setText(s);
            boolean empty = s == null || s.length() == 0;
            if (groups() && t == value) {
                boolean end = toggle == null && !empty && (help != null || s.length() <= SHORT) && s.toString().indexOf('\n') < 0;
                if (end != (value.getParent() == view)) {
                    ((ViewGroup) value.getParent()).removeView(value);
                    if (end) view.addView(value, view.indexOfChild(col) + 1, wrap());
                    else col.addView(value, 1, fill());
                    ink();
                    value.setTypeface(face(end ? 700 : 400));
                    value.setTextSize(sp(end ? 15 : 12));
                    value.setMaxLines(end ? 1 : 8);
                    value.setMaxWidth(end ? dp(view.getContext(), panel && !Look.wideRows ? 92 : 170) : Integer.MAX_VALUE);   // a long one is cut; what the row opens has it whole
                    value.setPaddingRelative(0, 0, end ? dp(view.getContext(), 4) : 0, 0);
                }
            }
            boolean away = groups() && t.getParent() == col && (panel && !notice || t == value && help != null);   // one line under the title: its help
            t.setVisibility(empty || away ? View.GONE : View.VISIBLE);
        }

        private void panel(boolean atSide) {
            if (panel == atSide) return;
            panel = atSide;
            line(note, note.getText());
            line(value, value.getText());
        }

        /** Read the current value and warning even when the panel is the only place showing them. */
        private String description() {
            StringBuilder words = new StringBuilder(title.getText());
            if (toggle != null && !togglesOnTap) words.append(" · ").append(now());
            if (value.length() > 0 && (value.getParent() == view || help == null && note.length() > 0))
                words.append(" · ").append(value.getText());
            CharSequence hint = helper();
            if (hint.length() > 0) words.append(" · ").append(hint);
            for (TextView t : new TextView[]{status, badge, tag})
                if (t.getVisibility() == View.VISIBLE && t.length() > 0) words.append(" · ").append(t.getText());
            return words.toString();
        }

        /** What the setting is for, in a line: its note, else the description it has as its value */
        public CharSequence helper() {
            if (note.length() > 0) return note.getText();
            return value.getParent() == col ? value.getText() : "";
        }

        /** What it is set to, for the panel beside the rows */
        public String now() { return toggle != null ? Tx.s(toggle.isChecked() ? R.string.game_on : R.string.game_off) : value.getParent() == view ? value.getText().toString() : ""; }

        private void line() {
            tags.setVisibility(tag.getVisibility() == View.VISIBLE || badge.getVisibility() == View.VISIBLE ? View.VISIBLE : View.GONE);
        }

        public Setting wrapValue() { value.setMaxLines(4); return this; }

        public Setting chevron(Context c) {
            ImageView ch = new ImageView(c);
            ch.setImageDrawable(icon(c, R.drawable.ic_chevron, R.color.bn_text_2));
            if (groups()) {
                ch.setImageTintList(ColorStateList.valueOf(col(c, R.color.bn_text_2)));
                ch.setDuplicateParentStateEnabled(true);
            }
            ch.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            view.addView(ch, new LinearLayout.LayoutParams(dp(c, 20), dp(c, 20)));
            return this;
        }

        /** A switch at the end; a tap anywhere on a row without its own action flips it (when it is enabled) */
        public Setting toggle(Context c, boolean on, android.widget.CompoundButton.OnCheckedChangeListener l) {
            toggle = new Switch(c) {
                @Override public boolean performClick() {
                    feedback(this, android.view.HapticFeedbackConstants.CLOCK_TICK);
                    return super.performClick();
                }
                @Override public void setEnabled(boolean is) {
                    super.setEnabled(is);
                    if (groups()) setAlpha(is ? 1 : .4f);   // it shows its row's state, so its own drawables can't
                }
            };
            if (groups()) {
                toggle.setTrackDrawable(new Slab.Track(c.getResources().getDisplayMetrics().density));
                toggle.setThumbDrawable(new android.graphics.drawable.ColorDrawable(Color.TRANSPARENT));   // the track draws the knob
                toggle.setSwitchMinWidth(dp(c, 44));
                toggle.setBackground(null);
                toggle.setDuplicateParentStateEnabled(true);
            }
            toggle.setChecked(on);
            toggle.setOnCheckedChangeListener((b, x) -> { if (l != null) l.onCheckedChanged(b, x); says(); });   // the value line follows the switch (says)
            view.addView(toggle);
            if (!view.hasOnClickListeners()) {
                togglesOnTap = true;
                if (groups()) {
                    toggle.setFocusable(false);   // the row is the one stop for a controller or a screen reader
                    toggle.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
                }
                view.setOnClickListener(v -> { if (toggle.isEnabled()) toggle.toggle(); });
            } else if (groups()) toggle.setContentDescription(title.getText());   // the row opens options, the switch has its own action
            return this;
        }

        public Setting value(CharSequence s) { line(value, s); return this; }
        /** Keep this explanation visible before the first tap, even beside a help panel. */
        public Setting notice(CharSequence s) {
            notice = true;
            if (help != null) line(note, help);
            return value(s);
        }
        /** What the setting needs before it works, in a short line of its own under the value (null: none), so the value still says what the setting does */
        public Setting status(CharSequence s) { status.setText(s); status.setVisibility(s == null || s.length() == 0 ? View.GONE : View.VISIBLE); return this; }
        /** The tag on the tags' line (null: none); warn picks the warning tint (Ui.tag) */
        public Setting tag(Context c, CharSequence s, boolean warn) {
            if (s == null || s.length() == 0) { tag.setVisibility(View.GONE); line(); return this; }
            tag.setText(s); styleTag(c, tag, warn); tag.setVisibility(View.VISIBLE);
            line();
            return this;
        }
        /** A fixed label before the tag (Experimental), in the warning tint (null: none) */
        public Setting badge(CharSequence s) {
            badge.setText(s == null ? "" : s);
            badge.setVisibility(s == null || s.length() == 0 ? View.GONE : View.VISIBLE);
            line();
            return this;
        }
        /** The muted line under the value (null: none) */
        public Setting note(CharSequence s) { line(note, help == null ? s : help); return this; }

        private CharSequence onText, offText;
        /** A switch row's value line in words for each state (what On does, what Off does): it follows the switch, so it never contradicts it */
        public Setting says(CharSequence on, CharSequence off) {
            if (help != null) return this;
            onText = on; offText = off; says(); return this;
        }
        private void says() { if (toggle != null && (onText != null || offText != null)) value(toggle.isChecked() ? onText : offText); }

        /** A row that belongs to the row above it (Resolution's Window, the Upscaler's sharpness): set in, with a smaller tile */
        public Setting sub() {
            Context c = view.getContext();
            view.setPaddingRelative(dp(c, groups() ? 34 : 30), dp(c, 4), dp(c, groups() ? 18 : 10), dp(c, 4));
            view.setMinimumHeight(dp(c, 46));
            LinearLayout.LayoutParams lp = (LinearLayout.LayoutParams) tile.getLayoutParams();
            lp.width = lp.height = dp(c, 28);
            tile.setLayoutParams(lp);
            tile.setTextSize(14);
            title.setTextSize(sp(14));
            return this;
        }
    }

    /** A choice of a few words side by side in one rounded track (Recommended | Custom): the picked one on banana yellow. pick gets the index when the player picks another */
    public static final class Segmented extends LinearLayout {
        private final TextView[] items;
        private int selected;

        public Segmented(Context c, String[] labels, int sel, java.util.function.IntConsumer pick) {
            super(c);
            setOrientation(HORIZONTAL);
            setBackground(round(col(c, R.color.bn_tint), dp(c, 14), col(c, R.color.bn_card_stroke), dp(c, 1)));
            int p = dp(c, 3);
            setPadding(p, p, p, p);
            items = new TextView[labels.length];
            for (int k = 0; k < labels.length; k++) {
                int i = k;
                TextView t = text(c, labels[k], 14, R.color.bn_text, 700);
                t.setGravity(Gravity.CENTER);
                centredLine(t);
                t.setMinHeight(dp(c, 40));
                t.setPadding(dp(c, 10), 0, dp(c, 10), 0);
                t.setClickable(true);
                t.setFocusable(true);
                t.setOnClickListener(v -> {
                    if (i != selected) {
                        feedback(v, android.view.HapticFeedbackConstants.CLOCK_TICK);
                        select(i);
                        pick.accept(i);
                    }
                });
                items[k] = t;
                addView(t, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
            }
            select(sel);
        }

        public void select(int k) {
            selected = k;
            Context c = getContext();
            for (int i = 0; i < items.length; i++) {
                boolean on = i == k;
                items[i].setBackground(on ? round(col(c, R.color.bn_banana), dp(c, 11), 0, 0) : ripple(c, round(Color.TRANSPARENT, dp(c, 11), 0, 0)));
                items[i].setTextColor(col(c, on ? R.color.bn_on_banana : R.color.bn_text_2));
                items[i].setSelected(on);
            }
        }
    }

    /**
     * A page's tabs under its header (a game's page: Performance, Saves, Storage): the words in a row that scrolls sideways when they do not fit, the current
     * one in the accent over a short bar, a hairline under them all. pick gets the index when the player picks another
     */
    public static LinearLayout tabs(Context c, String[] labels, int sel, java.util.function.IntConsumer pick) {
        LinearLayout out = new LinearLayout(c);
        out.setOrientation(LinearLayout.VERTICAL);
        android.widget.HorizontalScrollView hs = new android.widget.HorizontalScrollView(c);
        hs.setHorizontalScrollBarEnabled(false);
        hs.setOverScrollMode(View.OVER_SCROLL_NEVER);
        LinearLayout row = row(c);
        for (int k = 0; k < labels.length; k++) {
            int i = k;
            boolean on = k == sel;
            LinearLayout tab = new LinearLayout(c);
            tab.setOrientation(LinearLayout.VERTICAL);
            TextView t = text(c, labels[k], 14, on ? R.color.bn_accent : R.color.bn_text_2, on ? 700 : 600);
            t.setSingleLine(true);
            t.setGravity(Gravity.CENTER);
            t.setPadding(dp(c, 7), dp(c, 10), dp(c, 7), dp(c, 8));
            tab.addView(t);
            View bar = new View(c);
            bar.setBackground(round(col(c, R.color.bn_accent), dp(c, 2), 0, 0));
            bar.setVisibility(on ? View.VISIBLE : View.INVISIBLE);
            LinearLayout.LayoutParams bl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(c, 3));
            bl.leftMargin = bl.rightMargin = dp(c, 8);
            tab.addView(bar, bl);
            tab.setBackground(ripple(c, round(Color.TRANSPARENT, dp(c, 10), 0, 0)));
            tab.setClickable(true);
            tab.setFocusable(true);
            tab.setSelected(on);
            tab.setContentDescription(Tx.s(on ? R.string.common_tab_selected : R.string.common_tab, labels[k]));
            tab.setOnClickListener(v -> {
                if (i != sel) {
                    feedback(v, android.view.HapticFeedbackConstants.CLOCK_TICK);
                    pick.accept(i);
                }
            });
            row.addView(tab, wrap());
        }
        hs.addView(row);
        out.addView(hs, fill());
        out.addView(divider(c));
        return out;
    }

    /** One entry of a page's side rail (wide screens: the sections of Game settings): an emoji and a label, the current one on the tint in the accent */
    public static TextView navItem(Context c, String emoji, CharSequence label, boolean selected, View.OnClickListener l) {
        TextView t = text(c, emoji + "   " + label, 15, selected ? R.color.bn_accent : R.color.bn_text, selected ? 700 : 600);
        t.setSingleLine(true);
        t.setEllipsize(TextUtils.TruncateAt.END);
        t.setGravity(Gravity.CENTER_VERTICAL);
        t.setMinHeight(dp(c, 46));
        t.setPadding(dp(c, 14), 0, dp(c, 12), 0);
        t.setBackground(ripple(c, round(selected ? col(c, R.color.bn_tint) : Color.TRANSPARENT, dp(c, 12), 0, 0)));
        t.setClickable(true);
        t.setFocusable(true);
        t.setSelected(selected);
        t.setContentDescription(label);
        t.setOnClickListener(clickFeedback(l));
        return t;
    }

    /** A page's state chip under its header ("Adreno 840 · Qualcomm 842.44"): a leaf dot and the words, on the tint */
    public static TextView statusChip(Context c, CharSequence s) {
        TextView t = text(c, "", 12, R.color.bn_text, 600);
        t.setSingleLine(true);
        t.setEllipsize(TextUtils.TruncateAt.END);
        t.setBackground(round(col(c, R.color.bn_tint), dp(c, 999), col(c, R.color.bn_card_stroke), dp(c, 1)));
        t.setPadding(dp(c, 10), dp(c, 5), dp(c, 12), dp(c, 5));
        statusChip(t, s);
        return t;
    }

    /** A state chip's words again (they become known later) */
    public static void statusChip(TextView t, CharSequence s) {
        android.text.SpannableString sp = new android.text.SpannableString("●  " + s);
        sp.setSpan(new android.text.style.ForegroundColorSpan(col(t.getContext(), R.color.bn_leaf)), 0, 1, 0);
        t.setText(sp);
        t.setContentDescription(s);
    }

    /** A small rounded tag (a row's "Recommended" or "Changed"): the accent on the tint, or with warn the danger colour on the warning tint; both read in light and dark */
    public static TextView tag(Context c, CharSequence s, boolean warn) {
        TextView t = text(c, s, 11, R.color.bn_accent, 700);
        t.setSingleLine(true);
        t.setPadding(dp(c, 8), dp(c, 2), dp(c, 8), dp(c, 2));
        styleTag(c, t, warn);
        return t;
    }
    private static void styleTag(Context c, TextView t, boolean warn) {
        if (groups()) {   // an outline
            ColorStateList ink = ColorStateList.valueOf(col(c, warn ? R.color.groups_danger : R.color.bn_accent));
            GradientDrawable line = new GradientDrawable();
            line.setStroke(dp(c, 1.5f), ink);
            t.setTextColor(ink);
            t.setBackground(line);
            return;
        }
        t.setTextColor(col(c, warn ? R.color.bn_danger : R.color.bn_accent));
        t.setBackground(round(col(c, warn ? R.color.bn_warn_tint : R.color.bn_tint), dp(c, 999), 0, 0));
    }

    // ---- Dialogs ----

    /** A dialog whose content scrolls (a short screen, the folded phone, landscape): every custom dialog view goes through here */
    public static AlertDialog.Builder sheet(Activity a, CharSequence title, View content) {
        ScrollView sv = new ScrollView(a);
        sv.setFillViewport(true);
        sv.setClipToPadding(false);
        int p = dp(a, 20);
        content.setPadding(p, dp(a, 4), p, dp(a, 8));
        sv.addView(content);
        return new PadFocus.Builder(a).setTitle(title).setView(sv);
    }

    /**
     * Asks before something is deleted or forgotten: what goes and what stays, in the message; the yes button in the danger color, Cancel the default.
     */
    public static AlertDialog confirmDanger(Activity a, String title, CharSequence message, String yes, Runnable r) {
        AlertDialog d = new PadFocus.Builder(a).setTitle(title).setMessage(message)
                .setPositiveButton(yes, (x, w) -> r.run()).setNegativeButton(Tx.s(R.string.common_cancel), null).create();
        boolean groups = GroupsDialog.theme(a) != 0;
        if (groups) GroupsDialog.danger(d);
        d.setOnShowListener(x -> {
            Button b = d.getButton(AlertDialog.BUTTON_POSITIVE);
            if (b != null && !groups) b.setTextColor(col(a, R.color.bn_danger));
            Button n = d.getButton(AlertDialog.BUTTON_NEGATIVE);
            if (n != null) n.requestFocus();
        });
        d.show();
        return d;
    }
}
