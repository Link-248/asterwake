package dev.nxnative.android.ui;

import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.drawable.Drawable;

/** The one shape of the design: a box with round corners that leans to the reading side, in the colours of the {@link Look}. The words on it stand upright by themselves. */
public final class Skin extends Drawable implements PadFocus.OwnRing {
    public enum Kind {
        /** The button to press first */ MAIN,
        /** Any other button */ PLAIN,
        /** A row of a list */ ROW,
        /** A choice in a pop-up: bright once it is taken */ CHOICE,
        /** The small box behind an icon */ CHIP,
        /** What lies over the sky */ PANEL,
        /** The field that words are typed into */ FIELD,
        /** An icon on its own */ BARE,
        /** A tile that adds something */ DASHED,
        /** One of several choices on a page: bright while it is the one */ PICK,
        /** The ring around what a controller stands on */ RING
    }

    public static final float LEAN = (float) Math.tan(Math.toRadians(11));
    private static final float EDGE = 1.5f, RING = 3;

    private final Kind kind;
    private final float unit, radius, insetY;
    private float insetX;
    private final boolean mirrored, row;
    private float lean = LEAN;
    private int own;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF box = new RectF();
    private boolean on, focused, pressed, enabled = true, fixed;

    public Skin(Slab s, Kind kind, float radius) { this(s.unit, s.rtl, kind, radius); }

    public Skin(float unit, boolean rtl, Kind kind, float radius) {
        this.kind = kind;
        this.unit = unit;
        this.radius = radius * unit;
        mirrored = rtl;
        row = kind == Kind.ROW || kind == Kind.CHOICE || kind == Kind.PICK || kind == Kind.RING;
        insetX = row ? 5 * unit : 0;
        insetY = row ? 2 * unit : 0;
    }

    /** How far it leans, as the tangent of its angle */
    public Skin lean(float by) { lean = by; return this; }

    /** Keeps the leaning corners inside the view, where a scrolling page would cut them off */
    public Skin inside() { insetX = 5 * unit; return this; }

    /** A colour of its own instead of the look's; 0: none */
    Skin tint(int colour) { own = colour; return this; }

    /** Exactly this colour, whatever the state; 0: nothing */
    public Skin own(int colour) { if (!fixed || own != colour) { fixed = true; own = colour; invalidateSelf(); } return this; }

    /** Chosen, apart from having the focus */
    void on(boolean is) { if (on != is) { on = is; invalidateSelf(); } }

    @Override public boolean isStateful() { return true; }
    @Override public boolean hasFocusStateSpecified() { return true; }

    @Override protected boolean onStateChange(int[] state) {
        boolean f = false, p = false, e = false, c = false;
        for (int s : state) {
            f |= s == android.R.attr.state_focused || kind == Kind.CHOICE && s == android.R.attr.state_selected;
            p |= s == android.R.attr.state_pressed;
            e |= s == android.R.attr.state_enabled;
            c |= s == android.R.attr.state_checked;
        }
        if (kind != Kind.PICK) c = on;
        if (f == focused && p == pressed && e == enabled && c == on) return false;
        on = c;
        focused = f;
        pressed = p;
        enabled = e;
        invalidateSelf();
        return true;
    }

    @Override public void draw(Canvas k) {
        Rect b = getBounds();
        box.set(b.left + insetX, b.top + insetY, b.right - insetX, b.bottom - insetY);
        int n = k.save();
        k.translate(b.exactCenterX(), b.exactCenterY());
        float by = row ? Math.min(lean, 2 * (insetX + unit) / Math.max(1, b.height())) : lean;   // a tall row ends where the others do; past the list its corners were cut off
        k.skew(mirrored ? by : -by, 0);
        k.translate(-b.exactCenterX(), -b.exactCenterY());
        fill(k);
        edge(k);
        k.restoreToCount(n);
    }

    private void fill(Canvas k) {
        boolean lit = kind == Kind.BARE && focused, chosen = kind == Kind.CHOICE && (on || focused);
        int c = switch (kind) {
            case MAIN -> focused ? 0xffffffff : own != 0 ? own : Look.hi();
            case PLAIN -> focused ? 0xffffffff : Look.button();
            case ROW -> focused || on ? Look.flood() : Look.bar();
            case CHOICE -> chosen ? Look.hi() : Look.bar();
            case CHIP -> on ? Look.hi() : Look.chip();
            case PANEL -> Look.part(Look.panel(), .93f);
            case FIELD -> Look.night();
            case BARE -> lit ? 0xffffffff : 0;
            case DASHED -> focused ? Look.flood() : Look.bar();
            case PICK -> fixed ? own : on ? Look.hi() : Look.bar();
            case RING -> own;
        };
        if (pressed && c != 0) c = Look.mix(c, kind == Kind.MAIN || chosen || kind == Kind.PICK && on ? Look.deep() : 0xffffffff, .16f);
        if (pressed && c == 0) c = Look.chip();
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(enabled ? c : Look.part(c, .4f * (c >>> 24) / 255));
        k.drawRoundRect(box, radius, radius, paint);
        if (kind != Kind.PANEL) return;
        paint.setShader(new LinearGradient(box.left, box.top, box.left + box.width() * .5f, box.top + box.height() * .8f, Look.part(Look.flood(), .34f), Look.flood() & 0xffffff, Shader.TileMode.CLAMP));
        k.drawRoundRect(box, radius, radius, paint);
        paint.setShader(null);
    }

    private void edge(Canvas k) {
        float wide = 0;
        int c = 0;
        if (kind == Kind.ROW && (focused || on)) { wide = 2; c = Look.hi(); }
        else if (kind == Kind.PANEL || kind == Kind.DASHED || kind == Kind.FIELD || kind == Kind.PLAIN && !focused) { wide = kind == Kind.DASHED ? 2 : EDGE; c = focused ? Look.hi() : Look.line(); }
        else if (focused && (kind == Kind.MAIN || kind == Kind.PLAIN)) { wide = RING; c = Look.two(); }
        else if (kind == Kind.RING) { wide = RING; c = Look.two(); }
        if (wide == 0) return;
        float half = wide * unit / 2;
        box.inset(half, half);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(wide * unit);
        paint.setColor(c);
        if (kind == Kind.DASHED) paint.setPathEffect(new android.graphics.DashPathEffect(new float[] {7 * unit, 6 * unit}, 0));
        k.drawRoundRect(box, radius - half, radius - half, paint);
        paint.setPathEffect(null);
    }

    @Override public void getOutline(android.graphics.Outline o) { o.setEmpty(); }
    @Override public void setAlpha(int a) { }
    @Override public void setColorFilter(ColorFilter f) { }
    @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
}
