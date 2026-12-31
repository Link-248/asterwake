package dev.nxnative.android.ui;

import android.animation.ValueAnimator;
import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RadialGradient;
import android.graphics.Shader;
import android.os.PowerManager;
import android.view.View;
import android.widget.FrameLayout;

import java.util.ArrayList;
import java.util.List;
import java.util.Random;

/**
 * Space behind every screen: glowing clouds in the {@link Look}'s colours, three depths of stars that drift, a few that twinkle and now and then a shooting star.
 * It stands still in power saving, with animations switched off and whenever its screen is not to be seen (a game covers it), and takes fewer steps while a game is being prepared.
 */
@SuppressLint("ViewConstructor")
public final class Sky extends FrameLayout {
    private static final int[] COUNT = {90, 40, 12}, SAIL_S = {90, 60, 40};   // stars on the design's screen, and how long one drift takes
    private static final float[] SMALL = {.5f, .9f, 1.5f}, LARGE = {.9f, 1.4f, 2.1f}, SHINE = {.55f, .8f, 1};
    private static final float SCREEN = 300000, DRIFT_X = 14, DRIFT_Y = 7, SLOPE = (float) Math.tan(Math.toRadians(11)), TWINKLE_S = 4.8f, SHOOT_S = 9;
    private static final int TWINKLES = 9, SHOOT_MS = 800, LOOK_MS = 1000;

    private final float dp;
    private final boolean quiet;
    private static final int TOP = 84;
    private final List<View> stars = new ArrayList<>(), twinkles = new ArrayList<>();
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final View ground;
    private View shot;
    private static float time;   // the next page's sky goes on where this one was
    private float looked;
    private int step;   // ms from one step to the next; 0: it stands still
    private int filledW, filledH;
    private final Runnable tick = this::tick;

    /** @param quiet behind lists: fainter, and nothing twinkles */
    public Sky(Context c, boolean quiet) {
        super(c);
        this.quiet = quiet;
        dp = c.getResources().getDisplayMetrics().density;
        ground = new View(c) { @Override protected void onDraw(Canvas k) { paintGround(k, getWidth(), getHeight()); } };
        ground.setLayerType(LAYER_TYPE_HARDWARE, null);   // drawn again only when the colours change
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
    }

    /** Filled before its first frame: filled after it, the bare window showed for a moment each time Home was built anew (a game's preparation ended) */
    @Override protected void onMeasure(int across, int down) {
        int w = MeasureSpec.getSize(across), h = MeasureSpec.getSize(down);
        if (w != filledW || h != filledH) {
            filledW = w;
            filledH = h;
            fill(w / dp, h / dp);
        }
        super.onMeasure(across, down);
    }

    private void fill(float w, float h) {
        removeAllViews();
        stars.clear();
        twinkles.clear();
        shot = null;
        if (w <= 0 || h <= 0) return;
        setLayoutDirection(LAYOUT_DIRECTION_LTR);   // its places are counted from the left
        addView(ground, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        Random at = new Random(7);   // the same sky every time
        for (int depth = 0; depth < COUNT.length; depth++) stars(at, depth, w, h);
        if (!quiet) {
            for (int i = 0; i < TWINKLES; i++) twinkle(at, i, w, h);
            shot(w);
        }
        place();
    }

    private void stars(Random at, int depth, float w, float h) {
        int n = Math.min(3 * COUNT[depth], Math.round(COUNT[depth] * w * h / SCREEN));
        float[] star = new float[n * 3];
        int[] ink = new int[n];
        for (int i = 0; i < n; i++) {
            star[i * 3] = (-60 + at.nextFloat() * (w + 120)) * dp;
            star[i * 3 + 1] = (-30 + at.nextFloat() * (h + 60)) * dp;
            star[i * 3 + 2] = (SMALL[depth] + at.nextFloat() * (LARGE[depth] - SMALL[depth])) * dp;
            ink[i] = at.nextInt(4);
            if (depth > 0 && star[i * 3 + 1] < TOP * dp) star[i * 3 + 2] = 0;   // beside the names at the top a large star looks like a stray dot
        }
        View v = new View(getContext()) {
            @Override protected void onDraw(Canvas k) {
                for (int i = 0; i < n; i++) {
                    paint.setColor(ink[i] == 0 ? Look.hi() : ink[i] == 1 ? Look.two() : 0xffffffff);
                    k.drawCircle(star[i * 3], star[i * 3 + 1], star[i * 3 + 2], paint);
                }
            }
            @Override public boolean hasOverlappingRendering() { return false; }
        };
        v.setAlpha(SHINE[depth] * (quiet ? .6f : 1));
        addView(v, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        stars.add(v);
    }

    private void twinkle(Random at, int i, float w, float h) {
        float size = (5 + at.nextFloat() * 5) * dp;
        View v = new View(getContext()) {
            private final Path star = star(size);
            @Override protected void onDraw(Canvas k) {
                paint.setColor(i % 2 == 0 ? Look.two() : Look.hi());
                k.drawPath(star, paint);
            }
        };
        LayoutParams lp = new LayoutParams((int) (2 * size), (int) (2 * size));
        lp.leftMargin = (int) ((20 + at.nextFloat() * (w - 40)) * dp - size);
        lp.topMargin = (int) ((20 + at.nextFloat() * (h - 40)) * dp - size);
        addView(v, lp);
        twinkles.add(v);
    }

    /** A star with four thin points, in a square twice its size */
    private static Path star(float size) {
        Path p = new Path();
        p.moveTo(size, 0);
        p.quadTo(size, size, 2 * size, size);
        p.quadTo(size, size, size, 2 * size);
        p.quadTo(size, size, 0, size);
        p.quadTo(size, size, size, 0);
        p.close();
        return p;
    }

    private void shot(float w) {
        View v = new View(getContext()) {
            @Override protected void onDraw(Canvas k) {
                paint.setShader(new LinearGradient(0, 0, getWidth(), 0, new int[] {0xffffffff, Look.hi(), Look.hi() & 0xffffff}, new float[] {0, .2f, 1}, Shader.TileMode.CLAMP));
                k.drawRoundRect(0, 0, getWidth(), getHeight(), getHeight() / 2f, getHeight() / 2f, paint);
                paint.setShader(null);
            }
        };
        LayoutParams lp = new LayoutParams((int) (170 * dp), (int) (3 * dp));
        lp.leftMargin = (int) (w * .62f * dp);
        lp.topMargin = (int) (-20 * dp);
        v.setRotation(-34);
        v.setAlpha(0);
        addView(v, lp);
        shot = v;
    }

    private void place() {
        for (int i = 0; i < stars.size(); i++) {
            float at = -(float) Math.cos(Math.PI * time / SAIL_S[i]);
            stars.get(i).setTranslationX(at * DRIFT_X * dp);
            stars.get(i).setTranslationY(at * DRIFT_Y * dp);
        }
        for (int i = 0; i < twinkles.size(); i++) {
            float at = .5f - .5f * (float) Math.cos(2 * Math.PI * (time / TWINKLE_S + (i % 3 + 1) / 3f));
            View v = twinkles.get(i);
            v.setScaleX(.45f + .7f * at);
            v.setScaleY(.45f + .7f * at);
            v.setAlpha(.5f + .5f * at);
        }
    }

    private void shoot() {
        View v = shot;
        v.setTranslationX(180 * dp);
        v.setTranslationY(-120 * dp);
        v.setAlpha(1);
        v.animate().translationX(-460 * dp).translationY(312 * dp).setDuration(SHOOT_MS).setInterpolator(new android.view.animation.LinearInterpolator()).withEndAction(() -> v.setAlpha(0)).start();
    }

    private void tick() {
        if (looked <= 0) { step = step(); looked = LOOK_MS; }
        looked -= step > 0 ? step : LOOK_MS;
        if (step > 0) {
            float before = time;
            time += step / 1000f;
            place();
            if (shot != null && (int) (time / SHOOT_S) > (int) (before / SHOOT_S)) shoot();
        }
        postDelayed(tick, step > 0 ? step : LOOK_MS);
    }

    /** Whether a game is being prepared (NxApp): the sky then takes fewer steps */
    public static java.util.function.BooleanSupplier preparing = () -> false;

    private int step() {
        PowerManager power = getContext().getSystemService(PowerManager.class);
        // Seen, not focused: with two screens the other one has the focus after a touch there
        return SkyPace.step(getWindowVisibility() == VISIBLE && isShown(), ValueAnimator.areAnimatorsEnabled(), power != null && power.isPowerSaveMode(),
                preparing.getAsBoolean());
    }

    @Override protected void onAttachedToWindow() { super.onAttachedToWindow(); postDelayed(tick, LOOK_MS); }
    @Override protected void onDetachedFromWindow() { removeCallbacks(tick); super.onDetachedFromWindow(); }
    @Override protected void onWindowVisibilityChanged(int now) { super.onWindowVisibilityChanged(now); looked = 0; }

    private void paintGround(Canvas k, float w, float h) {
        k.drawColor(Look.night());
        glow(k, w, h, w * .12f, h, w * .6f, h * .7f, Look.part(Look.flood(), .62f), .72f);
        glow(k, w, h, w * .48f, h * .12f, w * .46f, h * .6f, Look.part(Look.flood(), .46f), .74f);
        glow(k, w, h, w * .3f, h * .52f, w * .34f, h * .46f, Look.part(Look.two(), .15f), .76f);
        streak(k, w, h, .09f, .05f);
        streak(k, w, h, .38f, .09f);
        streak(k, w, h, .6f, .02f);
    }

    private void glow(Canvas k, float w, float h, float x, float y, float rx, float ry, int colour, float end) {
        RadialGradient g = new RadialGradient(0, 0, 1, new int[] {colour, colour & 0xffffff}, new float[] {0, end}, Shader.TileMode.CLAMP);
        Matrix m = new Matrix();
        m.setScale(rx, ry);
        m.postTranslate(x, y);
        g.setLocalMatrix(m);
        paint.setShader(g);
        k.drawRect(0, 0, w, h, paint);
        paint.setShader(null);
    }

    private void streak(Canvas k, float w, float h, float at, float wide) {
        float top = -.2f * h, bottom = 1.2f * h;
        int bright = Look.part(Look.hi(), .16f), none = bright & 0xffffff;
        int n = k.save();
        k.translate(0, h / 2);
        k.skew(-SLOPE, 0);
        k.translate(0, -h / 2);
        paint.setShader(new LinearGradient(0, top, 0, bottom, new int[] {none, bright, none}, new float[] {0, .55f, 1}, Shader.TileMode.CLAMP));
        k.drawRect(w * at, top, w * (at + wide), bottom, paint);
        paint.setShader(null);
        k.restoreToCount(n);
    }
}
