package dev.nxnative.android.ui;

import dev.nxnative.android.R;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Shader;
import android.graphics.ColorFilter;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.widget.AbsListView;
import android.widget.Button;
import android.widget.CheckedTextView;
import android.widget.CompoundButton;
import android.widget.EditText;
import android.widget.HeaderViewListAdapter;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;

/**
 * Pop-ups in the Groups look: Android's own AlertDialog with its parts dressed, so every dialog keeps its code, buttons and list.
 * A leaning glass box with round corners, in the colours of the screen under it. Wide it stands in the middle, on a phone it comes from the bottom.
 */
public final class GroupsDialog {
    private static final float LEAN = (float) Math.tan(Math.toRadians(4)), SLOPE = (float) Math.tan(Math.toRadians(3.3));
    private static final int WIDE_BOX = 460, SIDE = 22, EDGE = 5, LONG_TITLE = 26, RISE_MS = 200;
    private static final int[] ON = {android.R.attr.state_selected}, REST = {};

    private final AlertDialog d;
    private final Slab s;
    private final boolean danger;
    private ViewGroup panel, buttons;

    private GroupsDialog(AlertDialog d, Slab s, boolean danger) {
        this.d = d;
        this.s = s;
        this.danger = danger;
    }

    /** The dialog theme for a screen, or 0 for the screen's own. */
    public static int theme(Context c) { return Ui.groups() ? R.style.Theme_Asterwake_GroupsDialog : 0; }

    /** Marks a dialog that deletes something: its edge and its yes button take the danger colour. Before show(). */
    static void danger(AlertDialog d) { d.getWindow().getDecorView().setTag("danger"); }

    /** The measures for a dialog over c's window */
    public static Slab slab(Context c) {
        Configuration conf = c.getResources().getConfiguration();
        float density = c.getResources().getDisplayMetrics().density;
        return new Slab(c, conf.screenWidthDp * density, conf.screenHeightDp * density);
    }

    /** Dresses the dialog as soon as it is on the screen, before its first frame */
    public static void prepare(Context c, AlertDialog d) {
        Window w = d.getWindow();
        View decor = w.getDecorView();   // first: making it resets the window's size
        Slab s = slab(d.getContext());
        boolean wide = s.wide;
        w.setLayout(wide ? s.px(WIDE_BOX) : ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        w.setGravity(wide ? Gravity.CENTER : Gravity.BOTTOM);
        int below = 0;
        if (!wide && c instanceof Activity a) {   // the panel reaches the very bottom, its buttons stay above the system's bar
            WindowInsets in = a.getWindow().getDecorView().getRootWindowInsets();
            if (in != null) below = in.getInsets(WindowInsets.Type.navigationBars()).bottom;
            WindowManager.LayoutParams lp = w.getAttributes();
            lp.setFitInsetsTypes(WindowInsets.Type.systemBars() & ~WindowInsets.Type.navigationBars());
            w.setAttributes(lp);
        }
        int bottom = below;
        decor.addOnAttachStateChangeListener(new View.OnAttachStateChangeListener() {
            @Override public void onViewAttachedToWindow(View v) {
                v.removeOnAttachStateChangeListener(this);
                new GroupsDialog(d, s, "danger".equals(v.getTag())).dress(bottom);
            }
            @Override public void onViewDetachedFromWindow(View v) {}
        });
    }

    private <T extends View> T part(String name) {
        return d.findViewById(d.getContext().getResources().getIdentifier(name, "id", "android"));
    }

    private void dress(int below) {
        panel = part("parentPanel");
        buttons = part("buttonPanel");
        if (panel == null || buttons == null) return;   // a maker's own dialog layout: the theme's colours have to do
        View focus = panel.findFocus();
        title(part("alertTitle"));
        TextView words = d.findViewById(android.R.id.message);
        if (words != null) s.style(words, 16, 0xffe6e0ee, Slab.SEMI);
        if (words != null) words.setLineSpacing(0, 1.12f);
        if (d.getListView() != null) list(d.getListView());
        ViewGroup custom = part("customPanel");
        if (custom != null && custom.getVisibility() != View.GONE) custom(custom, true);
        boolean any = buttons();
        ViewGroup content = d.findViewById(android.R.id.content);
        content.setPadding(0, s.px(s.wide ? 8 : 24), 0, s.wide ? s.px(8) : 0);
        panel.setBackground(new Box());
        panel.setPadding(0, s.px(s.wide ? 16 : 34), 0, s.px(any ? 16 : 20) + below);
        for (int i = 0; i < panel.getChildCount(); i++) {   // on the parts: the system's layout forgets the panel's own sides when it sizes them
            View v = panel.getChildAt(i);
            if (v != buttons) v.setPaddingRelative(side(), i > 0 ? s.px(8) : 0, side(), 0);
        }
        if (focus != null) focus.requestFocus();
        if (!android.animation.ValueAnimator.areAnimatorsEnabled()) return;
        content.setTranslationY(s.px(s.wide ? 24 : 80));
        content.setAlpha(0);
        content.animate().translationY(0).alpha(1).setDuration(RISE_MS).setInterpolator(Look.EASE).start();
    }

    /** Room at the sides: wide, also for the lean of a box as tall as the screen */
    private int side() { return s.px(s.wide ? SIDE + 18 : 16); }

    private void title(TextView t) {
        if (t == null) return;
        s.style(t, t.length() > LONG_TITLE ? 20 : 24, 0xffffffff, Slab.HEAVY);
        t.setSingleLine(false);
        t.setMaxLines(4);
        ((View) t.getParent()).setPadding(0, 0, 0, 0);
    }

    // ---- What a pop-up holds ----

    private static ColorStateList ink() {
        return new ColorStateList(new int[][]{ON, REST}, new int[]{Look.deep(), 0xffffffff});
    }

    private void list(ListView l) {
        l.setVerticalFadingEdgeEnabled(true);
        l.setFadingEdgeLength(s.px(18));
        l.setSelector(new ColorDrawable(0));   // the row itself lights up
        l.setDivider(null);
        l.setDividerHeight(0);
        l.setPadding(0, 0, 0, 0);
        ((View) l.getParent()).setScrollIndicators(0);
        l.setScrollIndicators(0);
        int now = l.getCheckedItemPosition();
        l.setAdapter(new HeaderViewListAdapter(null, null, l.getAdapter()) {   // rows are dressed before the list measures them
            @Override public View getView(int at, View old, ViewGroup parent) {
                View row = super.getView(at, old, parent);
                if (!(row.getBackground() instanceof Skin)) row(l, row);
                return row;
            }
        });
        if (now < 0) return;
        l.setItemChecked(now, true);
        l.setSelection(now);
    }

    private void row(ListView l, View row) {
        int height = s.px(s.wide ? 52 : 60), side = s.px(20);
        row.setBackground(new Skin(s, Skin.Kind.CHOICE, 11));
        row.setMinimumHeight(height);
        row.setPaddingRelative(side, s.px(8), side, s.px(8));
        words(row);
        if (row instanceof TextView t) {
            t.setGravity(Gravity.CENTER_VERTICAL | Gravity.START);
            t.setEllipsize(null);
            t.setSingleLine(false);
        }
        if (row instanceof CheckedTextView t && l.getChoiceMode() == AbsListView.CHOICE_MODE_SINGLE) {
            t.setCheckMarkDrawable(null);
            t.setCompoundDrawablesRelativeWithIntrinsicBounds(null, null, new Tick(s, ink()), null);
        } else if (row instanceof CheckedTextView t) {
            t.setCompoundDrawableTintList(ink());
        }
    }

    private void words(View v) {
        if (v instanceof TextView t) s.style(t, 17, 0, Slab.BOLD);
        if (v instanceof TextView t) t.setTextColor(ink());
        if (v instanceof ViewGroup g) for (int i = 0; i < g.getChildCount(); i++) words(g.getChildAt(i));
    }

    /** A dialog's own views: the app's typeface, a dark ground for text fields; the box already keeps the distance to its sides */
    private void custom(View v, boolean outer) {
        if (v instanceof EditText t) {
            s.style(t, 18, 0xffffffff, Slab.BOLD);
            t.setBackground(new Skin(s, Skin.Kind.FIELD, 11).lean(0));
            t.setPadding(s.px(16), s.px(12), s.px(16), s.px(12));
        } else if (v instanceof CompoundButton b) {
            s.style(b, 16, 0xffffffff, Slab.SEMI);
            b.setButtonTintList(ColorStateList.valueOf(Look.hi()));
        } else if (v instanceof SeekBar b) {
            b.setProgressTintList(ColorStateList.valueOf(Look.hi()));
            b.setThumbTintList(ColorStateList.valueOf(Look.hi()));
            b.setProgressBackgroundTintList(ColorStateList.valueOf(0xffffffff));
        } else if (v instanceof TextView t) {
            if (t.getTypeface() != Slab.face(s.c, Slab.HEAVY)) t.setTypeface(Slab.face(s.c, t.getTypeface() != null && t.getTypeface().isBold() ? Slab.BOLD : Slab.SEMI));
        } else if (v instanceof ViewGroup g && !(v instanceof android.widget.AdapterView)) {
            if (outer) g.setPadding(0, g.getPaddingTop(), 0, g.getPaddingBottom());
            boolean frame = outer && (g instanceof ScrollView || g.getId() != View.NO_ID);   // Android's two frames and the sheet's scroller
            if (g instanceof ScrollView) { g.setVerticalFadingEdgeEnabled(true); g.setFadingEdgeLength(s.px(18)); }
            for (int i = 0; i < g.getChildCount(); i++) custom(g.getChildAt(i), frame);
        }
    }

    /** The dialog's buttons on a row of their own, the main one first; under each other when a language's words need it. False: it has none */
    private boolean buttons() {
        List<Button> all = new ArrayList<>();
        float words = 0, sum = 0;
        for (int which : new int[]{AlertDialog.BUTTON_POSITIVE, AlertDialog.BUTTON_NEGATIVE, AlertDialog.BUTTON_NEUTRAL}) {
            Button b = d.getButton(which);
            if (b == null || b.getVisibility() == View.GONE) continue;
            if (b.getParent() instanceof ViewGroup p) p.removeView(b);
            dress(b, which == AlertDialog.BUTTON_POSITIVE);
            float own = b.getPaint().measureText(b.getText().toString()) + s.px(36);
            words = Math.max(words, own);
            sum += own;
            all.add(b);
        }
        buttons.removeAllViews();
        if (all.isEmpty()) { buttons.setVisibility(View.GONE); return false; }
        float room = (s.wide ? s.px(WIDE_BOX) : s.c.getResources().getDisplayMetrics().widthPixels) - 2f * side() - (all.size() - 1) * s.px(8);
        boolean even = words <= room / all.size(), beside = even || sum <= room;   // the longer words may take the room of the shorter ones
        int height = Math.round(s.px(48) * Math.max(1, s.text * .9f)), n = all.size();
        LinearLayout row = new LinearLayout(s.c);
        row.setClipChildren(false);
        row.setClipToPadding(false);
        row.setOrientation(beside ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        for (Button b : all) {
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(beside ? 0 : ViewGroup.LayoutParams.MATCH_PARENT, height, !beside ? 0 : even ? 1 : b.getPaint().measureText(b.getText().toString()) + s.px(36));
            if (b != all.get(0)) { if (beside) lp.setMarginStart(s.px(8)); else lp.topMargin = s.px(8); }
            row.addView(b, lp);
        }
        row.setPadding(side(), s.px(14), side(), 0);
        row.setMinimumHeight(s.px(14) + (beside ? height : n * height + (n - 1) * s.px(8)));
        buttons.setPadding(0, 0, 0, 0);
        buttons.addView(row, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return true;
    }

    private void dress(Button b, boolean main) {
        s.style(b, main ? 19 : 16, 0, main ? Slab.HEAVY : Slab.BOLD);
        int focused = android.R.attr.state_focused, rest = main ? Look.deep() : 0xffffffff;
        b.setTextColor(new ColorStateList(new int[][]{{focused}, {}}, new int[]{Look.deep(), rest}));
        b.setAllCaps(false);
        b.setMaxLines(1);
        b.setEllipsize(android.text.TextUtils.TruncateAt.END);
        b.setBackground(new Skin(s, main ? Skin.Kind.MAIN : Skin.Kind.PLAIN, 11).tint(main && danger ? s.c.getColor(R.color.groups_danger) : 0));
        Slab.press(b, .95f);
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setPaddingRelative(s.px(14), 0, s.px(14), 0);
    }

    // ---- Shapes ----

    private abstract static class Shape extends Drawable {
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        final Path path = new Path();
        @Override public void setAlpha(int a) {}
        @Override public void setColorFilter(ColorFilter f) {}
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    /** The pop-up's ground with its coloured edge */
    private final class Box extends Shape {
        @Override public void draw(Canvas k) {
            float w = getBounds().width(), h = getBounds().height(), r = s.px(s.wide ? 22 : 28), bar = s.px(EDGE), in = s.wide ? LEAN * h / 2 + bar : 0, top = s.wide ? 0 : SLOPE * w / 2;
            int n = k.save();
            k.translate(w / 2, h / 2);
            if (s.rtl) k.scale(-1, 1);
            if (s.wide) k.skew(-LEAN, 0); else k.skew(0, -SLOPE);
            k.translate(-w / 2, -h / 2);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(danger ? s.c.getColor(R.color.groups_danger) : Look.hi());
            float low = s.wide ? h : h + 2 * r;
            k.drawRoundRect(s.wide ? in - bar : -r, top, s.wide ? w - in : w + r, low, r, r, paint);
            if (!s.wide) top += bar;
            paint.setColor(Look.panel() | 0xff000000);
            k.drawRoundRect(s.wide ? in : -r, top, s.wide ? w - in : w + r, low, r, r, paint);
            paint.setShader(new LinearGradient(in, top, w * .5f, h * .8f, Look.part(Look.flood(), .4f), Look.flood() & 0xffffff, Shader.TileMode.CLAMP));
            k.drawRoundRect(s.wide ? in : -r, top, s.wide ? w - in : w + r, low, r, r, paint);
            paint.setShader(null);
            k.restoreToCount(n);
        }
    }

    /** The mark behind the choice that is in use now */
    private static final class Tick extends Shape {
        private final Slab s;
        private final ColorStateList ink;

        Tick(Slab s, ColorStateList ink) { this.s = s; this.ink = ink; }

        @Override public int getIntrinsicWidth() { return s.px(20); }
        @Override public int getIntrinsicHeight() { return s.px(20); }
        @Override public boolean isStateful() { return true; }
        @Override protected boolean onStateChange(int[] now) { invalidateSelf(); return true; }

        @Override public void draw(Canvas k) {
            boolean checked = false;
            for (int i : getState()) checked |= i == android.R.attr.state_checked;
            if (!checked) return;
            float x = getBounds().left, y = getBounds().top, n = getBounds().width();
            paint.setColor(ink.getColorForState(getState(), 0));
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(n * .17f);
            path.reset();
            path.moveTo(x + n * .08f, y + n * .52f);
            path.lineTo(x + n * .38f, y + n * .82f);
            path.lineTo(x + n * .94f, y + n * .18f);
            k.drawPath(path, paint);
        }
    }
}
