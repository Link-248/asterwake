package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.devices.ReadinessActivity;
import dev.nxnative.android.settings.GpuDriver;
import dev.nxnative.android.settings.MesaGl;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Readiness;
import dev.nxnative.android.settings.Recommend;
import dev.nxnative.android.settings.RendererEnv;
import dev.nxnative.android.settings.ThorProfile;
import dev.nxnative.android.ui.PadFocus;

import android.app.AlertDialog;
import android.os.Build;
import android.os.Handler;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

public final class ReadinessHold {
    private final GameActivity act;
    private final Handler ui;
    private final PrepareOverlay hud;
    private final GameEnv settings;

    public ReadinessHold(GameActivity act, Handler ui, PrepareOverlay hud, GameEnv settings) {
        this.act = act;
        this.ui = ui;
        this.hud = hud;
        this.settings = settings;
    }

    // ---- The readiness check before the host starts (Readiness.java, platform/android/README.md "Readiness check"): the Vulkan facts of the driver this game starts with, against the
    // host's needs and the game's readiness.tsv. Required items missing: a dialog names them with the GPU and driver, and the player goes back or tries anyway; degraded
    // ones: a notice the player can turn off for this phone and driver. Its one line goes into the game's log after the start ([readiness] ...) ----
    private boolean readinessDone, triedAnyway;
    private int readinessEnv;   // the lines the readiness check ran with (readinessHold), for the log
    private boolean installingThorDriver;
    private String readinessLine;
    private static final long READINESS_WAIT_MS = 8000;

    /** true: the start waits for the check (it calls start() again when the player may go on) */
    public boolean readinessHold(String id) {
        if (readinessDone) return false;
        File files = act.getExternalFilesDir(null);
        if (installingThorDriver) return true;
        if (ThorProfile.needsDriver(act, id) || ThorProfile.staleBundled(act) || MesaGl.missing(act, settings.played(id))) {
            installingThorDriver = true;
            hud.message(Tx.s(R.string.thor_preparing_driver));
            hud.showLog();
            new Thread(() -> {
                try { ThorProfile.ensureForStart(act, id); MesaGl.ensure(act, settings.played(id)); }
                catch (IOException err) {
                    android.util.Log.e("nxnative", "Bundled driver preparation failed", err);
                    ui.post(() -> {
                        if (!act.isFinishing() && !act.isDestroyed()) act.fail(Tx.s(R.string.err_cannot_start_reason, err.getMessage()));
                    });
                    return;
                }
                ui.post(() -> {
                    installingThorDriver = false;
                    if (!act.isFinishing() && !act.isDestroyed()) act.start();
                });
            }, "thor-driver-install").start();
            return true;
        }
        Prefs.pinDriver(act, id);   // a recommended driver stays the one this check probes for the whole start (Prefs.pinDriver)
        // the game's environment as start() will set it (the launcher's settings, then the user's lines, which win), less the paths start() sets: the check makes the
        // process's first Vulkan device, and a driver reads some variables only then (FD_DEV_FEATURES, TU_DEBUG: GitHub #40)
        List<String> genv = new ArrayList<>();
        settings.settingsEnv(id, genv);
        genv.addAll(RendererEnv.lines(act, id));
        GpuDriver.queryWaitEnv(act, id, genv);
        String[] denv = Readiness.gameEnv(genv, RendererEnv.PROTECTED);
        readinessEnv = denv.length;
        probedChoice = probedChoice(denv, id);
        hud.message(Tx.s(R.string.game_name_checking_gpu, act.getIntent().getStringExtra("name")));
        final boolean[] answered = {false};
        Runnable decide = () -> {   // on the UI thread, once: with the facts, or without them after READINESS_WAIT_MS
            if (answered[0] || act.isFinishing()) return;
            answered[0] = true;
            readinessDecide(id, probeFacts);
        };
        new Thread(() -> { probeFacts = Native.readiness(denv); probeDone = true; ui.post(decide); }, "nxreadiness").start();
        ui.postDelayed(() -> { if (!probeDone) probeFacts = "unchecked=the GPU check did not answer in " + READINESS_WAIT_MS / 1000 + " s"; decide.run(); }, READINESS_WAIT_MS);
        return true;
    }
    private volatile String probeFacts;
    private String probedChoice;   // the driver choice the check probes (Recommend.SYSTEM or a folder name), null when a user line picks another: its facts are then not kept

    /** The driver choice the check's environment loads: the launcher's own (Prefs.driverChoice), the system driver for a user line DM_VK_DRIVER=system, else null (Recommend.probedChoice) */
    private String probedChoice(String[] denv, String id) {
        String line = null;
        for (String kv : denv) if (kv.startsWith("DM_VK_DRIVER=")) line = kv;
        GpuDriver.Info i = GpuDriver.selected(act, id);
        String own = i == null ? null : "DM_VK_DRIVER=" + i.dir.getPath();
        return Recommend.probedChoice(line, own, Prefs.driverChoice(act, id));
    }
    private volatile boolean probeDone;

    private void readinessDecide(String id, String vulkan) {
        Profile p = Profile.of(id);
        Map<String, String> f = Readiness.merge(vulkan, ReadinessActivity.ramGib(act), Build.VERSION.SDK_INT);
        if (probedChoice != null) Prefs.rememberFacts(act, probedChoice, vulkan);   // what the recommended settings match on (Recommend), for this driver
        List<Readiness.Check> l = new ArrayList<>();
        Readiness.Check st = Readiness.status(p != null ? p.status : null);
        if (st != null) l.add(st);
        l.addAll(Readiness.evaluate(f, Readiness.parseReqs(p != null ? p.reqs : null)));
        rFacts = f;
        rChecks = l;
        readinessLine = Readiness.summary(id, f, l);
        String report = Readiness.report(ReadinessActivity.header(act, (p != null ? p.name + " " : "") + id + " (start-up check)"), f, l);
        try { Files.write(new File(act.getExternalFilesDir(null), "readiness-" + id + ".txt").toPath(), report.getBytes(StandardCharsets.UTF_8)); } catch (IOException ignored) { /* the screen's report leaves it out */ }
        readinessDone = true;
        List<Readiness.Check> fails = Readiness.of(l, Readiness.Status.FAIL), warns = Readiness.of(l, Readiness.Status.WARNING);
        String gpu = "GPU: " + Readiness.gpu(f) + "\nMemory: " + f.get("ram_gib") + " GiB as Android reports it.";
        // The notice is short (what is missing, by name); Details has each item's sentence, the GPU and Copy report
        List<Readiness.Check> memory = Readiness.memoryShort(l);
        if (!fails.isEmpty()) {
            StringBuilder m = new StringBuilder(Tx.s(R.string.game_missing));
            for (Readiness.Check c : fails) m.append(c.title).append(", ");
            m.setLength(m.length() - 2);
            // Without placed memory maps the GPU sees none of the game's memory: draws are off (vka_draw.c), so the result is certain, not "may"
            boolean placed = false;
            for (Readiness.Check c : fails) placed |= "ext.VK_KHR_map_memory2".equals(c.fact) || "ext.VK_EXT_map_memory_placed".equals(c.fact) || "feature.memoryMapPlaced".equals(c.fact);
            GpuDriver.Info drv = GpuDriver.selected(act, id);
            boolean custom = Readiness.customDriversFit(f);   // the custom drivers are Adreno drivers: no help on another GPU (its reported vendor ID)
            if (placed && drv == null && !custom) m.append(".\n\n").append(Tx.s(R.string.err_gpu_no_placed_maps));
            else if (placed) m.append(".\n\n").append(Tx.s(drv == null ? R.string.err_gpu_driver_black_pick_custom : R.string.err_gpu_driver_black_pick_system, drv == null ? Tx.s(R.string.common_system) : drv.label()));
            else m.append(".\n\n").append(Tx.s(custom ? R.string.err_may_stop_custom_driver : R.string.err_may_stop));
            readinessDialog(Tx.s(R.string.game_not_ready_for_this_game), m.toString(), details(fails, warns, gpu), report, placed ? Tx.s(R.string.game_start_anyway_black_screen) : Tx.s(R.string.prepare_try_anyway_3), null);
        } else if (!memory.isEmpty() && !warnKey(f, memory).equals(Prefs.memoryNotice(act, id))) {   // little memory shuts no game out: a plain notice, until the player hides it for this game
            readinessDialog(Tx.s(R.string.game_memory_notice), Tx.s(R.string.game_memory_short), details(fails, warns, gpu), report, Tx.s(R.string.prepare_start), warnKey(f, memory));
        } else {   // warnings only ("Ready, with limits"): no notice at the start, it stopped every start; the log has the line (readinessLine) and Settings › Readiness check the details
            act.start();
        }
    }

    /** The Details of the start-up notice: each failure and warning with its sentence, then the GPU and memory */
    private static String details(List<Readiness.Check> fails, List<Readiness.Check> warns, String gpu) {
        StringBuilder m = new StringBuilder();
        for (Readiness.Check c : fails) m.append("✕ ").append(c.title).append(": ").append(c.message).append("\n\n");
        for (Readiness.Check c : warns) m.append("! ").append(c.title).append(": ").append(c.message).append("\n\n");
        return m.append(gpu).toString();
    }

    /** What the notice was about (the missing items, the GPU and driver): "Don't show again" holds until one of them changes */
    private static String warnKey(Map<String, String> f, List<Readiness.Check> items) {
        StringBuilder s = new StringBuilder(Readiness.gpu(f));
        for (Readiness.Check c : items) s.append('|').append(c.title);
        return Integer.toHexString(s.toString().hashCode());
    }

    /**
     * The start-up notice, for required items that are missing (Try anyway, Back, Details) or little memory (Start). hideKey: "Don't show this again" is offered and
     * keeps this key (warnKey); null when something other than memory is missing, which no player should start past unseen
     */
    private void readinessDialog(String title, String msg, String details, String report, String go, String hideKey) {
        String id = act.titleId();
        android.widget.CheckBox again = hideKey == null ? null : new android.widget.CheckBox(act);
        AlertDialog.Builder b = new PadFocus.Builder(act).setTitle(title).setCancelable(false).setNeutralButton(Tx.s(R.string.game_details), null);
        if (again == null) b.setMessage(msg);
        else {
            int p = Math.round(20 * act.getResources().getDisplayMetrics().density);
            android.widget.LinearLayout box = new android.widget.LinearLayout(act);
            box.setOrientation(android.widget.LinearLayout.VERTICAL);
            box.setPadding(p, p / 2, p, 0);
            TextView t = new TextView(act);
            t.setText(msg + "\n\n" + Tx.s(R.string.game_details_also_in_readiness));
            t.setTextSize(15);
            box.addView(t);
            again.setText(Tx.s(R.string.game_don_t_show_this_again));
            box.addView(again);
            android.widget.ScrollView sv = new android.widget.ScrollView(act);   // a short screen with several warnings still reaches the box
            sv.addView(box);
            b.setView(sv);
        }
        b.setPositiveButton(go, (d, w) -> {
            if (again != null && again.isChecked()) Prefs.memoryNotice(act, id, hideKey);
            triedAnyway = true;
            act.start();
        });
        b.setNegativeButton(Tx.s(R.string.common_back), (d, w) -> act.end());
        AlertDialog d = b.create();
        // Details opens over the notice and keeps it open; Copy report there keeps Details open
        d.setOnShowListener(x -> d.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(v -> {
            AlertDialog dd = new PadFocus.Builder(act).setTitle(Tx.s(R.string.common_readiness_check)).setMessage(details).setPositiveButton(Tx.s(R.string.common_close), null).setNeutralButton(Tx.s(R.string.common_copy_report), null).create();
            dd.setOnShowListener(y -> dd.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(u -> ReadinessActivity.copy(act, report)));
            dd.show();
        }));
        d.show();
    }

    private Map<String, String> rFacts;
    private List<Readiness.Check> rChecks;

    public String readinessDriverName() {
        return rFacts == null ? null : rFacts.get("driver.name");
    }

    void note() {
        if (readinessLine != null) Native.note(readinessLine + (triedAnyway ? "; the player chose Try anyway" : ""));   // the readiness check (readinessHold)
    }

    void noteEnvironment() {
        if (readinessEnv > 0) Native.note("[nxlaunch] readiness check: ran with the game's " + readinessEnv + " environment lines (all but the paths), set before the GPU driver's first device");
    }
}
