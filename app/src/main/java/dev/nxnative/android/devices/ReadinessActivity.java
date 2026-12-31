package dev.nxnative.android.devices;

import dev.nxnative.android.Native;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.library.PackCheck;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.App;
import dev.nxnative.android.base.ExitNotice;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameFile;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.settings.AdvancedSettings;
import dev.nxnative.android.settings.AdvancedTable;
import dev.nxnative.android.settings.GpuDriver;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Readiness;
import dev.nxnative.android.settings.RendererEnv;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.app.usage.UsageStatsManager;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.os.StatFs;
import android.provider.Settings;
import android.text.format.DateUtils;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/**
 * The Readiness check's screen (Settings › Readiness check), in a process of its own (":readiness") because it loads a host (the APK's first game's: any host reports the
 * GPU) to ask Vulkan what this phone has (Native.readiness), on the GPU driver picked for every game. Cards: the phone (Android, memory, files access, storage, battery
 * restrictions, the last game exit and memory kills of the last 7 days), the GPU, driver and host requirements, then each library entry's own checks (Readiness),
 * each pass / warning / fail with a fix button where there is one. Run again; Copy report and Share report hand the whole report on for a compatibility report.
 * The cards, Run again, the fix buttons, the last exit and the shareable report are adapted from the author's earlier readiness check. The same check runs before every
 * game starts (GameActivity), on that game's own driver, and stops a start that would fail with a sentence and Try anyway.
 */
public final class ReadinessActivity extends Activity {
    /** MainActivity's request: a result of FIX_DRIVER asks it to open the GPU driver dialog (it lives in the launcher's process) */
    public static final int REQUEST = 7, FIX_DRIVER = RESULT_FIRST_USER;
    private static final long KILL_WINDOW_MS = 7 * DateUtils.DAY_IN_MILLIS;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private LinearLayout list;
    private TextView summary, verdict, mark;
    private String report = "";
    // This process's Vulkan facts and the driver they were read on: the driver is opened once per process (vka_driver_open), so they are static, kept by a screen opened
    // again in the same process (left by Home, not Back), which then sees a changed pick as stale instead of reading the old driver as the new one
    private static String vulkan;
    private static String probedDriver;

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        FrameLayout frame = new FrameLayout(this);
        frame.setBackgroundColor(Ui.col(this, R.color.bn_bg));
        setContentView(frame);
        LinearLayout content = Ui.page(this, frame, 640);   // the same gutter, width and header as the launcher's pages
        content.addView(Ui.header(this, Ui.back(this, v -> leave()), Tx.s(R.string.ready_readiness_check), null));
        // The verdict: a mark, one line, the counts; then Run again and the report. Each check below shows its details on a tap (failures and warnings open)
        LinearLayout top = Ui.add(content, Ui.card(this), 16);
        LinearLayout vr = Ui.row(this);
        mark = Ui.text(this, "…", 26, R.color.bn_on_banana, 900);
        mark.setGravity(android.view.Gravity.CENTER);
        mark.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        vr.addView(mark, new LinearLayout.LayoutParams(Ui.dp(this, 52), Ui.dp(this, 52)));
        LinearLayout vc = new LinearLayout(this);
        vc.setOrientation(LinearLayout.VERTICAL);
        vc.setPadding(Ui.dp(this, 14), 0, 0, 0);
        verdict = Ui.heading(this, Tx.s(R.string.ready_checking));
        vc.addView(verdict);
        summary = Ui.small(this, "");
        vc.addView(summary);
        vr.addView(vc, Ui.weight());
        top.addView(vr);
        setMark(-1);
        Button share = Ui.button(this, Tx.s(R.string.ready_share), Ui.Kind.TONAL, v -> share());
        share.setOnLongClickListener(v -> { copy(this, report); return true; });
        Ui.add(top, Ui.pair(this, Ui.button(this, Tx.s(R.string.ready_run_again), Ui.Kind.TONAL, v -> run()), share), 16);
        Ui.add(top, Ui.button(this, Tx.s(R.string.common_copy_report), Ui.Kind.QUIET, v -> copy(this, report)), 6, Ui.wrap());
        list = Ui.add(content, new LinearLayout(this), 0);
        list.setOrientation(LinearLayout.VERTICAL);
        try {
            Native.load("");
        } catch (RuntimeException e) {   // (IllegalStateException: the host cannot be loaded)
            vulkan = "unchecked=" + e.getMessage();
        }
        run();
    }

    @Override protected void onResume() {
        super.onResume();
        if (list != null && list.getChildCount() > 0) run();   // back from a fix (the app's settings, files access)
    }

    /** The checks on a thread of their own (the Vulkan query loads the driver), then the cards */
    private boolean running;
    private void run() {
        if (running) return;
        running = true;
        verdict.setText(Tx.s(R.string.ready_checking));
        summary.setText("");
        setMark(-1);
        Context app = getApplicationContext();
        new Thread(() -> {
            GpuDriver.Info d = GpuDriver.selected(app);
            String drv = d == null ? "" : d.dir.getPath();
            if (vulkan == null || !vulkan.startsWith("unchecked=")) {
                if (probedDriver == null || probedDriver.equals(drv)) {
                    List<String> env = new ArrayList<>();
                    GpuDriver.env(app, null, env);
                    String v = Native.readiness(Readiness.driverEnv(env));
                    Prefs.rememberFacts(app, d == null ? GpuDriver.SYSTEM : d.dir.getName(), v);   // what the recommended settings match on (Recommend)
                    vulkan = v;
                    probedDriver = drv;
                }
            }
            boolean stale = probedDriver != null && !probedDriver.equals(drv);
            Result r = collect(app, vulkan, stale);
            ui.post(() -> { running = false; show(r); });
        }, "nxreadiness").start();
    }

    private static final class Section {
        final String heading;
        final List<Readiness.Check> checks;

        Section(String heading, List<Readiness.Check> checks) { this.heading = heading; this.checks = checks; }
    }

    private static final class Result {
        final List<Section> sections = new ArrayList<>();
        String report, verdict, summary;
        int level;   // 0 ready, 1 ready with less, 2 not ready
    }

    private static Result collect(Context c, String vulkan, boolean stale) {
        Result r = new Result();
        Map<String, String> f = Readiness.merge(vulkan, ramGib(c), Build.VERSION.SDK_INT);
        List<Readiness.Check> phone = phoneChecks(c);
        GpuDriver.Info d = GpuDriver.selected(c);
        List<Readiness.Check> gpu = new ArrayList<>();
        gpu.add(new Readiness.Check(Tx.s(R.string.ready_gpu_and_driver), stale ? Readiness.Status.WARNING : f.containsKey("gpu.name") ? Readiness.Status.INFO : f.containsKey("error") ? Readiness.Status.FAIL : Readiness.Status.WARNING, Readiness.gpu(f)
                + (stale ? Tx.s(R.string.ready_the_gpu_driver_was_changed) : ""), "driver"));
        gpu.add(new Readiness.Check(Tx.s(R.string.ready_gpu_driver_picked), Readiness.Status.INFO, (d == null ? Tx.s(R.string.common_system) : d.label()) + Tx.s(R.string.ready_settings_gpu_driver), "driver"));
        if (!stale) gpu.addAll(Readiness.evaluate(f, List.of()));
        r.sections.add(new Section(Tx.s(R.string.ready_this_phone), phone));
        r.sections.add(new Section("GPU", gpu));
        StringBuilder rep = new StringBuilder(header(c, null)).append('\n');
        int passed = 0, warns = 0, fails = 0, unknown = 0;
        for (Readiness.Check x : phone) rep.append(x).append('\n');
        for (Readiness.Check x : gpu) rep.append(x).append('\n');
        rep.append(advanced(c, null, false));   // what the player changed from the defaults: Settings > Advanced, for every game
        List<Game> added = Game.load(c);
        boolean notProbed = stale || f.containsKey("unchecked") || f.containsKey("error") || !f.containsKey("gpu.name");
        for (Game game : added) {
            List<Readiness.Check> l = new ArrayList<>();
            l.add(gameFiles(c, game));   // even an unknown build can have a missing file
            String id = game.titleId;
            boolean made = new File(game.packDir, "pack.tsv").isFile();
            Profile p = made ? selected(game) : Profile.of(id);
            List<Readiness.Req> reqs = Readiness.parseReqs(p == null ? null : p.reqs);
            // A game with no profile written for it needs what the app itself needs, checked above with the phone. Only a prepared build the app cannot place is unknown
            boolean general = p == null ? !made : p.generated;
            boolean untested = !general && (p == null || reqs.isEmpty() && !"playable".equals(p.status));
            if (p != null && !general) {
                Readiness.Check st = Readiness.status(p.status);
                if (st != null) l.add(st);
            }
            if (untested) l.add(new Readiness.Check(Tx.s(R.string.ready_status_on_android), Readiness.Status.WARNING, Tx.s(R.string.ready_unknown_build), null));
            boolean other = false;
            if (GpuDriver.choice(c, id) != null || Prefs.recommendedDriver(c, id) != null) {
                // Only the main driver was probed here. A game's own driver is checked when it starts.
                GpuDriver.Info g = GpuDriver.selected(c, id);
                String gl = g == null ? Tx.s(R.string.common_system) : g.label(), ml = d == null ? Tx.s(R.string.common_system) : d.label();
                other = g == null ? d != null : d == null || !g.dir.equals(d.dir);
                if (!notProbed)
                    l.add(!other ? new Readiness.Check(Tx.s(R.string.ready_its_own_gpu_driver), Readiness.Status.INFO, gl + Tx.s(R.string.ready_the_one_this_screen_checked), "driver")
                            : new Readiness.Check(Tx.s(R.string.ready_its_own_gpu_driver), Readiness.Status.WARNING, Tx.s(R.string.ready_this_game_uses_its_own) + gl + Tx.s(R.string.ready_this_screen_checked) + ml
                                    + Tx.s(R.string.ready_the_check_before_the_game), "driver"));
            }
            if (notProbed)
                l.add(new Readiness.Check(Tx.s(R.string.ready_gpu_and_driver), Readiness.Status.WARNING, Tx.s(R.string.ready_incomplete), "driver"));
            if (notProbed || other) reqs.removeIf(req -> !req.fact.equals("ram_gib") && !req.fact.startsWith("android."));
            l.addAll(Readiness.requirements(f, reqs));
            r.sections.add(new Section(game.name.isEmpty() ? id : game.name, l));
            if (Readiness.any(l, Readiness.Status.FAIL)) fails++;
            else if (untested || notProbed || other) unknown++;
            else if (Readiness.any(l, Readiness.Status.WARNING)) warns++;
            else passed++;
            rep.append("-- game ").append(id).append(" --\n");
            for (Readiness.Check x : l) rep.append(x).append('\n');
            rep.append(advanced(c, id, true));
        }
        String last = lastReports(c, added);
        if (!last.isEmpty()) rep.append(last);
        rep.append("-- facts --\n");
        for (Map.Entry<String, String> e : f.entrySet()) rep.append(e.getKey()).append('=').append(e.getValue()).append('\n');
        r.report = rep.toString();
        boolean failed = Readiness.any(phone, Readiness.Status.FAIL) || Readiness.any(gpu, Readiness.Status.FAIL);
        boolean warning = Readiness.any(phone, Readiness.Status.WARNING) || Readiness.any(gpu, Readiness.Status.WARNING);
        r.level = fails > 0 || failed ? 2 : warns > 0 || unknown > 0 || warning ? 1 : 0;
        r.verdict = r.level == 2 ? Tx.s(R.string.ready_not_ready) : unknown > 0 || notProbed ? Tx.s(R.string.ready_incomplete)
                : r.level == 1 ? Tx.s(R.string.ready_ready_with_limits) : added.isEmpty() ? Tx.s(R.string.ready_phone_checked) : Tx.s(R.string.home_ready);
        r.summary = added.isEmpty() ? Tx.s(R.string.ready_no_games) : Tx.s(R.string.ready_game_counts, passed, warns, fails, unknown);
        if (failed || warning) r.summary += "\n" + Tx.s(R.string.ready_this_phone) + " · " + Tx.s(failed ? R.string.ready_not_ready
                : notProbed ? R.string.ready_incomplete : R.string.ready_ready_with_limits);
        return r;
    }

    /** Resolve the card's pack. A known title can still have a build the app does not know. */
    private static Profile selected(Game game) {
        File dir = new File(game.packDir);
        try {
            Profile p = Pack.profileFor(dir, game.titleId);
            if (p == null || p.generated) return p;   // profileFor already matched the generated pack to its source modules
            Pack pack = Pack.read(dir);
            Map<String, String> builds = BuildCheck.builds(pack);
            return game.titleId.equals(pack.titleId) && builds.containsKey("main") && BuildCheck.supported(pack, builds).ok() ? p : null;
        } catch (IOException | SecurityException e) { return null; }
    }

    private void show(Result r) {
        if (isFinishing() || isDestroyed()) return;
        report = r.report;
        verdict.setText(r.verdict);
        summary.setText(r.summary);
        setMark(r.level);
        list.removeAllViews();
        for (Section s : r.sections) {
            Ui.add(list, Ui.section(this, s.heading), Ui.SECTION_GAP);
            LinearLayout card = Ui.add(list, Ui.listCard(this), 8);
            boolean gpu = s == r.sections.get(1);   // the GPU section's facts are what a report needs most: open
            for (Readiness.Check x : s.checks) Ui.add(card, row(x, gpu), 2);
        }
    }

    /** The verdict's mark: ✓ on leaf green, ! on banana, ✕ on red-orange; … while checking */
    private void setMark(int level) {
        mark.setText(level == 0 ? "✓" : level == 1 ? "!" : level == 2 ? "✕" : "…");
        int fill = level == 0 ? R.color.bn_leaf : level == 2 ? R.color.bn_danger : R.color.bn_banana;
        mark.setTextColor(Ui.col(this, level == 0 ? R.color.bn_on_leaf : level == 2 ? R.color.bn_card : R.color.bn_on_banana));
        mark.setBackground(Ui.round(Ui.col(this, fill), Ui.dp(this, 999), 0, 0));
    }

    /** One check: its mark and title; the details show on a tap, and open from the start for a failure or a warning (with its fix button) */
    private View row(Readiness.Check x, boolean openInfo) {
        boolean bad = x.status == Readiness.Status.FAIL || x.status == Readiness.Status.WARNING, open0 = bad || openInfo && x.status == Readiness.Status.INFO;
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(Ui.dp(this, 10), Ui.dp(this, 12), Ui.dp(this, 12), Ui.dp(this, 12));
        box.setBackground(Ui.ripple(this, Ui.round(bad ? Ui.col(this, x.status == Readiness.Status.FAIL ? R.color.bn_danger_tint : R.color.bn_warn_tint) : android.graphics.Color.TRANSPARENT,
                Ui.dp(this, 16), 0, 0)));
        LinearLayout top = Ui.row(this);
        String m = x.status == Readiness.Status.PASS ? "✓" : x.status == Readiness.Status.WARNING ? "!" : x.status == Readiness.Status.FAIL ? "✕" : "i";
        TextView st = Ui.text(this, m, 15, x.status == Readiness.Status.FAIL ? R.color.bn_danger : x.status == Readiness.Status.PASS ? R.color.bn_leaf : R.color.bn_text_2, 900);
        st.setGravity(android.view.Gravity.CENTER);
        top.addView(st, new LinearLayout.LayoutParams(Ui.dp(this, 24), ViewGroup.LayoutParams.WRAP_CONTENT));
        TextView t = Ui.text(this, x.title, 15, R.color.bn_text, 600);
        t.setPadding(Ui.dp(this, 8), 0, 0, 0);
        top.addView(t, Ui.weight());
        android.widget.ImageView chev = new android.widget.ImageView(this);   // turned down when closed, up when open
        chev.setImageDrawable(Ui.icon(this, R.drawable.ic_chevron, R.color.bn_text_2));
        chev.setRotation(open0 ? -90 : 90);
        chev.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        top.addView(chev, new LinearLayout.LayoutParams(Ui.dp(this, 20), Ui.dp(this, 20)));
        box.addView(top);
        LinearLayout more = new LinearLayout(this);
        more.setOrientation(LinearLayout.VERTICAL);
        more.setPadding(Ui.dp(this, 32), 0, 0, 0);
        TextView msg = Ui.small(this, x.message);
        msg.setTextIsSelectable(false);
        more.addView(msg);
        View.OnClickListener fix = fix(x);
        if (fix != null && bad) Ui.add(more, Ui.button(this, fixLabel(x.fix), Ui.Kind.SOFT, fix), 8, Ui.wrap());
        Ui.add(box, more, 4);
        more.setVisibility(open0 ? View.VISIBLE : View.GONE);
        box.setOnClickListener(v -> {
            boolean open = more.getVisibility() != View.VISIBLE;
            more.setVisibility(open ? View.VISIBLE : View.GONE);
            chev.setRotation(open ? -90 : 90);
        });
        return box;
    }

    private static String fixLabel(String fix) {
        switch (fix) {
            case "driver": return Tx.s(R.string.ready_pick_driver);
            case "access": return Tx.s(R.string.home_allow_file_access);
            default: return Tx.s(R.string.ready_open_the_app_s_settings);
        }
    }

    private View.OnClickListener fix(Readiness.Check x) {
        if (x.fix == null) return null;
        switch (x.fix) {
            case "driver": return v -> { setResult(FIX_DRIVER); leave(); };
            case "access": return v -> settings(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
            case "app": return v -> settings(Settings.ACTION_APPLICATION_DETAILS_SETTINGS);
            default: return null;   // memory: nothing on the phone changes it
        }
    }

    private void settings(String action) {
        try { startActivity(new Intent(action, Uri.parse("package:" + getPackageName()))); }
        catch (ActivityNotFoundException e) { startActivity(new Intent(Settings.ACTION_SETTINGS)); }
    }

    private void share() {
        Intent send = new Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_SUBJECT, "nxnative readiness report").putExtra(Intent.EXTRA_TEXT, report);
        startActivity(Intent.createChooser(send, Tx.s(R.string.ready_share_the_readiness_report)));
    }

    public static void copy(Context c, String text) {
        ClipboardManager cm = c.getSystemService(ClipboardManager.class);
        if (cm != null) cm.setPrimaryClip(ClipData.newPlainText(Tx.s(R.string.ready_readiness_report), text));
        Toast.makeText(c, Tx.s(R.string.ready_readiness_report_copied), Toast.LENGTH_SHORT).show();
    }

    // ---- What the launcher knows without Vulkan (shared with GameActivity) ----

    /** The phone's memory as Android reports it (ActivityManager totalMem, GiB): less than the label, by what the firmware and kernel keep (a 16 GB phone reports about
     *  14.5-15.5 GiB, a 12 GB one about 10.5-11.5) */
    public static double ramGib(Context c) {
        ActivityManager.MemoryInfo m = new ActivityManager.MemoryInfo();
        c.getSystemService(ActivityManager.class).getMemoryInfo(m);
        return m.totalMem / (double) (1L << 30);
    }

    /**
     * Whether the dump of an added game can be read: a folder (readable, with base/exefs/main.npdm or exefs/main.npdm), or a .nup (Nup.open: its header and the
     * SHA-256 of its table of contents; its packages listed)
     */
    static Readiness.Check gameFiles(Context c, Game g) {
        File f = new File(g.gameDir);
        if (NxPlayback.only(c, g.titleId, f)) {
            try {
                Pack pack = Pack.read(new File(g.packDir));
                String problem = PackCheck.blocking(c, pack, f);
                if (problem != null) throw new IOException(problem);
                return new Readiness.Check(Tx.s(R.string.home_game_files), Readiness.Status.PASS, "NX · " + pack.version, null);
            } catch (IOException e) {
                return new Readiness.Check(Tx.s(R.string.home_game_files), Readiness.Status.FAIL, e.getMessage(), null);
            }
        }
        if (PickedNup.is(c, g.gameDir)) {   // a .nup used where it is: read through the picker's permission, no All files access needed
            try {
                Nup n = Nup.open(f);
                return new Readiness.Check(Tx.s(R.string.home_game_files), Readiness.Status.PASS, f.getName() + Tx.s(R.string.ready_a_nup_used_where_it) + n.packages.size()
                        + Tx.s(R.string.ready_packages_its_table_of_contents), null);
            } catch (IOException e) {
                return new Readiness.Check(Tx.s(R.string.home_game_files), Readiness.Status.FAIL, e instanceof PickedNup.Lost ? GameFile.goneText(f.getName()) + Tx.s(R.string.ready_its_card_s_button_picks_2)
                        : f.getName() + Tx.s(R.string.ready_cannot_be_used) + e.getMessage(), null);
            }
        }
        if (GameFile.gone(f.exists(), Environment.isExternalStorageManager() || CopyPlan.inApp(AppStorage.root(c), g.gameDir)))
            return new Readiness.Check(Tx.s(R.string.home_game_files), Readiness.Status.FAIL, GameFile.goneText(f.getName()) + " (" + f + Tx.s(R.string.ready_its_card_s_button_picks), null);
        if (Nup.isNup(f)) {
            try {
                Nup n = Nup.open(f);
                StringBuilder s = new StringBuilder();
                for (Nup.Pkg p : n.packages) s.append(s.length() == 0 ? "" : ", ").append(p.selector() != null ? p.selector() : "kind " + p.kind);
                return new Readiness.Check(Tx.s(R.string.home_game_files), Readiness.Status.PASS, f + Tx.s(R.string.ready_a_nup_that_reads_and) + s + ").", null);
            } catch (IOException e) {
                return new Readiness.Check(Tx.s(R.string.home_game_files), Readiness.Status.FAIL, f + Tx.s(R.string.ready_cannot_be_used) + e.getMessage(), f.canRead() ? null : "access");
            }
        }
        if (!f.isDirectory() || !f.canRead()) return new Readiness.Check(Tx.s(R.string.home_game_files), Readiness.Status.FAIL, f + Tx.s(R.string.ready_is_not_a_folder_this), "access");
        if (Pack.npdmOf(f) == null && !Pack.isDump(f)) return new Readiness.Check(Tx.s(R.string.home_game_files), Readiness.Status.FAIL, f + Tx.s(R.string.ready_has_no_main_npdm_base), null);
        return new Readiness.Check(Tx.s(R.string.home_game_files), Readiness.Status.PASS, f + Tx.s(R.string.ready_a_folder_that_reads), null);
    }

    /** The report's first lines: the build, the phone, Android, and the game when there is one */
    public static String header(Context c, String game) {
        return Tx.s(R.string.ready_nxnative_readiness_report) + Prefs.buildTag(c) + "\nSigner: " + Prefs.signerId(c) + Tx.s(R.string.ready_sha_256_of_the_signing) + Build.MANUFACTURER + " " + Build.MODEL + " (" + Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL + "), Android "
                + Build.VERSION.RELEASE + " (SDK " + Build.VERSION.SDK_INT + "), " + Build.SUPPORTED_ABIS[0] + (game == null ? "" : "\nGame: " + game);
    }

    /**
     * The report's "Settings changed from the defaults" block (the same words as the run log's digest): the Advanced rows set, for every game (titleId null) or the
     * game's own (gameOnly: the global ones are in the first block); values as the run log prints them (paths and secrets redacted). "none" once, by the first block
     */
    static String advanced(Context c, String titleId, boolean gameOnly) {
        StringBuilder s = new StringBuilder();
        List<String> rows = new ArrayList<>();
        for (Map.Entry<String, String[]> e : AdvancedSettings.active(c, titleId, null).entrySet()) {
            if (gameOnly && !"game".equals(e.getValue()[1])) continue;
            rows.add(e.getKey() + "=" + AdvancedTable.redact(e.getKey(), e.getValue()[0]) + " (Advanced, " + e.getValue()[1] + ")");
        }
        if (gameOnly && rows.isEmpty()) return "";   // "none" is said once, by the first block
        s.append(Tx.s(R.string.ready_settings_changed_from_the_defaults)).append(titleId == null ? " (every game)" : " (this game)");
        if (rows.isEmpty()) return s.append(": none --\n").toString();
        s.append(" (").append(rows.size()).append(") --\n");
        for (String r : rows) s.append(r).append('\n');
        return s.toString();
    }

    /** The newest start-up check of each game (GameActivity writes files/readiness-&lt;title ID&gt;.txt), for the report */
    private static String lastReports(Context c, List<Game> added) {
        StringBuilder s = new StringBuilder();
        File files = c.getExternalFilesDir(null);
        if (files == null) return "";
        java.util.Set<String> seen = new java.util.HashSet<>();
        for (Game game : added) {
            if (!seen.add(game.titleId)) continue;   // the last start is saved once per title
            File f = new File(files, "readiness-" + game.titleId + ".txt");
            if (!f.isFile()) continue;
            try {
                String t = new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
                String first = t.contains("\n[") ? t.substring(t.indexOf("\n[") + 1) : t;
                int end = first.indexOf("-- facts --");
                s.append(Tx.s(R.string.ready_last_start_of)).append(game.titleId).append(" (").append(DateUtils.getRelativeTimeSpanString(f.lastModified())).append(") --\n")
                        .append(end >= 0 ? first.substring(0, end) : first);
            } catch (IOException ignored) { /* left out */ }
        }
        return s.toString();
    }

    private static List<Readiness.Check> phoneChecks(Context c) {
        List<Readiness.Check> l = new ArrayList<>();
        boolean arm64 = java.util.Arrays.asList(Build.SUPPORTED_64_BIT_ABIS).contains("arm64-v8a");
        l.add(new Readiness.Check(Tx.s(R.string.ready_phone), arm64 ? Readiness.Status.PASS : Readiness.Status.FAIL,
                Build.MANUFACTURER + " " + Build.MODEL + ", Android " + Build.VERSION.RELEASE + (arm64 ? ", 64-bit ARM" : Tx.s(R.string.ready_not_a_64_bit_arm)), null));
        ActivityManager am = c.getSystemService(ActivityManager.class);
        ActivityManager.MemoryInfo m = new ActivityManager.MemoryInfo();
        am.getMemoryInfo(m);
        String memory = Tx.s(R.string.ready_ram_now, m.totalMem / (double) (1L << 30), m.availMem / (double) (1L << 30));
        l.add(new Readiness.Check(Tx.s(R.string.ready_memory), Readiness.Status.INFO,
                memory + (m.lowMemory ? " " + Tx.s(R.string.ready_which_android_counts_as_low) : ""), null));
        boolean access = Environment.isExternalStorageManager();
        l.add(new Readiness.Check(Tx.s(R.string.ready_all_files_access), access ? Readiness.Status.PASS : Readiness.Status.WARNING,   // games copied into the app (GameCopy) run without it
                access ? Tx.s(R.string.ready_granted) : Tx.s(R.string.ready_not_granted_the_app_reads)
                        + Tx.s(R.string.ready_on_the_phone), "access"));
        try {
            File ext = c.getExternalFilesDir(null);
            long free = new StatFs((ext != null ? ext : c.getFilesDir()).getPath()).getAvailableBytes();
            double gb = free / 1e9;
            l.add(new Readiness.Check(Tx.s(R.string.ready_free_storage), gb >= 10 ? Readiness.Status.PASS : Readiness.Status.WARNING,
                    Tx.s(R.string.ready_space_left, gb) + (gb >= 10 ? "" : " " + Tx.s(R.string.ready_a_game_s_pack_takes)), null));
        } catch (IllegalArgumentException e) { /* no such folder: left out */ }
        UsageStatsManager us = c.getSystemService(UsageStatsManager.class);
        if (am.isBackgroundRestricted()) l.add(new Readiness.Check(Tx.s(R.string.ready_battery), Readiness.Status.WARNING, Tx.s(R.string.ready_battery_use_is_restricted_android), "app"));
        else if (us != null && us.getAppStandbyBucket() == UsageStatsManager.STANDBY_BUCKET_RESTRICTED)
            l.add(new Readiness.Check(Tx.s(R.string.ready_battery), Readiness.Status.WARNING, Tx.s(R.string.ready_the_app_is_in_android), "app"));
        else l.add(new Readiness.Check(Tx.s(R.string.ready_battery), Readiness.Status.PASS, Tx.s(R.string.ready_no_restriction), null));
        // The game's process (:game) as Android remembers its ends: the newest, and kills for memory in the last 7 days
        try {
            List<ApplicationExitInfo> exits = am.getHistoricalProcessExitReasons(c.getPackageName(), 0, 0);
            ApplicationExitInfo lastGame = null; int kills = 0; long lastKill = 0, since = System.currentTimeMillis() - KILL_WINDOW_MS;
            for (ApplicationExitInfo e : exits) {
                if (e.getProcessName() == null || !e.getProcessName().endsWith(":game")) continue;
                if (lastGame == null || e.getTimestamp() > lastGame.getTimestamp()) lastGame = e;
                if (e.getTimestamp() >= since && memoryKill(e)) { kills++; lastKill = Math.max(lastKill, e.getTimestamp()); }
            }
            if (lastGame == null) l.add(new Readiness.Check(Tx.s(R.string.ready_last_game_exit), Readiness.Status.INFO, Tx.s(R.string.ready_no_game_has_run_yet), null));
            else {
                CharSequence when = DateUtils.getRelativeTimeSpanString(lastGame.getTimestamp(), System.currentTimeMillis(), DateUtils.MINUTE_IN_MILLIS);
                int why = lastGame.getReason();
                boolean normal = why == ApplicationExitInfo.REASON_EXIT_SELF || why == ApplicationExitInfo.REASON_USER_REQUESTED || why == ApplicationExitInfo.REASON_USER_STOPPED;
                String what = memoryKill(lastGame) ? Tx.s(R.string.ready_stopped_by_android_for_memory) : why == ApplicationExitInfo.REASON_CRASH || why == ApplicationExitInfo.REASON_CRASH_NATIVE ? Tx.s(R.string.ready_game_crashed)
                        : why == ApplicationExitInfo.REASON_ANR ? Tx.s(R.string.ready_stopped_responding) : normal ? Tx.s(R.string.ready_ended_normally) : Tx.s(R.string.ready_exit_other, exitName(why));
                String desc = lastGame.getDescription();
                l.add(new Readiness.Check(Tx.s(R.string.ready_last_game_exit), normal ? Readiness.Status.PASS : Readiness.Status.WARNING, what + " · " + when + (desc != null && !desc.isEmpty() && !normal ? " (" + desc + ")" : "")
                        + (normal ? "." : Tx.s(R.string.ready_settings_share_log_sends_its)), null));
            }
            if (kills > 0) l.add(new Readiness.Check(Tx.s(R.string.ready_memory_kills), Readiness.Status.WARNING, Tx.s(R.string.ready_stopped_for_memory_in_the,
                    kills, DateUtils.getRelativeTimeSpanString(lastKill, System.currentTimeMillis(), DateUtils.MINUTE_IN_MILLIS)), null));
            else l.add(new Readiness.Check(Tx.s(R.string.ready_memory_kills), Readiness.Status.PASS, Tx.s(R.string.ready_none_in_the_last_7), null));
        } catch (RuntimeException e) { /* not available on this phone: left out */ }
        if (App.testApp()) {   // the test app's switches (env.txt): a report says which were on
            File env = new File(c.getExternalFilesDir(null), "env.txt");
            List<String> keys = new ArrayList<>();
            try {
                if (env.isFile()) for (String kv : RendererEnv.envLines(new String(Files.readAllBytes(env.toPath()), StandardCharsets.UTF_8))) keys.add(kv.substring(0, kv.indexOf('=')).trim());
            } catch (IOException | SecurityException e) { keys.add("(env.txt unreadable)"); }
            l.add(new Readiness.Check(Tx.s(R.string.ready_diagnostic_switches), Readiness.Status.INFO, keys.isEmpty() ? Tx.s(R.string.ready_none_in_env_txt) : Tx.s(R.string.ready_on_in_env_txt) + String.join(", ", keys) + ".", null));
        }
        return l;
    }

    /** An end for memory: Android's low-memory reason, or a kill whose description names the low-memory killer (phones without the reason report a signal) */
    private static boolean memoryKill(ApplicationExitInfo e) {
        return ExitNotice.memoryKill(e.getReason(), e.getStatus(), e.getDescription());
    }

    private static String exitName(int reason) {
        switch (reason) {
            case ApplicationExitInfo.REASON_SIGNALED: return Tx.s(R.string.ready_a_signal);
            case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE: return Tx.s(R.string.ready_too_many_resources);
            case ApplicationExitInfo.REASON_FREEZER: return Tx.s(R.string.ready_frozen_in_the_background);
            case ApplicationExitInfo.REASON_PERMISSION_CHANGE: return Tx.s(R.string.ready_a_permission_change);
            case ApplicationExitInfo.REASON_DEPENDENCY_DIED: return Tx.s(R.string.ready_a_dependency_ended);
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE: return Tx.s(R.string.ready_start_failed);
            default: return Tx.s(R.string.ready_exit_reason, reason);
        }
    }

    /** The host and the driver live in this process: leaving ends it, so the next check opens the driver picked then */
    private void leave() {
        finish();
        ui.postDelayed(() -> Process.killProcess(Process.myPid()), 300);
    }

    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() { leave(); }
}
