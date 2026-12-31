package dev.nxnative.android.play;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.ComputeProgress;
import dev.nxnative.android.library.LayerStatus;
import dev.nxnative.android.library.LayerWatch;
import dev.nxnative.android.library.ShaderLibs;
import dev.nxnative.android.prepare.PrepareScreen;
import dev.nxnative.android.settings.GpuDriver;
import dev.nxnative.android.settings.LayerLabel;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.ProgressRing;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.updates.ExitWatch;
import dev.nxnative.android.updates.LogProvider;
import dev.nxnative.android.updates.Reports;

import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Handler;
import android.view.Gravity;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Comparator;
import java.util.Date;
import java.util.Locale;

public final class PrepareOverlay {
    private final GameActivity act;
    private final Handler ui;

    public PrepareOverlay(GameActivity act, Handler ui) {
        this.act = act;
        this.ui = ui;
    }

    private static final int KEEP_LOGS = 10;

    private TextView overlay;
    private TextView tag, fps;   // the build tag (top left) and the frame rate with the other items (top right, Overlay) as views over the game, shown only while the host's present does not draw them (fpsTick)
    private Overlay stats;
    private Overlay.Block tagBlock, fpsBlock;   // the build tag and the items as pixels for the host's present (fpsTick)
    private String fpsShown;   // the text the top-right view has (Overlay.key): set again only when it changes
    private static Boolean overlayEnv;   // DM_OVERLAY in env.txt: overrides the setting for this run (static: a screen created again keeps it)
    private File log;

    public void addLog(FrameLayout root) {
        // The log's last lines (tail()): bottom left, one block only as high as its text, so it stays clear of the build tag in the corner above
        overlay = overlayText(Gravity.BOTTOM | Gravity.START, 1f);
        root.addView(overlay, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.START));
    }

    public void addStats(FrameLayout root) {
        // The build tag: an overlay item, on by default (fpsTick follows the switches); bold, flush in the top-left corner
        tag = overlayText(Gravity.TOP | Gravity.START, 1f);
        tag.setText(Prefs.buildTag(act));
        tag.setTypeface(Typeface.DEFAULT_BOLD);
        tag.setVisibility(overlayOn() && Prefs.overlayItem(act, "tag") ? View.VISIBLE : View.GONE);
        root.addView(tag, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START));
        // The log block may grow at most up to the tag's bottom edge (its top margin), so a long log never runs under the tag
        tag.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
            FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) overlay.getLayoutParams();
            int top = b + ((FrameLayout.LayoutParams) tag.getLayoutParams()).topMargin;
            if (lp.topMargin != top) { lp.topMargin = top; overlay.post(overlay::requestLayout); }
        });
        fps = overlayText(Gravity.TOP | Gravity.END, 0.85f);
        root.addView(fps, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.END));
        // The same two blocks for the host's present, which draws them into the game's images (Overlay.Block): the views show only when it does not
        TextView tagPic = overlayText(Gravity.TOP | Gravity.START, 1f);
        tagPic.setTypeface(Typeface.DEFAULT_BOLD);
        tagBlock = new Overlay.Block(0, tagPic);
        fpsBlock = new Overlay.Block(1, overlayText(Gravity.TOP | Gravity.END, 0.85f));
        stats = new Overlay(act);
    }

    /** The overlay's text (build tag, stats, log lines): all one small size, 8 sp (at 11-12 sp they covered the touch buttons games put in the corners), white with a
     *  shadow on a faint dark pill with tight padding, so it reads over any scene; touches pass through to the controls */
    static final int OVERLAY_SP = 8;
    private TextView overlayText(int gravity, float alpha) {
        TextView t = new TextView(act);
        float dp = act.getResources().getDisplayMetrics().density;
        t.setTextColor(Color.WHITE);
        t.setShadowLayer(2, 0, 0, Color.BLACK);
        t.setTextSize(OVERLAY_SP);
        t.setGravity(gravity);
        t.setAlpha(alpha);
        t.setPadding(Math.round(3 * dp), Math.round(1 * dp), Math.round(3 * dp), Math.round(1 * dp));
        android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable();
        bg.setColor(0x80000000);
        bg.setCornerRadius(3 * dp);
        t.setBackground(bg);
        t.setClickable(false);
        t.setFocusable(false);
        return t;
    }

    /**
     * The overlay stays clear of the window's rounded corners and the display cutout (issue #105: the window is edge to edge, so a corner cut the top-right items in half).
     * From the window's insets, per corner, whatever the display: RoundedCorner's radius (null where the window does not reach a corner), and the cutout's safe insets
     * (OverlayInset). The views get it as margins, the blocks the host draws as transparent margin in their bitmaps (Overlay.Block.inset)
     */
    public void insetOverlay(android.view.WindowInsets in) {
        android.view.RoundedCorner tl = in.getRoundedCorner(android.view.RoundedCorner.POSITION_TOP_LEFT), tr = in.getRoundedCorner(android.view.RoundedCorner.POSITION_TOP_RIGHT),
                bl = in.getRoundedCorner(android.view.RoundedCorner.POSITION_BOTTOM_LEFT);
        android.view.DisplayCutout cut = in.getDisplayCutout();
        int cl = cut == null ? 0 : cut.getSafeInsetLeft(), ct = cut == null ? 0 : cut.getSafeInsetTop(), cr = cut == null ? 0 : cut.getSafeInsetRight();
        int[] a = OverlayInset.topLeft(tl == null ? 0 : tl.getRadius(), cl, ct), b = OverlayInset.topRight(tr == null ? 0 : tr.getRadius(), cr, ct);
        tagBlock.inset(a[0], a[1], 0);
        fpsBlock.inset(0, b[1], b[0]);
        margins(tag, a[0], a[1], 0);
        margins(fps, 0, b[1], b[0]);
        int[] c = OverlayInset.topLeft(bl == null ? 0 : bl.getRadius(), cl, 0);   // the log block, bottom left: sideways by the corner, up by the same as a top one down
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) overlay.getLayoutParams();
        if (lp.leftMargin != c[0] || lp.bottomMargin != c[1]) { lp.leftMargin = c[0]; lp.bottomMargin = c[1]; overlay.requestLayout(); }
    }
    private static void margins(View v, int l, int t, int r) {
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) v.getLayoutParams();
        if (lp.leftMargin == l && lp.topMargin == t && lp.rightMargin == r) return;
        lp.leftMargin = l; lp.topMargin = t; lp.rightMargin = r;
        v.requestLayout();
    }

    private boolean overlayOn() { return !act.clean() && (overlayEnv != null ? overlayEnv : Setting.OVERLAY.get(act)); }

    private boolean logOverlayVisible() {
        return !act.clean() && (!drawing || failed || TouchControls.showLog(act));
    }

    /** The overlay shows the log's tail (Show startup log, the touch controls' log switch, or a failure); otherwise, until the first frame, one "starting" line */
    private boolean fullLog() { return failed || Setting.STARTUP_LOG.get(act) || TouchControls.showLog(act); }
    public boolean drawing() { return drawing; }
    public boolean failed() { return failed; }

    void message(String text) { overlay.setText(text); }
    void showLog() { overlay.setVisibility(View.VISIBLE); }

    /** The game's name for the "starting" line */
    private String bootName = "";
    public void bootName(String name) { bootName = name; }

    public void clean(boolean hidden) {
        if (fps != null) fps.setVisibility(hidden || !overlayOn() ? View.GONE : View.VISIBLE);
        if (tag != null) tag.setVisibility(hidden || !overlayOn() || !Prefs.overlayItem(act, "tag") ? View.GONE : View.VISIBLE);
        if (overlay != null) overlay.setVisibility(logOverlayVisible() ? View.VISIBLE : View.GONE);
    }

    /**
     * The skipped-work notice (SkipNotice): every 5 s from 30 s after the start, ask the host whether the replay skipped a large share of the game's draws for causes of the
     * GPU driver or for shaders missing from the pack (Native.skipStatus, DM_VK_SKIP_WARN); the host says so once, after the first loading seconds, and the notice shows once per run: small, at the bottom,
     * a tap dismisses it, it fades after 20 s. Stops after showing, or when this host cannot say (no such entry point: an empty answer every time is still polled, cheaply)
     */
    private static boolean skipShown;
    /** The last DM_VK_DRIVER= line of the run's environment (null: none, the system driver): which driver runs, for the notice's log line */
    private static String runDriverLine;
    private final Runnable skipRun = this::skipTick;
    private void skipTick() {
        if (skipShown || act.rootView() == null) return;
        if (!act.stopped() && !act.paused()) {
            int pct = SkipNotice.percent(Native.skipStatus());
            if (pct > 0) { skipShown = true; skipShow(pct); return; }
        }
        ui.postDelayed(skipRun, 5000);
    }
    public void skipStart() {
        ui.removeCallbacks(skipRun);
        if (!skipShown) ui.postDelayed(skipRun, 30000);
    }

    /**
     * The compiling-shaders screen (PrepareScreen): the host holds the game at its first submission while it makes the pipelines of earlier runs and of the game's profile
     * (vka_pso.c, DM_VK_PREPARE), and answers Native.prepareStatus() while that hold runs past a second. Polled every 300 ms over the run's first 3 minutes until it shows,
     * then until the hold ends (this fork's hold has no time limit by default); it covers the picture (the game draws nothing meanwhile), a ring and the count, the time left,
     * and Skip, which ends the hold; while builds run, a first Skip lets them finish and turns the button into Start now, which ends it at once. One count over the
     * hold's steps (recorded, compute pipelines) with its total fixed from the start; the step is a small line under it. Once per run
     */
    private static boolean prepareDone;
    private FrameLayout prepareView;
    private ProgressRing prepareRing;
    private TextView prepareCount, prepareStep, prepareLeft, prepareSkip;
    private static long prepareT0;   // (the run's: a recreated screen keeps counting from the start)
    private final Runnable prepareRun = this::prepareTick;
    private void prepareTick() {
        if (prepareDone || act.rootView() == null) return;
        int[] st = PrepareScreen.parse(Native.prepareStatus());
        if (st != null) {
            if (prepareView == null) prepareShow();
            prepareRing.set(PrepareScreen.fraction(st));
            prepareCount.setText(PrepareScreen.percent(st));
            prepareStep.setText(PrepareScreen.step(st));
            prepareLeft.setText(PrepareScreen.left(st));
            prepareSkip.setText(PrepareScreen.skip(st));
        } else if (prepareView != null) { prepareGone(); return; }
        else if (android.os.SystemClock.elapsedRealtime() - prepareT0 > 180000) { prepareDone = true; return; }   // no hold came: nothing to make, or a host without it
        ui.postDelayed(prepareRun, 300);
    }
    public void prepareStart() {
        ui.removeCallbacks(prepareRun);
        if (prepareDone) return;
        if (prepareT0 == 0) prepareT0 = android.os.SystemClock.elapsedRealtime();
        ui.post(prepareRun);
    }
    private void prepareGone() {
        prepareDone = true;
        ui.removeCallbacks(prepareRun);
        FrameLayout v = prepareView; prepareView = null;
        if (v != null) v.animate().alpha(0).setDuration(400).withEndAction(() -> act.rootView().removeView(v)).start();
    }
    private static LinearLayout.LayoutParams prepareLp(int top) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = top; lp.gravity = Gravity.CENTER_HORIZONTAL;   // (the column's own gravity left a child at the left edge of the widest line)
        return lp;
    }
    private TextView prepareText(CharSequence s, int color, float size) {
        TextView t = new TextView(act);
        t.setText(s); t.setTextColor(color); t.setTextSize(size); t.setGravity(Gravity.CENTER);
        return t;
    }
    private void prepareShow() {
        Native.note("compiling shaders: the screen shown (" + Native.prepareStatus() + ")");
        float dp = act.getResources().getDisplayMetrics().density;
        FrameLayout scrim = new FrameLayout(act);
        scrim.setBackgroundColor(0xF0101010);
        scrim.setClickable(true);   // it takes the touches the game would get (the game is held anyway)
        LinearLayout col = new LinearLayout(act);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER_HORIZONTAL);
        TextView title = prepareText(PrepareScreen.title(), Color.WHITE, 22);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        col.addView(title, prepareLp(0));
        prepareRing = new ProgressRing(act, Ui.col(act, R.color.bn_banana), true);
        int rs = Math.round(112 * dp);
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(rs, rs);
        rlp.topMargin = Math.round(20 * dp); rlp.bottomMargin = Math.round(16 * dp); rlp.gravity = Gravity.CENTER_HORIZONTAL;
        col.addView(prepareRing, rlp);
        prepareCount = prepareText("", Color.WHITE, 15);
        col.addView(prepareCount, prepareLp(0));
        prepareStep = prepareText("", 0x99FFFFFF, 12);
        col.addView(prepareStep, prepareLp(0));
        prepareLeft = prepareText("", 0xB3FFFFFF, 13);
        col.addView(prepareLeft, prepareLp(0));
        TextView note = prepareText(PrepareScreen.note(), 0x99FFFFFF, 12);
        note.setMaxWidth(Math.round(420 * dp));
        col.addView(note, prepareLp(Math.round(18 * dp)));
        TextView skip = prepareSkip = prepareText(PrepareScreen.skip(null), Color.WHITE, 14);
        int p = Math.round(10 * dp);
        skip.setPadding(3 * p, p, 3 * p, p);
        android.graphics.drawable.GradientDrawable sb = new android.graphics.drawable.GradientDrawable();
        sb.setColor(0x22FFFFFF);
        sb.setStroke(Math.round(dp), 0x66FFFFFF);
        sb.setCornerRadius(20 * dp);
        skip.setBackground(sb);
        skip.setOnClickListener(v -> {
            int[] was = PrepareScreen.parse(Native.prepareStatus());
            Native.note("compiling shaders: " + (was != null && was[4] > 0 ? "Start now" : "skipped") + " by the player");
            Native.prepareSkip();
            int[] st = PrepareScreen.parse(Native.prepareStatus());
            if (st == null || st[4] == 0) prepareGone();   // (else the builds already running finish first; the next tick shows Start now)
        });
        col.addView(skip, prepareLp(Math.round(24 * dp)));
        TextView skipNote = prepareText(PrepareScreen.skipNote(), 0x80FFFFFF, 11);
        col.addView(skipNote, prepareLp(Math.round(6 * dp)));
        android.widget.ScrollView scroll = new android.widget.ScrollView(act);
        scroll.addView(col);
        scrim.addView(scroll, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        scrim.setAlpha(0f);
        PanelSkin skin = PanelSkin.of(act);
        if (skin != null) skin.waiting(scrim, col, title, skip);
        act.rootView().addView(scrim, act.panelView() != null ? act.rootView().indexOfChild(act.panelView()) : act.rootView().getChildCount(), new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        scrim.animate().alpha(1f).setDuration(250).start();
        prepareView = scrim;
    }
    /**
     * The shader layer (LayerWatch) builds shaders missing from the prepared library and reports the active batch beside the GPU readings
     * while requests are pending (Prefs.layerLabel: Off, the count alone, or the full words). One watcher; a recreated screen starts it again
     */
    private LayerWatch layer;
    private String layerMessage;
    private int shaderBatchStart = -1;
    // The run's own values, static like runCtl (a screen that attaches to the running game has them): the layer's folder (LayerDir: the pack's shaders/layer, told to the host as DM_VK_LAYER_DIR;
    // else DM_TEMP/shader_layer), whether the host started with the layer (Setting.SHADERS_WHILE_PLAYING at the start: the host reads DM_VK_LAYER once, so a later change of the switch is for the next start),
    // and whether the game started with a shader library
    static java.io.File layerRoot;
    private static boolean runLayer, runLibrary;
    /** The library the game plays when a sample kept it (ShaderLibs.kept): the layer verifies what is played against it (LayerWatch.keep), null otherwise */
    private static java.io.File runKept;
    /** The game file and version a first start with no shader library seeds the layer from (the starter set, shader_first.tsv): null when nothing is to be seeded */
    private static String seedDump, seedVersion;

    static void driver(String line) { runDriverLine = line; }
    static void override(boolean on) { overlayEnv = on; }

    static void layer(File root, boolean enabled, boolean library, File kept) {
        layerRoot = root;
        runLayer = enabled;
        runLibrary = library;
        runKept = kept;
    }

    static void seed(boolean nxOnly, File game, Pack pack) {
        seedDump = !nxOnly && runLayer && !runLibrary ? game.getPath() : null;
        seedVersion = pack.version;
    }

    public void layerStart() {
        if (layer != null) { layer.stop(); layer = null; }
        if (!runLayer) return;   // Shaders while playing was off at the start (Game settings): the host has DM_VK_LAYER=0, nothing is requested; the in-game panel's switch is for the next start
        layer = new LayerWatch(act, act.titleId(), layerRoot, this::layerShow);
        layer.profile(GameEnv.runProfileKey);
        layer.keep(runKept, act.titleId());
        layer.start();
        if (seedDump != null) layer.seed(seedDump, seedVersion);   // a first start with no library: the starter set is built while the title loads
    }
    private void layerShow(String text) {
        layerMessage = text;
        if (layer == null || layer.pending() == 0) { shaderBatchStart = -1; return; }
        if (shaderBatchStart < 0) shaderBatchStart = layer.built();
        if (text == null || layer.pausedReason() != null) return;
        int done = Math.max(0, layer.built() - shaderBatchStart);
        String fraction = java.text.NumberFormat.getPercentInstance().format((double)done / (done + (long)layer.pending()));
        layerMessage = Prefs.layerLabel(act) == LayerLabel.LABEL_FULL ? text + " · " + fraction : Tx.s(R.string.compiling_shaders, fraction);
    }
    private void skipShow(int pct) {
        String drv = SkipNotice.driverName(runDriverLine, dir -> { for (GpuDriver.Info i : GpuDriver.installed(act)) if (i.dir.getPath().equals(dir)) return i.label(); return null; });   // the run's driver, not the settings' pick
        String st = Native.skipStatus();
        Native.note("skipped work: notice shown (" + pct + " % of draws; causes: " + SkipNotice.causes(st) + "; driver: " + drv + ")");
        if (!Reports.enabled() || !SkipNotice.reportable(st)) { notice(SkipNotice.textFor(st)); return; }
        android.content.SharedPreferences seen = Prefs.of(act);
        String key = "skip_reported_" + act.titleId();
        if (seen.getInt(key, 0) == BuildConfig.VERSION_CODE) return;   // told once for this game and version: the panel's Report a problem stays
        seen.edit().putInt(key, BuildConfig.VERSION_CODE).apply();
        notice(SkipNotice.textFor(st), act::reportGame);
    }

    /** A small text over the game for 20 seconds, or until it is tapped */
    public void notice(String text) { notice(text, null); }

    /** report: opens the report's review from a button under the text (nothing is sent before the player says so there), null for none. Touch only: the pad stays the game's */
    private void notice(String text, Runnable report) {
        TextView h = new TextView(act);
        h.setText(text);
        h.setTextColor(Color.WHITE);
        h.setTextSize(13);
        float dp = act.getResources().getDisplayMetrics().density;
        int p = Math.round(10 * dp);
        h.setPadding(p, p, p, p);
        android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable();
        bg.setColor(0xCC000000);
        bg.setCornerRadius(10 * dp);
        h.setBackground(bg);
        PanelSkin skin = PanelSkin.of(act);
        if (skin != null) skin.hint(h);
        h.setMaxWidth(Math.round(460 * dp));
        h.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        lp.bottomMargin = Math.round(24 * dp);
        LinearLayout card = new LinearLayout(act);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setGravity(Gravity.CENTER_HORIZONTAL);
        card.addView(h);
        act.rootView().addView(card, act.panelView() != null ? act.rootView().indexOfChild(act.panelView()) : act.rootView().getChildCount(), lp);
        Runnable gone = () -> card.animate().alpha(0).setDuration(600).withEndAction(() -> act.rootView().removeView(card)).start();
        h.setOnClickListener(v -> gone.run());
        if (report != null) {
            android.widget.Button b = Ui.add(card, Ui.button(act, Tx.s(R.string.report_problem), Ui.Kind.TONAL, v -> { act.rootView().removeView(card); report.run(); }), 8);
            b.setFocusable(false);
        }
        card.postDelayed(gone, report == null ? 20000 : 40000);
    }

    /**
     * The overlay, twice a second: top right the frame rate and the other items that are on (Overlay), top left the build tag; nothing is read while it is off. Both go to
     * the host's present, which draws them into the game's images (Overlay.Block, redrawn only when the text changed), so the window over the SurfaceView stays still; the
     * views show them only while the present does not (not yet drawn, DM_VK_OVERLAY=0, a failure), the top-right one set again only when its text changed
     */
    private static final int OFFLINE_TICKS = 20;   // the preparation's record is read again every 10 s
    private int offlineTicks;
    public void fpsTick() {
        act.refreshThorWindow();
        act.updatePlayTime();
        if (act.stopped() || act.paused()) { ui.postDelayed(this::fpsTick, 2000); return; }   // nothing to show: no readings (thermal, battery, the host's counters) while suspended
        boolean on = overlayOn();
        if (on && stats.offline != null && ++offlineTicks % OFFLINE_TICKS == 0) stats.offline = stats.offline.now(act, act.titleId(), GameEnv.runProfileKey);
        CharSequence t = on ? stats.tick(layerMessage) : null, g = on && Prefs.overlayItem(act, "tag") ? tag.getText() : null;
        if (on && BuildConfig.NX_FSR4) {
            android.content.SharedPreferences prefs = Prefs.of(act);
            boolean mode = Prefs.overlayItem(prefs, "fsr4_mode"), time = BuildConfig.NX_HTP && Prefs.overlayItem(prefs, "fsr4_time");
            boolean size = Prefs.overlayItem(prefs, "fsr4_size");
            if (mode || time || size) {
                String f4 = Native.fsr4Status(mode, time, size);
                if (!f4.isEmpty()) t = t == null ? f4 : android.text.TextUtils.concat(t, "\n", f4);
            }
        }
        boolean host = tagBlock.host(g) & fpsBlock.host(t);   // both every time: a block that is off empties its corner
        fps.setVisibility(!host && t != null ? View.VISIBLE : View.GONE);
        tag.setVisibility(!host && g != null ? View.VISIBLE : View.GONE);
        if (!host && t != null) {
            String k = Overlay.key(t);
            if (!k.equals(fpsShown)) { fps.setText(t); fpsShown = k; }   // the same text again would lay the window out again for nothing
        }
        ui.postDelayed(this::fpsTick, 500);
    }

    public void stopLayer() {
        if (layer != null) { layer.stop(); layer = null; }
    }

    public void progress(String id) {
        GameWork.execute(() -> {
            ComputeProgress current = ComputeProgress.forBuild(act, id, GameEnv.runProfileKey);
            ui.post(() -> { if (!act.isDestroyed()) stats.offline = current; });
        });
    }

    public File openLog(String id) {
        log = new File(LogProvider.dir(act), id + "-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()) + ".log");
        pruneLogs(id);
        ExitWatch.log(log);
        return log;
    }

    /** The newest KEEP_LOGS logs of this game are kept (each game's logs are <title ID>-<time>.log: one game's runs never push another's out) */
    private void pruneLogs(String id) {
        File[] logs = LogProvider.dir(act).listFiles((d, n) -> n.startsWith(id + "-") && n.endsWith(".log"));
        if (logs == null || logs.length < KEEP_LOGS) return;
        Arrays.sort(logs, Comparator.comparingLong(File::lastModified));
        for (int i = 0; i <= logs.length - KEEP_LOGS; i++) { logs[i].delete(); ExitWatch.digestOf(logs[i]).delete(); }   // and its digest (the notice's), if any
    }

    public void starting(String name) {
        overlay.setText(fullLog() ? Tx.s(R.string.game_name_starting_log, name, log) : Tx.s(R.string.game_name_starting, bootName));
        ui.postDelayed(this::tail, 500);
        ui.postDelayed(this::fpsTick, 500);
    }

    public void attach() {
        log = null;   // the run's log is the first screen's; this one shows no log
        overlay.setVisibility(View.GONE);
    }

    /** The last lines of the log over the surface, once a second: until the game's first frame, then only with the setting on (TouchControls.showLog), or after a crash */
    private boolean drawing, failed;
    private void tail() {
        if (log == null) return;
        if (act.stopped() || act.paused()) { ui.postDelayed(this::tail, 2000); return; }   // the log does not move while the game is suspended
        try (RandomAccessFile r = new RandomAccessFile(log, "r")) {
            long n = r.length(), from = Math.max(0, n - 2048);
            byte[] b = new byte[(int) (n - from)];
            r.seek(from);
            r.readFully(b);
            String text = new String(b, StandardCharsets.UTF_8);
            if (text.contains("[nvn] frame ") || text.contains("[longframe]") || text.contains("window frame rate")
                    || Native.gamePresent() > 0) drawing = true;   // the host logs these once frames are presented; a game that draws with Vulkan or OpenGL itself has none of them
            if (text.contains("CRASH sig=") || text.contains("FATAL")) failed = true;
            overlay.setVisibility(logOverlayVisible() ? View.VISIBLE : View.GONE);
            String[] lines = text.split("\n");
            StringBuilder s = new StringBuilder();
            for (int i = Math.max(from > 0 ? 1 : 0, lines.length - 8); i < lines.length; i++) s.append(lines[i]).append('\n');
            overlay.setText(fullLog() ? s.toString().trim() : Tx.s(R.string.game_name_starting, bootName));
        } catch (IOException ignored) { /* next time */ }
        ui.postDelayed(this::tail, 1000);
    }

    /**
     * The in-game panel's Shaders section (SidePanel › General), only for a game the layer covers: the switch's value and the status line, which is the label's own state
     * (LayerWatch) in words (LayerStatus.panelLine). The switch is Setting.SHADERS_WHILE_PLAYING, which the host reads at its start only
     */
    public boolean layerShown() { return ShaderLibs.layerCovers(act.titleId(), null); }
    public String layerLine() {
        if (stats.offline != null) stats.offline = stats.offline.now(act, act.titleId(), GameEnv.runProfileKey);
        long[] cache = Native.computeCacheReport();
        frameFailure = cache != null && cache[5] > 0;
        String shaders = layer == null || !runLayer ? LayerStatus.panelLine(false, runLibrary, 0, 0, null, false, 0, false)
                : LayerStatus.panelLine(true, runLibrary, layer.built(), layer.pending(), layer.pausedReason(), layer.gaveUp(),
                        layer.failed(), !frameFailure && stats.offline != null && stats.offline.allBuilt());
        String warm = stats.pipelineDetails();
        if (warm != null) shaders += "\n" + warm;
        if (stats.offline != null) {
            shaders += "\n" + stats.offline.detail();
            if (stats.offline.done < stats.offline.total) shaders += "\n" + Tx.s(R.string.prepare_gpu_wait_game);
        }
        if (cache != null && (cache[0] + cache[1] + cache[2] + cache[5]) > 0) {
            java.text.NumberFormat integer = java.text.NumberFormat.getIntegerInstance();
            shaders += "\n" + Tx.s(R.string.compute_cache_report, integer.format(cache[0]), integer.format(cache[1]),
                    integer.format(cache[2]), integer.format(cache[3]), integer.format(Math.round(cache[4] / 1e6)), integer.format(cache[5]));
        }
        return shaders;
    }

    private boolean frameFailure;
    public boolean layerIssue() {
        return frameFailure || runLayer && layer != null && layer.failed() > 0 || stats.offline != null && stats.offline.skipped > 0;
    }

    /** The first failed built.tsv row and the driver of this run, from the same scan. No log reads during play. */
    public String layerDetails() {
        String key = runLayer && layer != null ? layer.firstFailure() : null;
        return act.titleId() + "\n" + (runDriverLine == null ? Tx.s(R.string.common_system) : runDriverLine)
                + (key == null ? "" : "\nbuilt.tsv\n" + key + "\tfail\t" + BuildConfig.NX_DMSH_VK_CHAIN);
    }
}
