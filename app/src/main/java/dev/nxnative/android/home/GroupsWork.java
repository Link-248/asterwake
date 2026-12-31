package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.Look;
import dev.nxnative.android.ui.Skin;
import dev.nxnative.android.ui.Slab;
import dev.nxnative.android.ui.Slant;
import dev.nxnative.android.updates.ReportUi;
import dev.nxnative.android.updates.Reports;

import android.view.Gravity;
import android.annotation.SuppressLint;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.view.KeyEvent;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.util.List;

/** A game that is getting ready, in the Groups look: its picture fills with colour as far as the work is, with what that means for the player beside it.
 *  Once the work is done it says so and offers Play. The numbers, the words and Pause / Resume / Retry are the job's own (Ondevice). */
@SuppressLint("ViewConstructor")
final class GroupsWork extends GroupsPage {
    private static final float ART = 420, INFO = 432, PHONE_ART = 420;   // in design units

    private final Game g;
    private final Job shown;
    private final boolean ready;   // it can be played meanwhile: the work is an update
    private final Runnable options;
    private Steps steps;
    private TextView percent, state, once, leave;
    private View charging, report;
    private boolean done, left, focused, offered;

    /** @param options shows the game's page instead; also once the job is gone (forgotten, or its files were deleted) */
    GroupsWork(MainActivity a, Game g, boolean ready, Runnable options, Runnable back) {
        this(a, g, ready, options, back, Ondevice.shows(g) ? Ondevice.currentJob() : null);
    }

    private GroupsWork(MainActivity a, Game g, boolean ready, Runnable options, Runnable back, Job shown) {
        super(a, List.of(), 0, null, g.name, () -> line(g, ready, shown), back);
        this.g = g;
        this.shown = shown;
        this.ready = ready;
        this.options = options;
        act(this::mainWords, "X", KeyEvent.KEYCODE_BUTTON_X, v -> { if (done || ready) a.launch(g.listed(a)); else press(); });
        act(() -> ready && !done ? jobWords() : null, "Y", KeyEvent.KEYCODE_BUTTON_Y, v -> press());
        act(() -> done ? null : Tx.s(Ondevice.tileState() == Ondevice.TILE_FAILED ? R.string.common_details : R.string.home_more), "", KeyEvent.KEYCODE_UNKNOWN, v -> { if (Ondevice.current(shown)) Ondevice.sheet(a); });
        if (!ready) act(() -> Tx.s(R.string.groups_options), "", KeyEvent.KEYCODE_UNKNOWN, v -> options.run());
    }

    /** How far the job is, for a button that leads here */
    static String brief(boolean ready) {
        String part = Tx.percent(Ondevice.progress());
        if (Ondevice.tileState() == Ondevice.TILE_FAILED) return Tx.s(R.string.prepare_could_not_prepare);
        if (part.isEmpty()) return Ondevice.paused() ? Tx.s(R.string.prepare_paused) : Ondevice.progressLine();
        return Tx.s(Ondevice.paused() || Ondevice.tileState() == Ondevice.TILE_PAUSED ? R.string.groups_paused : ready ? R.string.groups_updating : R.string.groups_getting_ready, part);
    }

    private static String line(Game g, boolean ready, Job shown) {
        if (ready && !GroupsHome.asks(g)) return Tx.s(R.string.state_play);
        if (!Ondevice.current(shown)) return Ondevice.finished(shown) ? Tx.s(R.string.groups_ready_to_play) : "";
        if (Ondevice.tileState() == Ondevice.TILE_DONE) return Tx.s(R.string.groups_ready_to_play);
        return Ondevice.progressLine();
    }

    private String mainWords() { return done || ready ? Tx.s(R.string.common_play) : jobWords(); }

    private String onceWords() { return Tx.s(ready && !GroupsHome.asks(g) ? R.string.groups_work_play : R.string.groups_work_once); }

    private String jobWords() {
        TextView go = Ondevice.goButton(shown);
        return go == null ? null : go.getText().toString();
    }

    private void press() {
        TextView go = Ondevice.goButton(shown);
        if (go != null) go.performClick();
    }

    @Override void body() {
        float left = edge.left / s.unit, end = edge.right / s.unit, top = edge.top / s.unit, low = edge.bottom / s.unit;
        art = s.wide ? new Slant(s, -70, -8, 40, -8, 24, 11, 0) : new Slant(s, -20, -40, -20, 30, 26, 0, 3.3f);
        art.head(s.wide ? 0 : top);
        art.show(cover, false);
        float artHigh = Math.min(PHONE_ART, high * .46f);
        if (s.wide) s.put(this, art, 0, 0, ART + left, high); else s.put(this, art, 0, 0, across, artHigh + top);
        TextView title = s.words(name(), s.wide ? 20 : 22, Slab.HEAVY, 1);
        title.setAccessibilityHeading(true);
        percent = s.words("", s.wide ? 64 : 76, Slab.HEAVY, 1);
        percent.setEllipsize(null);
        s.shrink(percent);
        state = lines(s.words("", s.wide ? 18 : 20, Slab.BOLD, 3));
        pane.removeAllViews();
        pane.setPadding(0, 0, 0, 0);
        pane.addView(title);
        pane.addView(percent, under(0));
        steps = new Steps();
        LinearLayout.LayoutParams sl = under(4);
        sl.height = s.px(9);
        pane.addView(steps, sl);
        pane.addView(state, under(10));
        if (Reports.enabled()) {
            Slab.Btn b = new Slab.Btn(s, Tx.s(R.string.report_problem), Skin.Kind.PLAIN, 15, 12, v -> {
                if (Ondevice.current(shown)) ReportUi.of(a).prepare(Ondevice.currentJob());
            });
            b.setMinHeight(s.px(44));
            b.setMaxLines(2);
            b.setEllipsize(null);
            s.shrink(b);
            report = b;
            report.setVisibility(GONE);
            pane.addView(report, under(8));
        }
        pane.addView(once = lines(s.words(onceWords(), 15, Slab.SEMI, 9)), under(6));
        pane.addView(leave = lines(s.words(Tx.s(R.string.groups_work_leave), 15, Slab.SEMI, 9)), under(4));
        charging = charging(s);
        LinearLayout.LayoutParams cl = under(8);
        cl.height = s.px(46 * s.text);
        cl.setMarginStart(-s.px(5));
        pane.addView(charging, cl);
        offered = false;
        float x = s.wide ? left + INFO : 16, wide = across - x - 16 - (s.wide ? end : 0), rowHigh = 48 * Math.max(1, s.text * .9f), foot = low + 14 + rowHigh;
        float from = s.wide ? top + 10 : artHigh + top + 4;
        s.put(this, scroll, x, from, wide, high - foot - 8 - from);
        LinearLayout row = new LinearLayout(a);
        row.setBaselineAligned(false);   // a label that shrank must not push its button down
        row.setClipChildren(false);
        for (int i = 0; i < actCount(); i++) {
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, s.px(rowHigh), i == (ready ? 1 : 0) ? 1.6f : 1);
            if (i > 0) lp.setMarginStart(s.px(8));
            row.addView(button(i, 5), lp);
        }
        s.put(this, row, x, high - foot, wide, rowHigh);
    }

    private static TextView lines(TextView t) {
        t.setEllipsize(null);
        t.setMaxLines(Integer.MAX_VALUE);
        return t;
    }

    @Override void tick() {
        if (!done) done = Ondevice.current(shown) ? Ondevice.tileState() == Ondevice.TILE_DONE : Ondevice.finished(shown);
        if (!done && !Ondevice.current(shown)) {
            if (!left) { left = true; post(options); }
            return;
        }
        super.tick();
        float part = Math.max(0, done ? 1 : Ondevice.progress());
        percent.setVisibility(done || Ondevice.progress() >= 0 ? VISIBLE : GONE);
        say(percent, Tx.percent(part));
        percent.setTextColor(Look.hi());
        say(state, words());
        int now = Ondevice.tileState();
        say(once, onceWords());
        boolean stopped = Ondevice.paused() || now == Ondevice.TILE_PAUSED || now == Ondevice.TILE_FAILED;
        once.setVisibility(done || stopped ? GONE : VISIBLE);
        if (report != null) report.setVisibility(!done && now == Ondevice.TILE_FAILED ? VISIBLE : GONE);
        charging.setVisibility(done ? GONE : VISIBLE);
        leave.setVisibility(done || stopped || now == Ondevice.TILE_QUEUED ? GONE : VISIBLE);
        if (done && !offered) {
            offered = true;
            GroupsNx.offer(a, pane, g.listed(a));
        }
        steps.set(part);
        art.done(done ? -1 : part);
        if (!focused && !isInTouchMode()) post(() -> focused = focused || focusMain());
    }

    /** What the job is doing, without the part that stands above in large */
    private String words() {
        if (done) return Tx.s(R.string.groups_ready_to_play);
        String said = Ondevice.workText();
        return said.isEmpty() ? Tx.s(R.string.groups_ready) : said;
    }

    /** The way to 100 %, in the four parts the work has */
    private final class Steps extends View {
        private static final float[] ENDS = {0, .1f, .3f, .92f, 1}, WIDE = {.8f, 1.4f, 3, 1};
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private float part = -1;

        Steps() { super(a); setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO); }

        void set(float to) { if (to != part) { part = to; invalidate(); } }

        @Override protected void onDraw(Canvas k) {
            float gap = s.px(5), h = getHeight(), r = s.px(4), x = s.px(1), one = (getWidth() - 3 * gap - 2 * x) / 6.2f;
            if (s.rtl) k.scale(-1, 1, getWidth() / 2f, 0);
            k.translate(0, h / 2);
            k.skew(-Skin.LEAN, 0);
            for (int i = 0; i < WIDE.length; i++) {
                float w = WIDE[i] * one, full = Math.max(0, Math.min(1, (part - ENDS[i]) / (ENDS[i + 1] - ENDS[i])));
                paint.setColor(Look.chip());
                k.drawRoundRect(x, -h / 2, x + w, h / 2, r, r, paint);
                paint.setColor(Look.hi());
                if (full > 0) k.drawRoundRect(x, -h / 2, x + Math.max(2 * r, w * full), h / 2, r, r, paint);
                x += w + gap;
            }
        }
    }

    /** The switch that keeps preparing for the times the device is plugged in, as a row */
    static View charging(Slab s) {
        Slab.Btn b = new Slab.Btn(s, Tx.s(R.string.groups_charging), Skin.Kind.ROW, 15, 16, v -> {
            Setting.ONLY_CHARGING.set(s.c, !Setting.ONLY_CHARGING.get(s.c));
            ((Slab.Btn) v).told();
        }).toggle(() -> Setting.ONLY_CHARGING.get(s.c));
        b.setGravity(Gravity.CENTER_VERTICAL | Gravity.START);
        b.setEllipsize(null);
        b.setMaxLines(2);
        s.shrink(b);
        return b;
    }
}
