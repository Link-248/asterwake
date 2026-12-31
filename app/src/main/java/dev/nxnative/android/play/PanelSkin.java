package dev.nxnative.android.play;

import dev.nxnative.android.R;
import dev.nxnative.android.library.Covers;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.settings.PanelLook;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.GroupsDialog;
import dev.nxnative.android.ui.Look;
import dev.nxnative.android.ui.Skin;
import dev.nxnative.android.ui.Slab;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.res.ColorStateList;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.Shader;
import android.graphics.drawable.BitmapDrawable;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.LayerDrawable;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.CompoundButton;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.SeekBar;
import android.widget.TextView;

/**
 * The in-game menu ({@link SidePanel}) in the Groups look: its ground and rows in the launcher's shapes, letters and the running game's colours. The rows are built as ever and
 * dressed afterwards, so what they do stays in one place. Nothing here moves by itself: an open menu is drawn again only when something on it changes.
 */
public final class PanelSkin {
    /** How much further out the ground's end is at the top than at the bottom, and the two coloured edges beside it, in design units */
    private static final float LEAN = 26, EDGE = 5, EDGE_2 = 10, CORNER = 11, NOTE_SP = 12.5f, SIDE = 14;
    private static final int[] FOCUSED = {android.R.attr.state_focused}, CHECKED = {android.R.attr.state_checked}, OFF = {-android.R.attr.state_enabled}, REST = {};

    final Slab s;
    private final Activity a;

    private PanelSkin(Activity a) {
        this.a = a;
        s = GroupsDialog.slab(a);
    }

    /** Null with another look: the panel is then as it was */
    public static PanelSkin of(Activity a) { return Ui.groups() ? new PanelSkin(a) : null; }

    /** The colours the launcher worked out from the game's picture; the game runs in a process of its own. A game started past the launcher: from its cover, when it has one */
    static void colours(Activity a, Game g) {
        int[] kept = Look.kept(a, g.orderId());
        Bitmap cover = kept == null ? Covers.bitmap(a, g) : null;
        Look.set(kept != null ? kept : cover == null ? Look.OWN : Look.of(g.orderId(), new BitmapDrawable(a.getResources(), cover)), false);
    }

    /** The room the leaning end takes beside the rows */
    int lean() { return s.px(LEAN + EDGE_2); }

    private float text() { return PanelLook.textScale(Setting.PANEL_TEXT.get(a)); }
    private int high() { return PanelLook.rowPx(Setting.PANEL_SIZE.get(a), a.getResources().getDisplayMetrics().density); }

    // ---- The menu's column ----

    void header(LinearLayout header, TextView title, TextView sub) {
        header.setPadding(s.px(18), s.px(14), s.px(14), s.px(8));
        s.style(title, 23 * text(), 0xffffffff, Slab.HEAVY);
        title.setMaxLines(2);
        title.setAccessibilityHeading(true);
        s.style(sub, 13 * text(), quiet(), Slab.SEMI);
        sub.setPadding(0, s.px(4), 0, 0);
    }

    void menuRow(LinearLayout row) {
        s.style((TextView) row.getChildAt(1), 17 * text(), 0xffffffff, Slab.BOLD);
        row.setPaddingRelative(s.px(18), 0, s.px(14), 0);
        ViewGroup.MarginLayoutParams lp = (ViewGroup.MarginLayoutParams) row.getLayoutParams();
        lp.height = high();
        lp.setMarginStart(s.px(6));
        lp.setMarginEnd(s.px(6));
        Slab.press(row, .97f);
        row.setBackground(new Skin(s, Skin.Kind.PICK, CORNER).own(0));
    }

    /** @param at a controller stands on it; shows: its section is open */
    void menuRow(LinearLayout row, boolean at, boolean shows) {
        ((Skin) row.getBackground()).own(at ? Look.hi() : shows ? Look.flood() : 0);
        row.setForeground(at && shows ? ring(0) : null);
        int ink = at ? Look.deep() : 0xffffffff;
        ((ImageView) row.getChildAt(0)).setImageTintList(ColorStateList.valueOf(at ? ink : Look.hi()));
        ((TextView) row.getChildAt(1)).setTextColor(ink);
    }

    // ---- A section's rows ----

    private static int quiet() { return 0xffd2cadd; }
    int value() { return Look.hi(); }

    private static ColorStateList ink(int[] state, int then) { return new ColorStateList(new int[][] {OFF, state, REST}, new int[] {0x66ffffff, then, 0xffffffff}); }

    /** Dresses v and all in it; what already is stays as it is */
    void dress(View v) {
        if (v instanceof SeekBar b) slider(b);
        else if (v instanceof TextView t) {
            if (t.getBackground() instanceof Skin) return;
            if (t instanceof RadioButton b) choice(b);
            else if (t instanceof CompoundButton b) toggle(b);
            else if (t instanceof Button b) button(b);
            else words(t);
        } else if (v instanceof ViewGroup g) for (int i = 0; i < g.getChildCount(); i++) dress(g.getChildAt(i));
    }

    private void words(TextView t) {
        if (t.getTypeface() == Slab.face(a, Slab.HEAVY) || t.getTypeface() == Slab.face(a, Slab.BOLD) || t.getTypeface() == Slab.face(a, Slab.SEMI)) return;
        boolean bold = t.getTypeface() != null && t.getTypeface().isBold(), note = t.getTextSize() <= TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, NOTE_SP, a.getResources().getDisplayMetrics());
        int side = s.px(8);
        if (t.isAccessibilityHeading()) {
            s.style(t, 18 * text(), Look.hi(), Slab.HEAVY);
            t.setPaddingRelative(side, s.px(t == ((ViewGroup) t.getParent()).getChildAt(0) ? 2 : 18), side, s.px(5));
        } else if (note) {
            s.style(t, 13 * text(), quiet(), bold ? Slab.BOLD : Slab.SEMI);
            t.setLineSpacing(0, 1.12f);
            t.setPaddingRelative(side, s.px(3), side, s.px(4));
        } else {
            s.style(t, 15 * text(), 0xffffffff, Slab.BOLD);
            t.setPaddingRelative(side, s.px(8), side, s.px(3));
        }
    }

    private void row(TextView t, Skin.Kind kind, ColorStateList ink) {
        s.style(t, 16 * text(), 0, Slab.BOLD);
        t.setTextColor(ink);
        t.setBackground(new Skin(s, kind, CORNER));
        t.setStateListAnimator(null);
        t.setDefaultFocusHighlightEnabled(false);
        t.setMinWidth(0);
        t.setMinimumWidth(0);
        t.setMinHeight(high());
        t.setMinimumHeight(high());
        t.setPaddingRelative(s.px(SIDE), s.px(6), s.px(SIDE), s.px(6));
        if (t.getLayoutParams() != null) t.getLayoutParams().width = ViewGroup.LayoutParams.MATCH_PARENT;
    }

    private void choice(RadioButton b) {
        row(b, Skin.Kind.PICK, ink(CHECKED, Look.deep()));
        b.setButtonDrawable(null);
        if (!(b.getParent() instanceof RadioGroup g) || g.getOrientation() != LinearLayout.HORIZONTAL) return;
        b.setLayoutParams(new RadioGroup.LayoutParams(0, high(), 1));   // choices beside each other share the width
        b.setGravity(Gravity.CENTER);
        b.setMaxLines(1);
        b.setPadding(s.px(9), 0, s.px(9), 0);
        s.shrink(b);
    }

    private void toggle(CompoundButton b) {
        row(b, Skin.Kind.ROW, ink(REST, 0xffffffff));
        b.setButtonDrawable(null);
        b.setCompoundDrawablesRelativeWithIntrinsicBounds(null, null, new Slab.Track(s.unit), null);
        b.setCompoundDrawablePadding(s.px(8));
    }

    private void button(Button b) {
        boolean opens = (b.getGravity() & Gravity.HORIZONTAL_GRAVITY_MASK) != Gravity.CENTER_HORIZONTAL;   // a row with its value (SidePanel.row), or a button
        row(b, opens ? Skin.Kind.ROW : Skin.Kind.PLAIN, ink(opens ? REST : FOCUSED, opens ? 0xffffffff : Look.deep()));
        b.setAllCaps(false);
        if (opens) return;
        ((Skin) b.getBackground()).inside();
        Slab.press(b, .97f);
        ViewGroup.MarginLayoutParams lp = (ViewGroup.MarginLayoutParams) b.getLayoutParams();
        lp.topMargin = lp.bottomMargin = s.px(4);
    }

    private void slider(SeekBar b) {
        b.setMinimumHeight(high());
        b.setProgressTintList(ColorStateList.valueOf(Look.hi()));
        b.setProgressBackgroundTintList(ColorStateList.valueOf(0xffffffff));
        LayerDrawable knob = new LayerDrawable(new Drawable[] {new Skin(s, Skin.Kind.PICK, 5).own(Look.hi())});
        knob.setLayerSize(0, s.px(14), s.px(24));
        b.setThumb(knob);
        b.setSplitTrack(false);
    }

    /** Where a controller stands: choices and sliders get a ring in the second colour, the other rows light up by themselves */
    void focus(View v, boolean adjusting) {
        v.setDefaultFocusHighlightEnabled(false);
        v.setForeground(v instanceof RadioButton || v instanceof SeekBar ? ring(adjusting ? Look.part(Look.two(), .28f) : 0) : null);
    }

    private Skin ring(int fill) { return new Skin(s, Skin.Kind.RING, CORNER).own(fill); }

    // ---- Around it ----

    /** A pop-up in the same look */
    AlertDialog.Builder dialog() {
        return new AlertDialog.Builder(a, R.style.Theme_Asterwake_GroupsDialog) {
            @Override public AlertDialog create() {
                AlertDialog d = super.create();
                GroupsDialog.prepare(a, d);
                return d;
            }
        };
    }

    /** Words over the game: the hint on how to open the menu */
    public void hint(TextView t) {
        s.style(t, 15, 0xffffffff, Slab.SEMI);
        t.setLineSpacing(0, 1.12f);
        t.setBackground(new Skin(s, Skin.Kind.PANEL, 14).lean(.06f).inside());
        t.setPadding(s.px(18), s.px(12), s.px(18), s.px(12));
    }

    /** A screen the game waits behind (its controllers, the shaders before the first picture): its ground, letters and buttons */
    public void waiting(View ground, ViewGroup column, TextView title, TextView... buttons) {
        ground.setBackground(new ColorDrawable(Look.part(Look.night(), .95f)));
        for (TextView b : buttons) {
            s.style(b, 17, 0xffffffff, Slab.BOLD);
            b.setBackground(new Skin(s, Skin.Kind.PLAIN, CORNER).inside());
            b.setStateListAnimator(null);
            b.setPadding(s.px(26), s.px(11), s.px(26), s.px(11));
            Slab.press(b, .97f);
        }
        letters(column, title);
    }

    /** The letters of this look at the size and colour the texts have; the title in the heavy ones */
    void letters(ViewGroup in, TextView title) {
        for (int i = 0; i < in.getChildCount(); i++) {
            if (in.getChildAt(i) instanceof ViewGroup g) letters(g, title);
            else if (in.getChildAt(i) instanceof TextView t && !(t.getBackground() instanceof Skin)) t.setTypeface(Slab.face(a, t == title ? Slab.HEAVY : Slab.BOLD));
        }
    }

    /** One player's card: filled with the controller's own colour once it has joined (0: it has none) */
    void player(ViewGroup card, boolean joined, int colour) {
        int to = !joined ? 0 : colour != 0 ? colour : Look.flood();
        if (Integer.valueOf(to).equals(card.getTag())) return;   // asked ten times a second
        card.setTag(to);
        card.setBackground(joined ? new Skin(s, Skin.Kind.PICK, 14).lean(.06f).inside().own(to) : new Skin(s, Skin.Kind.PANEL, 14).lean(.06f).inside());
        int ink = joined && Color.luminance(to) > .4f ? 0xff101014 : 0xffffffff;
        for (int i = 0; i < card.getChildCount(); i++) ((TextView) card.getChildAt(i)).setTextColor(ink);
    }

    /** What the menu stands on: from the reading side to a leaning end with the two coloured edges */
    Drawable ground() { return new Ground(); }

    private final class Ground extends Drawable {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

        @Override public void draw(Canvas k) {
            float w = getBounds().width(), h = getBounds().height(), lean = s.px(LEAN), end = w - s.px(EDGE_2) - lean / 2;
            int n = k.save();
            if (s.rtl) k.scale(-1, 1, w / 2, 0);
            k.translate(0, h / 2);
            k.skew(-lean / h, 0);
            k.translate(0, -h / 2);
            band(k, end + s.px(EDGE), end + s.px(EDGE_2), h, Look.two());
            band(k, end, end + s.px(EDGE), h, Look.hi());
            band(k, -lean, end, h, Look.part(Look.panel(), .97f));
            paint.setShader(new LinearGradient(0, 0, w * .5f, h * .8f, Look.part(Look.flood(), .4f), Look.flood() & 0xffffff, Shader.TileMode.CLAMP));
            k.drawRect(-lean, 0, end, h, paint);
            paint.setShader(null);
            k.restoreToCount(n);
        }

        private void band(Canvas k, float from, float to, float h, int colour) {
            paint.setColor(colour);
            k.drawRect(from, 0, to, h, paint);
        }

        @Override public void setAlpha(int alpha) { }
        @Override public void setColorFilter(ColorFilter f) { }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }
}
