package dev.nxnative.android.ui;

import dev.nxnative.android.base.App;

import android.animation.ArgbEvaluator;
import android.animation.ValueAnimator;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Rect;
import android.graphics.drawable.BitmapDrawable;
import android.graphics.drawable.Drawable;
import android.view.View;
import android.view.animation.PathInterpolator;

import java.lang.ref.WeakReference;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Map;
import java.util.stream.Collectors;

/** The colours on the screen now: those of the game in front ({@link GameColours}), or of a section of the settings. One screen shows at a time, so there is one set of them. */
public final class Look {
    /** Whether a page's rows have the width for a long value beside the title */
    public static boolean wideRows = true;
    /** Everything that moves slows down the same way */
    public static final PathInterpolator EASE = new PathInterpolator(.2f, .8f, .2f, 1);
    public static final int GLIDE_MS = 180, WIPE_MS = 250;
    private static final int SIDE = 64;

    /** Asterwake's own: no game in front, or one whose picture has no colour */
    public static final int[] OWN = GameColours.of(new int[] {0xff000000}, 1);
    public static final int[] LOOK = {0xff4f0d47, 0xffa3258f, 0xffffb0f2, 0xffffd34d}, GAMES = {0xff2a1466, 0xff6636d0, 0xffcdb8ff, 0xff6ff0e0}, CONTROLS = {0xff0a2d66, 0xff1a62c2, 0xffa5d8ff, 0xffffd34d},
            FILES = {0xff083a26, 0xff12784d, 0xff8ff5bd, 0xffffd34d}, HELP = {0xff4c1f05, 0xffa84a08, 0xffffc681, 0xff8fe3ff}, ADVANCED = {0xff4c0a1c, 0xffb51f45, 0xffffb3c2, 0xffffe07a};

    private static int[] now = OWN, goal = OWN, wanted = OWN;
    private static boolean follows = true;
    private static ValueAnimator turn;
    private static final Map<String, int[]> KNOWN = new HashMap<>();
    private static final Map<String, Integer> FROM = new HashMap<>();   // the picture they are from
    private static WeakReference<View> screen = new WeakReference<>(null);

    private Look() {}

    /** The dark ground, the full colour, the bright one for what is chosen, and the second bright one */
    public static int deep() { return now[0]; }
    public static int flood() { return now[1]; }
    public static int hi() { return now[2]; }
    public static int two() { return now[3]; }

    public static int night() { return mix(0xff07040f, now[0], .45f); }
    public static int panel() { return mix(0xff08040c, now[0], .62f); }
    /** An unchosen button */
    public static int button() { return mix(now[1], now[0], .72f); }
    static int line() { return part(now[2], .42f); }
    static int bar() { return part(now[2], .09f); }
    public static int chip() { return part(now[2], .15f); }

    public static int part(int colour, float alpha) { return colour & 0xffffff | Math.round(alpha * 255) << 24; }

    public static int mix(int a, int b, float t) { return (int) new ArgbEvaluator().evaluate(t, a, b); }

    /** The screen that is drawn in these colours; it is drawn again whenever they change */
    public static void on(View v) { screen = new WeakReference<>(v); }

    static int[] goal() { return goal; }

    /** Settings › Look › Colours follow the game: off, every screen has Asterwake's own purple */
    public static void follow(boolean on, boolean animate) {
        follows = on;
        set(wanted, animate);
    }

    public static void set(int[] look, boolean animate) {
        wanted = look;
        int[] to = follows ? look : OWN;
        if (Arrays.equals(to, goal)) return;
        goal = to;
        if (turn != null) turn.cancel();
        if (!animate || !ValueAnimator.areAnimatorsEnabled()) { now = to; redraw(); return; }
        int[] from = now;
        turn = ValueAnimator.ofFloat(0, 1).setDuration(WIPE_MS);
        turn.addUpdateListener(t -> {
            float at = t.getAnimatedFraction();
            now = at >= 1 ? to : new int[] {mix(from[0], to[0], at), mix(from[1], to[1], at), mix(from[2], to[2], at), mix(from[3], to[3], at)};
            redraw();
        });
        turn.start();
    }

    private static void redraw() {
        View v = screen.get();
        if (v != null) repaint(v);
    }

    /** What has a colour of its own in words says so with {@link Inked} */
    private static void repaint(View v) {
        v.invalidate();
        if (v.getBackground() instanceof Skin s) s.invalidateSelf();
        if (v instanceof Inked i) i.ink();
        if (v instanceof android.view.ViewGroup g) for (int i = 0; i < g.getChildCount(); i++) repaint(g.getChildAt(i));
    }

    /** A view whose words change colour with the look */
    public interface Inked { void ink(); }

    /** The colours of a game's picture, worked out once for each picture it had. Without one: what it had last. */
    public static int[] of(String key, Drawable picture) {
        if (!follows) return OWN;
        if (picture == null) return KNOWN.getOrDefault(key, OWN);
        int id = picture instanceof BitmapDrawable d && d.getBitmap() != null ? d.getBitmap().getGenerationId() : picture.hashCode();
        if (Integer.valueOf(id).equals(FROM.put(key, id))) return KNOWN.get(key);
        Bitmap b = Bitmap.createBitmap(SIDE, SIDE, Bitmap.Config.ARGB_8888);
        Rect old = new Rect(picture.getBounds());
        picture.setBounds(0, 0, SIDE, SIDE);
        picture.draw(new Canvas(b));
        picture.setBounds(old);
        int[] px = new int[SIDE * SIDE];
        b.getPixels(px, 0, SIDE, 0, 0, SIDE, SIDE);
        b.recycle();
        int[] c = GameColours.of(px, SIDE);
        KNOWN.put(key, c);
        keep(key, c);
        return c;
    }

    private static final String KEPT = "game_looks";

    /** For the in-game menu, whose process has no pictures */
    private static void keep(String key, int[] c) {
        if (App.context == null) return;
        String says = Arrays.stream(c).mapToObj(Integer::toString).collect(Collectors.joining(" "));
        SharedPreferences p = App.context.getSharedPreferences(KEPT, Context.MODE_PRIVATE);
        if (!says.equals(p.getString(key, null))) p.edit().putString(key, says).apply();
    }

    /** The colours a game had in the launcher last; null: it was never shown there */
    public static int[] kept(Context c, String key) {
        String says = c.getSharedPreferences(KEPT, Context.MODE_PRIVATE).getString(key, "");
        return says.isEmpty() ? null : Arrays.stream(says.split(" ")).mapToInt(Integer::parseInt).toArray();
    }
}
