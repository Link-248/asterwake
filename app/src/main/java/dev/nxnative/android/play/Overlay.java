package dev.nxnative.android.play;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.ComputeProgress;
import dev.nxnative.android.settings.LayerLabel;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;

import android.app.ActivityManager;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.os.BatteryManager;
import android.os.PowerManager;
import android.os.SystemClock;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.style.ForegroundColorSpan;
import android.text.style.RelativeSizeSpan;
import android.view.View;
import android.view.ViewGroup;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Objects;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * The overlay's top-right text over the game (PrepareOverlay polls it twice a second while the overlay is on; nothing is read while it is off): the frame rate and frame
 * time (nxhost_fps), the throttle dot, the GPU's time a frame (nxhost_fps), the CPU clock caps, the battery and the memory (MemText: the game process's VmRSS and
 * the phone's RAM in use, read every 2 s on a thread of its own). The text is drawn into a bitmap when it changes and handed to the host, whose present draws it into
 * the game's own images (Block, nxhost_overlay_set): Android views over the SurfaceView made the app's window draw a new buffer on the GPU at every change and the
 * compositor take a second changing layer, which cost a GPU-bound game frames (issue #34). The views show it only where the present does not. Each item has its own
 * switch (Prefs.overlayItem), all on by default, under the master switch (Setting.OVERLAY). The build tag top left is one of them too (PrepareOverlay), on by default
 * like the rest, so screenshots and recordings name their build; the log's first line names it either way.
 *
 * <p>The throttle dot, worst of three readings:
 * <ul>
 * <li>red: thermal status MODERATE or worse (PowerManager.getCurrentThermalStatus() >= 2), or thermal headroom >= 1.0 (getThermalHeadroom(10): 1.0 is SEVERE, where the system
 *     throttles hard), or the main CPU cluster capped below 65 % of its top clock;</li>
 * <li>yellow: thermal status LIGHT (1), or headroom >= 0.85 (the PNM-N49 sits at 0.69-0.75 with full clocks), or the main cluster capped below 85 %;</li>
 * <li>green otherwise; grey when nothing could be read.</li>
 * </ul>
 * The main cluster is the cpufreq policy with the most cores (the one the game's threads run on), its cap scaling_max_freq / cpuinfo_max_freq. On the Honor PNM-N49
 * (cpu0-5 up to 3.63 GHz, cpu6-7 up to 4.61 GHz) the game runs 30 fps with the main cluster at 2.5 GHz or more and drops to 20 fps at the 2.0-2.23 GHz caps (55-61 %)
 * the phone sets once warm, while the thermal status still reads 1: that reads red. The 2.50 GHz cap (69 %) the phone keeps even when cool reads yellow.
 */
public final class Overlay {
    /** The items: the Prefs key and the switch's label */
    public static String[][] items() {
        String[][] items = {
            {"game_fps", Tx.s(R.string.lower_screen_game_fps)},
            {"presented", Tx.s(R.string.lower_screen_presented) + " FPS"},
            {"frame", Tx.s(R.string.lower_screen_frame)},
            {"fg", Tx.s(R.string.settings_frame_generation) + " (+FPS)"},
            {"throttle", Tx.s(R.string.game_throttle_dot_green_yellow_red)},
            {"gpu", Tx.s(R.string.game_gpu_time_a_frame)},
            {"cpu", Tx.s(R.string.game_cpu_clock_caps)},
            {"charge", Tx.s(R.string.ready_battery) + " (%)"},
            {"temp", Tx.s(R.string.ready_battery) + " (°C)"},
            {"power", Tx.s(R.string.ready_battery) + " (W)"},
            {"tag", Tx.s(R.string.game_build_tag)},
            {"app_ram", Tx.s(R.string.ready_memory) + " · " + Tx.s(R.string.game_game)},
            {"system_ram", Tx.s(R.string.ready_memory) + " · " + Tx.s(R.string.common_system)},
        };
        if (!BuildConfig.NX_FSR4) return items;
        String[][] lite = {
            {"fsr4_mode", Tx.s(R.string.npu_fsr) + (BuildConfig.NX_HTP ? " · NPU / GPU" : " · GPU")},
            {"fsr4_size", Tx.s(R.string.npu_fsr) + " · " + Tx.s(R.string.common_resolution)},
            {"fsr4_time", Tx.s(R.string.npu_fsr) + " · NPU (ms)"},
        };
        int count = BuildConfig.NX_HTP ? lite.length : lite.length - 1;
        String[][] all = java.util.Arrays.copyOf(items, items.length + count);
        System.arraycopy(lite, 0, all, items.length, count);
        return all;
    }

    private static String[][] lowerItems() {
        return new String[][] {
            {"lower_driver", Tx.s(R.string.common_gpu_driver)},
            {"lower_fg", Tx.s(R.string.settings_frame_generation)},
            {"lower_game_fps", Tx.s(R.string.lower_screen_game_fps)},
            {"lower_graph", Tx.s(R.string.lower_screen_graph)},
            {"lower_presented", Tx.s(R.string.lower_screen_presented) + " FPS"},
            {"lower_frame", Tx.s(R.string.lower_screen_frame)},
            {"lower_gpu", Tx.s(R.string.lower_screen_gpu)},
            {"lower_cpu", Tx.s(R.string.lower_screen_cpu)},
            {"lower_cap", Tx.s(R.string.lower_screen_cap)},
            {"lower_soc", Tx.s(R.string.lower_screen_soc) + " (°C)"},
            {"lower_charge", Tx.s(R.string.ready_battery) + " (%)"},
            {"lower_temp", Tx.s(R.string.ready_battery) + " (°C)"},
        };
    }

    public static String lowerTitle() {
        return Tx.s(R.string.settings_lower_screen) + " · " + Tx.arr(R.array.arr_lower_screen)[Prefs.LOWER_STATS];
    }

    /** The three choices of the "Building shaders" label (Prefs.layerLabel, LayerLabel.LABEL_*), in that order */
    public static String[] labelChoices() { return Tx.arr(R.array.arr_layer_label); }

    /** The upper master switch has no effect on the lower screen. */
    public static void rows(Context c, LinearLayout box, boolean lower) {
        CheckBox master = lower ? null : new CheckBox(c);
        if (master != null) {
            master.setText(R.string.game_show_overlay);
            master.setChecked(Setting.OVERLAY.get(c));
            box.addView(master);
        }
        SharedPreferences p = Prefs.of(c);
        List<CheckBox> items = new ArrayList<>();
        int indent = Math.round(24 * c.getResources().getDisplayMetrics().density);
        for (String[] it : lower ? lowerItems() : items()) {
            CheckBox b = new CheckBox(c);
            b.setText(it[1]);
            b.setChecked(Prefs.overlayItem(p, it[0]));
            b.setEnabled(master == null || master.isChecked());
            b.setOnCheckedChangeListener((v, on) -> {
                Prefs.overlayItem(c, it[0], on);
                if (lower) ThorLowerScreen.refreshStats();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            lp.setMarginStart(lower ? 0 : indent);
            box.addView(b, lp);
            items.add(b);
        }
        if (master != null) master.setOnCheckedChangeListener((v, on) -> { Setting.OVERLAY.set(c, on); for (CheckBox b : items) b.setEnabled(on); });
    }

    // ---- Readings ----
    private static final class Cluster { String dir; int cores; long maxKHz, capKHz; }
    private final Context ctx;
    private final PowerManager power;
    private List<Cluster> clusters;   // read once: /sys/devices/system/cpu/cpufreq/policy*, main cluster first
    private int ticks, thermal = -1, level = -1, noted = -2, batLevel = -1, batMillivolts;
    private float headroom = Float.NaN, batTemp = Float.NaN;
    private String drawn;   // the power line
    private boolean charging;
    private long notedAt;
    private final float[] rate = new float[6];

    // The memory, read every 2 s on a thread of its own (ActivityManager.getMemoryInfo is a call into the system server; the UI thread only formats what it last read)
    private static ExecutorService memThread;
    private final ActivityManager am;
    private final ActivityManager.MemoryInfo memInfo = new ActivityManager.MemoryInfo();
    private final Runnable readMem = this::readMemory;
    private volatile long rss = -1, memTotal, memAvail;
    private volatile boolean memLow;

    public Overlay(Context c) { ctx = c; power = c.getSystemService(PowerManager.class); am = c.getSystemService(ActivityManager.class); }

    /** On the memory thread: this process's resident set (the host and the game run in it) and the phone's memory */
    private void readMemory() {
        try { rss = MemText.vmRss(new String(Files.readAllBytes(new File("/proc/self/status").toPath()), StandardCharsets.US_ASCII)); }
        catch (IOException | RuntimeException e) { rss = -1; }
        if (am == null) return;
        am.getMemoryInfo(memInfo);
        memAvail = memInfo.availMem; memLow = memInfo.lowMemory; memTotal = memInfo.totalMem;
    }

    private void askMemory() {
        if (ticks % 4 != 1 && memTotal > 0) return;   // every 2 s
        synchronized (Overlay.class) {
            if (memThread == null) memThread = Executors.newSingleThreadExecutor(r -> { Thread t = new Thread(r, "overlay-mem"); t.setDaemon(true); return t; });
        }
        memThread.execute(readMem);
    }

    static String readText(File f) throws IOException {
        return new String(Files.readAllBytes(f.toPath()), StandardCharsets.US_ASCII).trim();
    }

    static long readLong(File f) {
        try { return Long.parseLong(readText(f)); }
        catch (IOException | RuntimeException e) { return -1; }
    }

    private void findClusters() {
        clusters = new ArrayList<>();
        File[] ps = new File("/sys/devices/system/cpu/cpufreq").listFiles((d, n) -> n.startsWith("policy"));
        if (ps == null) return;
        for (File p : ps) {
            Cluster k = new Cluster();
            k.dir = p.getPath();
            k.maxKHz = readLong(new File(p, "cpuinfo_max_freq"));
            try { k.cores = new String(Files.readAllBytes(new File(p, "related_cpus").toPath()), StandardCharsets.US_ASCII).trim().split("\\s+").length; }
            catch (IOException | RuntimeException e) { k.cores = 1; }
            if (k.maxKHz > 0) clusters.add(k);
        }
        clusters.sort((a, b) -> a.cores != b.cores ? b.cores - a.cores : Long.compare(a.maxKHz, b.maxKHz));
    }

    private void readCpu() {
        if (clusters == null) findClusters();
        for (Cluster k : clusters) k.capKHz = readLong(new File(k.dir, "scaling_max_freq"));
    }

    private void readThermal(boolean forecast) {
        thermal = power != null ? power.getCurrentThermalStatus() : -1;
        if (power != null && forecast) headroom = power.getThermalHeadroom(10);   // NaN when asked more than about once a second
    }

    private void readBattery(boolean refresh) {
        if (!refresh && batLevel >= 0) return;
        Intent b = ctx.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));   // the sticky broadcast: no receiver is registered
        if (b == null) return;
        int l = b.getIntExtra(BatteryManager.EXTRA_LEVEL, -1), s = b.getIntExtra(BatteryManager.EXTRA_SCALE, 100), t = b.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Integer.MIN_VALUE);
        int st = b.getIntExtra(BatteryManager.EXTRA_STATUS, -1);
        batLevel = l >= 0 && s > 0 ? l * 100 / s : -1;
        batTemp = t != Integer.MIN_VALUE ? t / 10f : Float.NaN;
        batMillivolts = b.getIntExtra(BatteryManager.EXTRA_VOLTAGE, 0);
        // plugged in counts: the PNM-N49 reports "discharging" on a 5 V charger that only holds the level
        charging = st == BatteryManager.BATTERY_STATUS_CHARGING || st == BatteryManager.BATTERY_STATUS_FULL || b.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) != 0;
    }

    /** What the device draws from its battery; null while it is plugged in (the current is then the charger's too) or when the device does not say */
    private String powerText() {
        BatteryManager m = charging ? null : ctx.getSystemService(BatteryManager.class);
        return m == null ? null : PowerText.watts(m.getIntProperty(BatteryManager.BATTERY_PROPERTY_CURRENT_NOW), batMillivolts);
    }

    /** The lower screen samples the same device readings once a second. */
    void sampleDevice(boolean cap, boolean soc, boolean battery) {
        if (cap) readCpu();
        if (soc) readThermal(false);
        if (battery) readBattery(true);
    }

    boolean thermalWarning() { return thermal >= PowerManager.THERMAL_STATUS_MODERATE; }

    float mainCap() {
        if (clusters == null || clusters.isEmpty()) return Float.NaN;
        Cluster k = clusters.get(0);
        return k.capKHz > 0 ? (float) k.capKHz / k.maxKHz : Float.NaN;
    }

    /** 0 green, 1 yellow, 2 red, -1 nothing read (class comment) */
    private int level() {
        float cap = mainCap();
        if (thermal < 0 && Float.isNaN(headroom) && Float.isNaN(cap)) return -1;
        int lv = 0;
        if (thermal >= PowerManager.THERMAL_STATUS_MODERATE || headroom >= 1.0f || cap < 0.65f) lv = 2;
        else if (thermal >= PowerManager.THERMAL_STATUS_LIGHT || headroom >= 0.85f || cap < 0.85f) lv = 1;
        return lv;
    }

    private static void line(SpannableStringBuilder s, String t) { s.append(s.length() > 0 ? "\n" : "").append(t); }

    private String batteryText(boolean charge, boolean temperature) {
        String temp = temperature && !Float.isNaN(batTemp) ? String.format(Locale.ROOT, "%.0f°C", batTemp) : null;
        if (!charge || batLevel < 0) return temp;
        return (temp == null ? "" : temp + " ") + batLevel + (charging ? "% ⚡\uFE0E" : "%");
    }

    String lowerBatteryText(java.text.NumberFormat percent, boolean charge, boolean temperature) {
        String temp = temperature && !Float.isNaN(batTemp) ? ctx.getString(R.string.lower_screen_celsius, Math.round(batTemp)) : null;
        if (!charge || batLevel < 0) return temp;
        String level = percent.format(batLevel / 100.0) + (charging ? " ⚡\uFE0E" : "");
        return temp == null ? level : level + " " + temp;
    }

    /** "CPU 2.7/3.6" and a line per further cluster ("3.1/4.6 GHz"): cap / top clock in GHz, main cluster first */
    private void caps(SpannableStringBuilder s) {
        int n = 0;
        for (Cluster k : clusters) {
            if (k.capKHz <= 0) continue;
            line(s, (n++ == 0 ? "CPU " : "") + String.format(Locale.ROOT, "%.1f/%.1f", k.capKHz / 1e6, k.maxKHz / 1e6));
        }
        if (n == 0) line(s, "CPU cap ?");
        else s.append(" GHz");
    }

    private static final int[] DOT = {0xFF4CAF50, 0xFFFFC107, 0xFFF44336};

    /** The text for the top-right view, or null when no item there is on */
    private int pipelines = -2;
    private boolean sourcePrograms;
    private long pipelinesUntil;
    private void pollPipelines() {
        if (pipelines != -2 && (pipelines < 0 || pipelines == 100)) return;
        // A build can warm either exact recipes or the program pairs found in its own archive.
        pipelines = Native.prepareProgress();
        if (pipelines == -1) {
            pipelines = Native.sourceProgress();
            sourcePrograms = pipelines >= 0 || pipelines == -3;
        }
        if (pipelines == 100 || pipelines < -2)
            pipelinesUntil = android.os.SystemClock.elapsedRealtime() + 6000;
    }

    private String pipelineText() {
        if (pipelines == 100) return Tx.s(sourcePrograms ? R.string.source_ready : R.string.pipelines_ready);
        if (pipelines == -3) return Tx.s(sourcePrograms ? R.string.source_incomplete : R.string.pipelines_incomplete);
        if (pipelines == -4) return Tx.s(R.string.pipelines_unsaved);
        if (pipelines < 0) return null;
        return Tx.s(sourcePrograms ? R.string.loading_shaders : R.string.building_pipelines, java.text.NumberFormat.getPercentInstance().format(pipelines / 100.0));
    }

    public String pipelineDetails() {
        pollPipelines();
        return pipelineText();
    }

    public ComputeProgress offline;
    public CharSequence tick(String layerMessage) {
        ticks++;
        SharedPreferences p = Prefs.of(ctx);
        boolean game = Prefs.overlayItem(p, "game_fps"), presented = Prefs.overlayItem(p, "presented");
        boolean frame = Prefs.overlayItem(p, "frame"), fg = Prefs.overlayItem(p, "fg");
        boolean dot = Prefs.overlayItem(p, "throttle"), gpu = Prefs.overlayItem(p, "gpu"), cpu = Prefs.overlayItem(p, "cpu");
        boolean charge = Prefs.overlayItem(p, "charge"), temp = Prefs.overlayItem(p, "temp"), watts = Prefs.overlayItem(p, "power");
        boolean app = Prefs.overlayItem(p, "app_ram"), system = Prefs.overlayItem(p, "system_ram");
        boolean fps = game || presented, bat = charge || temp || watts, mem = app || system;
        pollPipelines();
        boolean labels = Prefs.layerLabel(ctx) != LayerLabel.LABEL_OFF;
        String warm = labels && ((pipelines >= 0 && pipelines < 100) || android.os.SystemClock.elapsedRealtime() < pipelinesUntil)
                ? pipelineText() : null;
        int libs = labels ? Native.psoLibsProgress() : -1;
        String libsText = libs >= 0 ? Tx.s(R.string.building_libraries, java.text.NumberFormat.getPercentInstance().format(libs / 100.0)) : null;
        boolean pausedCompute = labels && offline != null && offline.done < offline.total;
        if (!fps && !frame && !fg && !dot && !gpu && !cpu && !bat && !mem && warm == null && libsText == null && !pausedCompute && layerMessage == null) return null;
        if (mem) askMemory();
        if (dot || cpu) readCpu();
        if (dot) { readThermal(ticks % 4 == 1); level = level(); note(); }
        if (bat) readBattery(ticks % 4 == 1);
        if (watts && ticks % 4 == 1) drawn = powerText();
        boolean fresh = (fps || frame || fg || gpu) && Native.fps(rate);

        // One short item a line, so that the block fits in the black bar right of the game's 16:9 picture on a wide phone and stays off the game's own HUD
        SpannableStringBuilder s = new SpannableStringBuilder();
        if (dot) {
            s.append("●");
            s.setSpan(new ForegroundColorSpan(level >= 0 ? DOT[level] : Color.GRAY), s.length() - 1, s.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            s.setSpan(new RelativeSizeSpan(1.3f), s.length() - 1, s.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            if (fps) s.append(" ");
        }
        if (fps) {
            if (!game) s.append(Tx.s(R.string.lower_screen_presented)).append(" ");
            if (!fresh) s.append("-- fps");
            else if (game && presented && (rate[3] == 1 || rate[3] == 2))
                s.append(String.format(Locale.ROOT, "%.0f→%.0f fps", rate[0], rate[1]));
            else s.append(String.format(Locale.ROOT, "%.0f fps", game ? rate[0] : rate[1]));
        }
        if (frame && fresh) line(s, String.format(Locale.ROOT, "%.1f ms", rate[2]));
        // The instantaneous state can change within the published FPS interval.
        // Use the two presentation counts from that interval for either engine.
        if (fg && fresh && (rate[3] == 1 || rate[3] == 2))
            line(s, Tx.s(R.string.game_fg_extra, Math.round(Math.max(0, rate[1] - rate[0]))));
        if (fg && fresh && rate[3] < 0) line(s, Tx.s(R.string.game_fg_unavailable));
        if (gpu && fresh && rate[5] >= 0) line(s, String.format(Locale.ROOT, "GPU %.1f ms", rate[5]));
        if (cpu) caps(s);
        if (bat) {
            String battery = batteryText(charge, temp);
            if (battery != null) line(s, battery);
            if (watts && drawn != null) line(s, drawn);
        }
        if (app && rss >= 0) line(s, MemText.app(rss));
        if (system && memTotal > 0) {
            line(s, MemText.system(memTotal, memAvail));
            if (memLow) {
                s.append(" low");
                s.setSpan(new ForegroundColorSpan(DOT[2]), s.length() - 3, s.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            }
        }
        if (warm != null) line(s, warm);
        if (libsText != null) line(s, libsText);
        if (pausedCompute) line(s, Tx.s(R.string.compute_paused, offline.percent()));
        if (layerMessage != null) line(s, layerMessage);
        return s.length() == 0 ? null : s;   // every line at the overlay's one size (PrepareOverlay.OVERLAY_SP): at 8 sp a smaller second size would no longer read
    }

    /** The text with its colours (the dot's, "low"), so that a change of colour alone counts as a change of the text */
    public static String key(CharSequence t) {
        if (!(t instanceof Spanned)) return t.toString();
        StringBuilder k = new StringBuilder(t);
        Spanned sp = (Spanned) t;
        for (ForegroundColorSpan c : sp.getSpans(0, t.length(), ForegroundColorSpan.class)) k.append('\u0000').append(sp.getSpanStart(c)).append(':').append(c.getForegroundColor());
        return k.toString();
    }

    /**
     * One block of the overlay (slot 0 the build tag top left, 1 the items top right) for the host's present, which draws it into each game image in its corner
     * (nxhost_overlay_set): drawn with a TextView styled as the on-screen one but never attached, into a bitmap kept for the next time, and handed over only when the text
     * changed. Nothing is drawn while the present does not take it (Native.overlayState() -1: DM_VK_OVERLAY=0, a failure, a host without it); the views show it then.
     */
    public static final class Block {
        private final int slot;
        private final TextView view;
        private Bitmap bm;
        private Canvas canvas;
        private ByteBuffer px;
        private String key;
        private boolean sent;
        private int inL, inT, inR;   // transparent margin round the text (OverlayInset): the host draws the bitmap flush in its corner, so this keeps the text clear of a rounded one

        /** The margin (px) from the window's rounded corners and cutout (PrepareOverlay.insetOverlay); the block is drawn again at the next host() when it changed */
        public void inset(int left, int top, int right) {
            if (left == inL && top == inT && right == inR) return;
            inL = left; inT = top; inR = right;
            sent = false;
        }

        public Block(int slot, TextView view) {
            this.slot = slot; this.view = view;
            // A view that is never attached has no layout params, and TextView.setText reads them (checkForRelayout): without these the first block crashed the game
            // process with a NullPointerException two seconds into play
            if (view.getLayoutParams() == null) view.setLayoutParams(new ViewGroup.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }

        /** Hands text (null: nothing in this corner) to the present. True = the present draws the overlay, so the on-screen views hide */
        public boolean host(CharSequence text) {
            int st = Native.overlayState();
            if (st < 0) { sent = false; return false; }
            String k = text == null ? null : key(text);
            if (!sent || !Objects.equals(k, key)) {
                key = k;
                sent = text == null ? Native.overlaySet(slot, null, 0, 0, 0) : draw(text);
                st = Native.overlayState();
            }
            return sent && st == 1;
        }

        private boolean draw(CharSequence text) {
            view.setText(text);
            int any = View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED);
            view.measure(any, any);
            int w = view.getMeasuredWidth(), h = view.getMeasuredHeight();
            if (w <= 0 || h <= 0) return Native.overlaySet(slot, null, 0, 0, 0);
            view.layout(0, 0, w, h);
            int bw = w + inL + inR, bh = h + inT;   // the margin is empty pixels at the block's top and its side(s)
            if (bm == null || bm.getWidth() < bw || bm.getHeight() < bh) {   // a little larger than asked, so a block a few pixels wider does not need a new one
                bm = Bitmap.createBitmap(Math.max(bw + 32, bm != null ? bm.getWidth() : 0), Math.max(bh + 16, bm != null ? bm.getHeight() : 0), Bitmap.Config.ARGB_8888);
                canvas = new Canvas(bm);
                px = ByteBuffer.allocateDirect(bm.getByteCount());
            }
            bm.eraseColor(Color.TRANSPARENT);
            canvas.save();
            canvas.translate(inL, inT);
            int save = canvas.saveLayerAlpha(0, 0, w, h, Math.round(view.getAlpha() * 255));   // the view's own alpha, which its parent applies on screen
            view.draw(canvas);
            canvas.restoreToCount(save);
            canvas.restore();
            px.rewind();
            bm.copyPixelsToBuffer(px);   // premultiplied RGBA bytes, as the present blends them
            return Native.overlaySet(slot, px, bw, bh, bm.getRowBytes());
        }
    }

    /** The log gets the dot's colour and why when it changes (at most every 10 s), so a slow stretch in a log can be matched with throttling */
    private void note() {
        long now = SystemClock.elapsedRealtime();
        if (level == noted || now - notedAt < 10000) return;
        noted = level; notedAt = now;
        StringBuilder c = new StringBuilder();
        if (clusters != null) for (Cluster k : clusters) c.append(' ').append(k.capKHz / 1000).append('/').append(k.maxKHz / 1000);
        Native.note(String.format(Locale.ROOT, "[overlay] throttle %s: thermal status %d, headroom %.2f, CPU caps (MHz)%s",
                level < 0 ? "unknown" : new String[] {"green", "yellow", "red"}[level], thermal, headroom, c.length() > 0 ? c : " unreadable"));
    }
}
