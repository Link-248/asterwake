package dev.nxnative.android.updates;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.base.ExitNotice;
import dev.nxnative.android.devices.ReadinessActivity;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.DumpCheck;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.Users;
import dev.nxnative.android.settings.GpuDriver;
import dev.nxnative.android.settings.Prefs;

import android.app.ApplicationExitInfo;
import android.app.ActivityManager;
import android.content.Context;
import android.os.Build;

import dev.nxnative.android.updates.ReportEvidence.Source;

import java.io.File;
import java.io.IOException;
import java.util.Collections;
import java.util.Map;

/** Only the run log, or the selected Prepare step and its checkpoint. Called off the UI thread. */
public final class Reports {
    private Reports() {}

    public static boolean enabled() {
        return !BuildConfig.NX_REPORT_URL.isEmpty() && BuildConfig.VERSION_NAME.matches("2\\.\\d{1,3}\\.\\d{1,5}(?:-preview)?");
    }

    private static ReportLog filter(Context c) {
        ReportLog f = new ReportLog();
        for (Users.User u : Users.list(c)) {
            f.hide(u.name);
            String encoded = Users.pct(u.name);
            if (!encoded.equals(u.name)) f.hide(encoded);
            f.hide(u.uid);
        }
        return f;
    }

    private static String build(String id) {
        return id != null && id.matches("[a-fA-F0-9]{16,64}") ? id.substring(0, 16) : "unknown";
    }

    private static String chains() {
        return "vk=" + BuildConfig.NX_DMSH_VK_CHAIN
                + " abi=" + BuildConfig.NX_DMSH_VK_ABI;
    }

    /** Capture at start. Never infer these from the installed pack after an update. */
    public static String launch(Pack pack, String format, boolean generated) {
        return "run version=" + pack.version + " main=" + build(BuildCheck.builds(pack).get("main"))
                + " program=" + pack.program + " input=" + format + " generated=" + generated
                + " dlc=" + pack.aoc.size() + " " + chains();
    }

    private static String reporter() {
        return "[report] Asterwake " + BuildConfig.VERSION_NAME + " (" + BuildConfig.NX_COMMIT
                + ") code=" + BuildConfig.VERSION_CODE + " engine=" + BuildConfig.NX_PACK_ENGINE + " " + chains()
                + " cpuCount=" + Runtime.getRuntime().availableProcessors();
    }

    // Use only names bundled with this APK, even if the game runs on the generic host.
    // A generated profile or a player's renamed card can contain a personal filename.
    private static String gameName(String title) {
        for (Profile p : Profile.all()) if (p.titleId.equals(title)) return p.name;
        return title;
    }

    private static ReportData report(Context c, ReportLog f, String title, String what, String log,
                                     String digest, String end, boolean auto) {
        String game = gameName(title);
        String driver = ReportEvidence.driver(log);
        if (driver.isEmpty()) {
            GpuDriver.Info selected = title.isEmpty() ? GpuDriver.selected(c) : GpuDriver.selected(c, title);
            driver = "Current selection: " + (selected == null ? "system" : selected.label());
        }
        return new ReportData(f, title, game, what, log, digest, end, Build.MANUFACTURER + " " + Build.MODEL,
                Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL, Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + ")",
                driver, (int) Math.round(ReadinessActivity.ramGib(c) * 1024),
                title.isEmpty() ? 0 : Math.max(0, Prefs.playedMs(c, title) / 1000), BuildConfig.VERSION_NAME, auto);
    }

    static ReportData newest(Context c, String title) throws IOException {
        File log = ReportLog.newest(LogProvider.dir(c), title);
        if (log == null) throw new IOException();
        Map<String, String> rec = ExitWatch.read(c);
        if (!ReportEvidence.matches(rec, log)) rec = Collections.emptyMap();
        int pid = ExitNotice.runningPid(rec, rec.get("title"));
        Source source = pid > 0 && ExitWatch.alive(c, pid) ? Source.IN_GAME : Source.PREVIOUS;
        return game(c, log, rec, null, source, null);
    }

    public static boolean validTitle(String title) {
        return title != null && title.matches("[0-9A-F]{16}");
    }

    // A failed start may precede creation of the run log. Never borrow an older run for that title.
    static ReportData current(Context c, String title, String failure) throws IOException {
        if (!validTitle(title)) throw new IOException();
        Map<String, String> rec = ExitWatch.read(c);
        if (!title.equals(rec.get("title")) || number(rec.get("pid")) != android.os.Process.myPid()) {
            if (failure == null) throw new IOException();
            rec = Collections.singletonMap("title", title);
        }
        return game(c, ExitWatch.logOf(c, rec), rec, null, failure == null ? Source.IN_GAME : Source.START_ERROR, failure);
    }

    public static ReportData game(Context c, File log, Map<String, String> rec, ExitWatch.End end, Source source) throws IOException {
        return game(c, log, rec, end, source, null);
    }

    private static ReportData game(Context c, File log, Map<String, String> rec, ExitWatch.End end, Source source,
                                   String failure) throws IOException {
        boolean auto = source == Source.AUTOMATIC;
        if (source != Source.PREVIOUS && !ReportEvidence.matches(rec, log)) log = null;
        if (auto && (log == null || end == null)) throw new IOException();
        if (log != null && log.getName().length() < 16) throw new IOException();
        String title = log == null ? rec.get("title") : log.getName().substring(0, 16);
        if (!validTitle(title)) throw new IOException();
        ReportLog f = filter(c);
        if (!gameName(title).equals(rec.get("name"))) f.hide(rec.get("name"));
        String run = log == null ? "[report] No run log available: " + ReportEvidence.noLog(rec, ExitWatch.logOf(c, rec)) : f.game(LogProvider.dir(c), log, title);
        if (auto && run.isEmpty()) throw new IOException();
        if (failure != null) run = "[report] Start failed: " + f.field(failure, 1024) + "\n" + run;
        long start = number(rec.get("start"));
        int reason = end == null ? ExitNotice.NONE : end.reason;
        int status = end == null ? 0 : end.status;
        long rssKb = end == null ? 0 : end.rssKb;
        String desc = end == null ? "" : end.desc;
        boolean bg = end != null && end.background;
        // A restored screen can report a run whose exit the launcher has already shown.
        ApplicationExitInfo info = null;
        if (source != Source.IN_GAME && source != Source.START_ERROR && start > 0 && number(rec.get("pid")) != android.os.Process.myPid()) {
            info = ExitWatch.exitInfo(c, (int) number(rec.get("pid")), start);
            if (end == null && info != null) {
                reason = info.getReason();
                status = info.getStatus();
                rssKb = info.getRss();
                desc = info.getDescription();
                bg = info.getImportance() > ActivityManager.RunningAppProcessInfo.IMPORTANCE_VISIBLE;
            }
        }
        String state = rec.getOrDefault("state", "unknown");
        String exit = "[report] exit state=" + state + " rc=" + rec.getOrDefault("rc", "-")
                + ReportEvidence.exitDetails(rec)
                + (reason == ExitNotice.NONE ? "" : " androidReason=" + reason + " status=" + status + " background=" + bg)
                + ReportEvidence.sampledRss(rssKb)
                + (log != null && start > 0 && log.lastModified() >= start ? " loggedSeconds=" + (log.lastModified() - start) / 1000 : "");
        String head = f.clean(reporter() + "\n" + exit) + "\n", android = f.clean(ExitWatch.androidFacts(info));
        String text = ReportLog.snapshot(head + run);
        ReportEvidence.Game game = ReportEvidence.game(ExitWatch.newDigest(c), title, text, rec, reason, status, desc, bg, source);
        // Android's lines join after the verdict, whose rules read only what the game and the app wrote
        if (!android.isEmpty()) text = ReportLog.snapshot(head + android + "\n" + run);
        return report(c, f, title, "game", text, android.isEmpty() ? game.digest : ReportLog.limit(android, 700) + "\n" + game.digest, game.end, auto);
    }

    private static long number(String value) {
        try { return Long.parseLong(value); } catch (NumberFormatException e) { return -1; }
    }

    /** Only an unambiguous exit of our compiler during the lost connection can explain that disconnect. */
    private static ApplicationExitInfo compilerExit(Context c, long from, long to) {
        if (from <= 0 || to < from) return null;
        try {
            ActivityManager am = c.getSystemService(ActivityManager.class);
            if (am == null) return null;
            String name = c.getPackageName() + ":gpu_prepare";
            ApplicationExitInfo match = null;
            for (ApplicationExitInfo info : am.getHistoricalProcessExitReasons(c.getPackageName(), 0, 0)) {
                if (!name.equals(info.getProcessName()) || info.getTimestamp() < from || info.getTimestamp() > to) continue;
                if (match != null) return null;
                match = info;
            }
            return match;
        } catch (RuntimeException ignored) { return null; }   // history is optional
    }

    private static String compilerLoss(Context c, Job job) {
        long start = job.gpuLossStart();
        if (start <= 0) return "";
        ApplicationExitInfo exit = compilerExit(c, start, job.gpuLossEnd());
        return exit == null ? ReportEvidence.gpuExit(ExitNotice.NONE, 0, 0)
                : ReportEvidence.gpuExit(exit.getReason(), exit.getStatus(), exit.getRss());
    }

    // Use the same volume probe as preflight. A failed read must not look like a full volume.
    private static String freeMiB(File dir) {
        DumpCheck.Result space = new DumpCheck.Result();
        if (!dir.isAbsolute() || DumpCheck.room(space, false, dir) != null) return "unknown";
        return Long.toString(space.free >> 20);
    }

    static ReportData prepare(Context c, Job job) throws IOException {
        ReportLog f = filter(c);
        String title = job.titleId();
        if (!title.matches("[A-F0-9]{16}")) throw new IOException();
        File work = DumpCheck.workOf(job.dump(), title);
        String key = job.buildKey();
        if (key != null && key.matches("[0-9]+-[0-9a-f]{64}") && !work.getName().equals(key)) work = new File(work, key);
        if (!Job.fileOf(work).equals(job.file) || !work.equals(job.work())) throw new IOException();
        String step = job.gpuPhase() ? "gpu" : Job.STEPS[job.current()];
        String state = job.state();
        String end = step + " " + state;
        String facts = reporter() + "\n[report] Prepare " + end + " input=" + (Nup.isNup(job.dump()) ? "package" : "folder")
                + " preflightMinMiB=" + (DumpCheck.NEED_BYTES >> 20) + " freeWorkMiB=" + freeMiB(work)
                + " freePackMiB=" + freeMiB(job.pack()) + " freeAppMiB=" + freeMiB(c.getFilesDir())
                + (job.gpuPhase() ? compilerLoss(c, job) : "") + "\n" + job.diagnostics();
        // Android can expose the same private storage at /data/user/0 and /data/data.
        // Resolve only the app root. The work folder and every log component must still be link-free.
        File dir = job.dir();
        File root = c.getDataDir();
        if (dir.toPath().startsWith(root.toPath())) {
            dir = root.toPath().toRealPath().resolve(root.toPath().relativize(dir.toPath())).toFile();
        }
        String text = ReportLog.snapshot(f.prepareText(facts) + f.prepareLogs(dir, step, job.logWindow(), "running".equals(state)));
        return report(c, f, title, "prepare", text, ReportEvidence.prepare(text), end, false);
    }

    /** Prepare can fail before a job, title ID or step log exists. */
    static ReportData beforeJob(Context c, DumpCheck.Result r, String phase, String message, String detail) throws IOException {
        ReportLog f = filter(c);
        String title = r.titleId != null && r.titleId.matches("[A-F0-9]{16}") ? r.titleId : "";
        String end = phase + " failed";
        String text = ReportLog.snapshot(f.prepareText(reporter() + "\n[report] Prepare " + end
                + (r.dump == null ? "" : " input=" + (Nup.isNup(r.dump) ? "package" : "folder"))
                + " version=" + r.version + " program=" + r.program + " main=" + build(r.buildIds.get("main"))
                + " dlc=" + r.dlc + " otherBuild=" + r.otherBuild + " preflightMinMiB=" + (DumpCheck.NEED_BYTES >> 20)
                + " freeMiB=" + (r.free == Long.MAX_VALUE ? "unknown" : Long.toString(r.free >> 20))
                + "\n" + message + (detail == null ? "" : "\n" + detail)));
        return report(c, f, title, "prepare", text, ReportEvidence.prepare(text), end, false);
    }
}
