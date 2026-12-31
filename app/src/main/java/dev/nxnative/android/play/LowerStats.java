package dev.nxnative.android.play;

import dev.nxnative.android.R;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.Ui;

import android.content.Context;
import android.content.res.Configuration;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.text.SpannableString;
import android.text.Spanned;
import android.text.TextUtils;
import android.text.style.RelativeSizeSpan;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.text.NumberFormat;
import java.text.DecimalFormatSymbols;
import java.util.Locale;

/** The Thor's game stats page. Only the graph and changed readings need a new display list each second. */
final class LowerStats extends LinearLayout {
    private final float scale;
    private final String unknown;
    private final NumberFormat decimal;
    private final char separator;
    private final TextView driver, generation, fps, presented, frame, gpu, cpu, cap, soc, battery, message;
    private final FrameGraph graph;
    private final LinearLayout performance, top, game, history, timings, device;
    private final View rule, beforeFrame, beforeGpu;
    boolean showCpu, showCap, showSoc, showCharge, showTemp;
    private String chargeText, tempText;

    LowerStats(Context c, String name) {
        super(c);
        Configuration config = getResources().getConfiguration();
        // Fit the same two cards at different display densities, with room for the navigation handle.
        scale = Math.min(config.screenWidthDp / 500f, config.screenHeightDp / 435f);
        Locale locale = config.getLocales().get(0);
        decimal = NumberFormat.getNumberInstance(locale);
        decimal.setGroupingUsed(false);
        decimal.setMinimumFractionDigits(1);
        decimal.setMaximumFractionDigits(1);
        separator = DecimalFormatSymbols.getInstance(locale).getDecimalSeparator();
        unknown = c.getString(R.string.lower_screen_unknown);

        setOrientation(VERTICAL);
        setBackgroundColor(Ui.col(c, R.color.bn_bg));
        setPadding(px(18), px(16), px(18), px(20));
        LinearLayout header = Ui.row(c);
        addView(header, new LayoutParams(LayoutParams.MATCH_PARENT, px(62)));
        ImageView drone = new ImageView(c);
        drone.setImageDrawable(Ui.pixelArt(c, R.drawable.aster_drone_open));
        header.addView(drone, px(58), px(46));
        LinearLayout title = column(header, 1);
        title.setPaddingRelative(px(10), 0, px(10), 0);
        fit(line(title, name, 22, 28, R.color.bn_text, 800), 22);
        driver = line(title, unknown, 14, 20, R.color.bn_text_2, 500);
        fit(driver, 14);
        generation = Ui.chip(c, unknown);
        generation.setPadding(px(6), 0, px(6), 0);
        generation.setGravity(Gravity.CENTER);
        header.addView(generation, px(84), px(32));
        fit(generation, 14);

        performance = card(0, 1);
        top = Ui.row(c);
        performance.addView(top, new LayoutParams(LayoutParams.MATCH_PARENT, 0, 1));
        game = column(top, 1);
        label(game, R.string.lower_screen_game_fps);
        fps = line(game, unknown, 63, 72, R.color.bn_accent, 800);
        fps.setLetterSpacing(-0.04f);
        fit(fps, 63);

        history = column(top, 2);
        LinearLayout caption = Ui.row(c);
        history.addView(caption, Ui.fill());
        TextView time = label(caption, R.string.lower_screen_frame);
        time.setTextColor(Ui.col(c, R.color.bn_text));
        label(caption, R.string.lower_screen_history).setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
        graph = new FrameGraph(c, px(12));
        graph.setVisibility(GONE);
        history.addView(graph, new LayoutParams(LayoutParams.MATCH_PARENT, px(72)));
        message = line(history, "", 15, 72, R.color.bn_text_2, 500);
        message.setGravity(Gravity.CENTER);
        fit(message, 15);

        rule = divider();
        LayoutParams border = new LayoutParams(LayoutParams.MATCH_PARENT, Math.max(1, px(1)));
        border.setMargins(0, px(12), 0, px(12));
        performance.addView(rule, border);
        timings = Ui.row(c);
        performance.addView(timings, Ui.fill());
        presented = metric(timings, R.string.lower_screen_presented, 1, 25);
        timings.addView(beforeFrame = divider(), Math.max(1, px(1)), px(46));
        frame = metric(timings, R.string.lower_screen_frame, 1, 25);
        timings.addView(beforeGpu = divider(), Math.max(1, px(1)), px(46));
        gpu = metric(timings, R.string.lower_screen_gpu, 1, 25);

        device = card(92, 0);
        device.setOrientation(HORIZONTAL);
        device.setGravity(Gravity.CENTER_VERTICAL);
        cpu = metric(device, R.string.lower_screen_cpu, 1, 22);
        cap = metric(device, R.string.lower_screen_cap, 1, 22);
        soc = metric(device, R.string.lower_screen_soc, 0.85f, 22);
        battery = metric(device, R.string.ready_battery, 1.4f, 22);
        performance.setGravity(Gravity.CENTER_VERTICAL);
        applyItems();
    }

    private static void visible(View view, boolean show) { view.setVisibility(show ? VISIBLE : GONE); }

    /** Hide a metric's label and value together so the remaining columns share the row. */
    private static void showMetric(TextView value, boolean show) { visible((View) value.getParent(), show); }

    void applyItems() {
        android.content.SharedPreferences p = Prefs.of(getContext());
        visible(driver, Prefs.overlayItem(p, "lower_driver"));
        visible(generation, Prefs.overlayItem(p, "lower_fg"));
        boolean showGame = Prefs.overlayItem(p, "lower_game_fps"), showGraph = Prefs.overlayItem(p, "lower_graph");
        visible(game, showGame);
        visible(history, showGraph);
        history.setPaddingRelative(showGame ? px(10) : 0, 0, 0, 0);
        boolean showPresented = Prefs.overlayItem(p, "lower_presented"), showFrame = Prefs.overlayItem(p, "lower_frame");
        boolean showGpu = Prefs.overlayItem(p, "lower_gpu");
        showMetric(presented, showPresented);
        showMetric(frame, showFrame);
        showMetric(gpu, showGpu);
        visible(beforeFrame, showPresented && showFrame);
        visible(beforeGpu, (showPresented || showFrame) && showGpu);
        boolean hasTop = showGame || showGraph, hasTimes = showPresented || showFrame || showGpu;
        visible(top, hasTop);
        visible(timings, hasTimes);
        visible(rule, hasTop && hasTimes);
        visible(performance, hasTop || hasTimes);

        showCpu = Prefs.overlayItem(p, "lower_cpu");
        showCap = Prefs.overlayItem(p, "lower_cap");
        showSoc = Prefs.overlayItem(p, "lower_soc");
        showCharge = Prefs.overlayItem(p, "lower_charge");
        showTemp = Prefs.overlayItem(p, "lower_temp");
        showMetric(cpu, showCpu);
        showMetric(cap, showCap);
        showMetric(soc, showSoc);
        showMetric(battery, showCharge || showTemp);
        if (!showCharge && !showTemp) chargeText = tempText = null;
        updateBattery();
        visible(device, showCpu || showCap || showSoc || showCharge || showTemp);
    }

    boolean needsDevice() {
        return device.getVisibility() == VISIBLE;
    }

    private int px(float units) { return Ui.dp(getContext(), units * scale); }

    private LinearLayout card(int height, float weight) {
        LinearLayout card = Ui.card(getContext());
        card.setPadding(px(18), px(16), px(18), px(16));
        LayoutParams params = new LayoutParams(LayoutParams.MATCH_PARENT, px(height), weight);
        params.topMargin = px(14);
        addView(card, params);
        return card;
    }

    private View divider() {
        View rule = new View(getContext());
        rule.setBackgroundColor(Ui.col(getContext(), R.color.bn_card_stroke));
        return rule;
    }

    private LinearLayout column(LinearLayout row, float weight) {
        LinearLayout col = new LinearLayout(getContext());
        col.setOrientation(VERTICAL);
        row.addView(col, new LayoutParams(0, LayoutParams.WRAP_CONTENT, weight));
        return col;
    }

    private TextView line(LinearLayout parent, CharSequence text, int size, int height, int color, int weight) {
        TextView v = Ui.text(getContext(), text, size * scale, color, weight);
        v.setIncludeFontPadding(false);
        v.setMaxLines(1);
        v.setGravity(Gravity.CENTER_VERTICAL | Gravity.START);
        v.setEllipsize(TextUtils.TruncateAt.END);
        parent.addView(v, parent.getOrientation() == VERTICAL ? new LayoutParams(LayoutParams.MATCH_PARENT, px(height))
                : new LayoutParams(0, px(height), 1));
        return v;
    }

    private void fit(TextView v, int size) {
        v.setAutoSizeTextTypeUniformWithConfiguration(px(10), px(size), Math.max(1, px(1)), TypedValue.COMPLEX_UNIT_PX);
    }

    private TextView label(LinearLayout parent, int res) {
        TextView label = line(parent, getContext().getText(res), 14, 21, R.color.bn_text_2, 500);
        fit(label, 14);
        return label;
    }

    private TextView metric(LinearLayout row, int res, float weight, int size) {
        LinearLayout cell = column(row, weight);
        cell.setPadding(px(4), 0, px(4), 0);
        label(cell, res).setGravity(Gravity.CENTER);
        TextView value = line(cell, unknown, size, 32, R.color.bn_text, 700);
        value.setGravity(Gravity.CENTER);
        fit(value, size);
        return value;
    }

    private static void set(TextView text, String value) {
        if (!TextUtils.equals(text.getText(), value)) text.setText(value);
    }

    /** Keep units smaller than the first number. A percent sign can precede the digits. */
    private void reading(TextView text, String value) {
        if (TextUtils.equals(text.getText(), value)) return;
        int start = 0;
        while (start < value.length() && !Character.isDigit(value.charAt(start))) start++;
        if (start == value.length()) {
            text.setText(value);
            return;
        }
        int end = start;
        while (end < value.length() && (Character.isDigit(value.charAt(end)) || value.charAt(end) == separator)) end++;
        SpannableString styled = new SpannableString(value);
        if (start > 0) styled.setSpan(new RelativeSizeSpan(0.65f), 0, start, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        if (end < value.length()) styled.setSpan(new RelativeSizeSpan(0.65f), end, value.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        text.setText(styled);
    }

    void unavailable(int reason) {
        chargeText = tempText = null;
        message.setText(reason);
        message.setVisibility(VISIBLE);
        graph.setVisibility(GONE);
        for (TextView v : new TextView[] {fps, presented, frame, gpu, cpu, cap, soc, battery, generation}) set(v, unknown);
        soc.setTextColor(Ui.col(getContext(), R.color.bn_text));
    }

    void frames(long now, float[] rate, String driverName) {
        Context c = getContext();
        if (!TextUtils.isEmpty(driverName) && !TextUtils.equals(driver.getText(), driverName)) {
            driver.setText(driverName);
            driver.setContentDescription(c.getString(R.string.lower_screen_driver, driverName));
        }
        int state = (int) rate[3];
        set(generation, c.getString(state == 1 ? R.string.lower_screen_fg_on : state == 2 ? R.string.lower_screen_fg_idle
                : state == 0 ? R.string.lower_screen_fg_off : R.string.lower_screen_fg_unavailable));
        String gameRate = decimal.format(rate[0]);
        set(fps, gameRate);
        reading(presented, c.getString(R.string.lower_screen_fps, rate[0] == rate[1] ? gameRate : decimal.format(rate[1])));
        reading(frame, c.getString(R.string.lower_screen_ms, rate[2]));
        reading(gpu, rate[5] >= 0 ? c.getString(R.string.lower_screen_ms, rate[5]) : unknown);
        message.setVisibility(GONE);
        graph.setVisibility(VISIBLE);
        if (history.getVisibility() == VISIBLE) graph.add(now, rate[2]);
    }

    void device(int temp, String load, String limit, String charge, String temperature, boolean warning) {
        reading(cpu, load == null ? unknown : load);
        reading(cap, limit == null ? unknown : limit);
        reading(soc, temp == Integer.MIN_VALUE ? unknown : getContext().getString(R.string.lower_screen_celsius, temp));
        soc.setTextColor(Ui.col(getContext(), warning ? R.color.bn_danger : R.color.bn_text));
        chargeText = charge;
        tempText = temperature;
        updateBattery();
    }

    private void updateBattery() {
        String level = showCharge ? chargeText : null, temp = showTemp ? tempText : null;
        if (level != null && temp != null) reading(battery, level + " " + temp);
        else reading(battery, level != null ? level : temp != null ? temp : unknown);
    }

    /** One bar per reading, positioned by elapsed time so pauses leave gaps. No drawing loop. */
    private static final class FrameGraph extends View {
        private static final int SECONDS = 60;
        private static final float GUIDE_MS = 1000f / 30;
        private final long[] time = new long[SECONDS];
        private final float[] frame = new float[SECONDS], bars = new float[4 * SECONDS];
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final String guide;
        private final float left, baseline;
        private final int accent, muted, stroke;
        private int next, count;

        FrameGraph(Context c, int size) {
            super(c);
            setContentDescription(c.getText(R.string.lower_screen_graph));
            accent = Ui.col(c, R.color.bn_accent);
            muted = Ui.col(c, R.color.bn_text_2);
            stroke = Ui.col(c, R.color.bn_card_stroke);
            guide = c.getString(R.string.lower_screen_ms, GUIDE_MS);
            paint.setTextSize(size);
            paint.setTypeface(Ui.face(500));
            left = paint.measureText(guide) + size * 0.5f;
            baseline = -(paint.ascent() + paint.descent()) / 2;
        }

        void add(long now, float ms) {
            time[next] = now;
            frame[next] = ms;
            next = (next + 1) % SECONDS;
            count = Math.min(count + 1, SECONDS);
            invalidate();
        }

        @Override protected void onDraw(Canvas canvas) {
            if (count == 0) return;
            long now = time[(next + SECONDS - 1) % SECONDS];
            float max = 50;
            for (int i = 0; i < count; i++)
                if (now - time[i] < 60000) max = Math.max(max, frame[i]);
            float step = (getWidth() - left) / SECONDS;
            float height = getHeight() - 1;
            float y = height * (1 - GUIDE_MS / max);
            paint.setStrokeWidth(1);
            paint.setColor(stroke);
            canvas.drawLine(0, height, getWidth(), height, paint);
            paint.setColor(muted);
            canvas.drawText(guide, 0, Math.min(y + baseline, height - paint.descent()), paint);
            canvas.drawLine(left, y, getWidth(), y, paint);
            int n = 0;
            for (int i = 0; i < count; i++) {
                long age = now - time[i];
                if (age >= 60000) continue;
                float x = getWidth() - step * (0.5f + age / 1000f);
                bars[n++] = x;
                bars[n++] = height;
                bars[n++] = x;
                bars[n++] = height * (1 - frame[i] / max);
            }
            paint.setStrokeWidth(step * 0.72f);
            paint.setColor(accent);
            canvas.drawLines(bars, 0, n, paint);
        }
    }
}
