package dev.nxnative.android.updates;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.ReportService;
import dev.nxnative.android.base.BuildKind;
import dev.nxnative.android.base.ExitNotice;
import dev.nxnative.android.base.LogDigest;
import dev.nxnative.android.base.Logs;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.base.Words;
import dev.nxnative.android.formats.Streams;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.settings.FixFinder;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.RendererEnv;
import dev.nxnative.android.ui.PadFocus;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.text.SpannableString;
import android.text.Spanned;
import android.text.style.RelativeSizeSpan;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * How the game's process ended, told to the player (platform/android/README.md, "When the game stops unexpectedly"). The game's process keeps the run's exit record,
 * &lt;app files&gt;/last-exit.txt (ExitNotice has its keys): written at the start, "state=stopped" appended on Stop, "state=java" by the uncaught-exception handler
 * installed here, "state=native" by nxlaunch.c's signal handler (NX_EXIT_RECORD), "state=host_exit" when the host returns. The launcher reads it when it comes to the
 * front, and every 2 s while it shows and the record says a game is running (so a game that dies while the launcher shows is noticed at once); once the game's process is
 * gone it adds Android's ApplicationExitInfo for that process and the end of the run's log, and shows "The game stopped unexpectedly" with the cause, Share log and OK,
 * once per exit. LogDigest reads the end of that log with tools/log_digest.py's rules: the notice adds the likely cause and "What it means"
 * (the rule's doc) when a rule matched, and Share log sends the digest's text beside the log.
 */
public final class ExitWatch {
    private ExitWatch() {}

    public static File record(Context c) { return new File(c.getFilesDir(), "last-exit.txt"); }

    private static void append(File f, String text) {
        try (FileOutputStream o = new FileOutputStream(f, true)) { o.write(text.getBytes(StandardCharsets.UTF_8)); }
        catch (IOException ignored) { /* no record: no notice */ }
    }

    public static Map<String, String> read(Context c) {
        File f = record(c);
        try { return ExitNotice.parse(f.isFile() ? new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8) : null); }
        catch (IOException e) { return ExitNotice.parse(null); }
    }

    // ---- The game's process ----
    private static volatile File recordFile, runLog, logDir;
    private static volatile String runId, runName, runKey;
    private static volatile boolean owned;   // this process wrote the record (a screen restored into a new process did not)

    /** Install the handler before loading the host. Only a process starting a game takes ownership of the record. */
    public static String game(Context c, String id, String name, boolean starting) {
        recordFile = record(c);
        logDir = LogProvider.dir(c);
        runId = id; runName = name;
        Thread.UncaughtExceptionHandler prev = Thread.getDefaultUncaughtExceptionHandler();
        if (!(prev instanceof OnCrash)) Thread.setDefaultUncaughtExceptionHandler(new OnCrash(prev));
        if (starting && !owned) begin();
        return runKey;
    }

    private static synchronized void begin() {
        if (stopping.get()) return;   // Back before the file worker opened the record
        String pid = Integer.toString(android.os.Process.myPid()), start = Long.toString(System.currentTimeMillis());
        runKey = ExitNotice.runKey(pid, start);
        owned = true;
        try {
            Files.write(recordFile.toPath(), ("v=1\ntitle=" + runId + "\nname=" + oneLine(runName) + "\npid=" + pid + "\nstart=" + start
                    + "\nstate=running\n").getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) { /* no record: no notice */ }
    }

    private static String oneLine(String s) { return String.valueOf(s).replace('\n', ' '); }

    /** The run's log (GameActivity.start) */
    public static void log(File log) {
        runLog = log;
        if (owned) append(recordFile, "log=" + log.getName() + "\n");
    }

    /** Keep the run's choice even when env.txt is gone by the time Android reports the exit. */
    public static void softTextures() { if (owned) append(recordFile, "soft_textures=1\n"); }

    /** The run plays the game's first version, without an update (ExitNotice.updateTip) */
    public static void baseOnly() { if (owned) append(recordFile, "base_only=1\n"); }

    /** The player stopped the game (Stop, Back at a start that cannot go on, the game's screen gone for good): no notice. Written once per process */
    private static final AtomicBoolean stopping = new AtomicBoolean();
    private static final CompletableFuture<Void> recorded = new CompletableFuture<>();

    private static synchronized void recordStop() {
        if (owned && recordFile != null) append(recordFile, "state=stopped\n");
    }

    public static CompletableFuture<Void> stopped() {
        if (stopping.compareAndSet(false, true)) {
            new Thread(() -> {
                try {
                    recordStop();
                    Native.stopping();   // may wait for a compiler writing the unfinished-shader record
                } finally { recorded.complete(null); }
            }, "end-record").start();
        }
        return recorded;
    }

    private static void shown(Context c, Map<String, String> rec) {
        append(record(c), ExitNotice.shownKey(rec) + "=1\n");
    }

    /** An uncaught exception on any thread of the game's process: its trace into the run's log ([RED] crash: lines; a log of its own when none was started) and the
     *  record, then the handler before (Android's: logcat's crash buffer, the process ends) */
    private static final class OnCrash implements Thread.UncaughtExceptionHandler {
        private final Thread.UncaughtExceptionHandler prev;
        private final AtomicBoolean once = new AtomicBoolean();
        OnCrash(Thread.UncaughtExceptionHandler prev) { this.prev = prev; }

        @Override public void uncaughtException(Thread t, Throwable e) {
            try {
                if (once.compareAndSet(false, true) && recordFile != null) {
                    if (!owned) begin();
                    StringWriter w = new StringWriter();
                    e.printStackTrace(new PrintWriter(w));
                    File log = runLog;
                    if (log == null) {
                        log = new File(logDir, runId + "-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()) + ".log");
                        append(log, "[nxlaunch] build " + BuildConfig.VERSION_NAME + BuildKind.logNote(Prefs.buildKind()) + " (" + BuildConfig.NX_COMMIT + "): the game process crashed before its log started\n");
                        append(recordFile, "log=" + log.getName() + "\n");
                    }
                    // The digest recognises this log header in every app language.
                    append(log, Words.english(() -> ExitNotice.crashBlock(t.getName(), w.toString(), 60)));
                    append(recordFile, "state=java\nexception=" + ExitNotice.exceptionLine(e.getClass().getName(), e.getMessage()) + "\nthread=" + oneLine(t.getName()) + "\n");
                }
            } catch (Throwable ignored) {
                // nothing more can be written: the process ends as before
            } finally {
                if (prev != null) prev.uncaughtException(t, e);
                else { android.os.Process.killProcess(android.os.Process.myPid()); System.exit(10); }
            }
        }
    }

    /** DM_TEST_CRASH=java (the test app only, GameActivity.start): an exception on the main thread 10 s after the start */
    public static void testCrash(Handler ui) {
        ui.postDelayed(() -> { throw new IllegalStateException("DM_TEST_CRASH=java: a test crash on purpose"); }, 10000);
    }

    // ---- Android's side and the cause ----
    /** The game's process with this pid still runs */
    public static boolean alive(Context c, int pid) {
        ActivityManager am = c.getSystemService(ActivityManager.class);
        List<ActivityManager.RunningAppProcessInfo> l = am == null ? null : am.getRunningAppProcesses();
        if (l != null) for (ActivityManager.RunningAppProcessInfo p : l) if (p.pid == pid && p.processName != null && p.processName.endsWith(":game")) return true;
        return false;
    }

    /** Android's record of how the process with this pid ended, or null */
    static ApplicationExitInfo exitInfo(Context c, int pid, long start) {
        ActivityManager am = c.getSystemService(ActivityManager.class);
        if (am == null || pid <= 0 || start <= 0) return null;
        try {
            for (ApplicationExitInfo e : am.getHistoricalProcessExitReasons(c.getPackageName(), pid, 4))
                if (e.getProcessName() != null && e.getProcessName().endsWith(":game") && e.getTimestamp() >= start) return e;
        } catch (RuntimeException ignored) { /* not available: the record alone */ }
        return null;
    }

    /** What Android itself says about the end: its words, its finer reason, the importance and memory it saw, and the code its trace names. "" without anything */
    static String androidFacts(ApplicationExitInfo e) {
        if (e == null) return "";
        Matcher sub = Pattern.compile("subreason=\\d+ \\(([A-Z ]+)\\)").matcher(e.toString());   // no getter
        String facts = "[android] exit reason=" + e.getReason() + (sub.find() ? " subreason=" + sub.group(1).replace(' ', '-') : "")
                + " importance=" + e.getImportance() + " pssMiB=" + (e.getPss() >> 10)
                + (e.getDescription() == null ? "" : " description=" + ExitTrace.reason(e.getDescription())) + "\n";
        boolean crash = e.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE;
        if (!crash && e.getReason() != ApplicationExitInfo.REASON_ANR) return facts;
        try (InputStream in = e.getTraceInputStream()) {
            if (in == null) return facts + "[android] no trace\n";
            byte[] trace = Streams.readUpTo(in, TRACE_BYTES);
            return facts + (crash ? ExitTrace.nativeCrash(trace) : ExitTrace.notResponding(new String(trace, StandardCharsets.UTF_8)));
        } catch (IOException | RuntimeException x) { return facts + "[android] trace not readable\n"; }
    }
    private static final int TRACE_BYTES = 8 << 20;

    public static File logOf(Context c, Map<String, String> rec) {
        String n = rec.get("log");
        if (n == null || n.contains("/")) return null;
        File f = new File(LogProvider.dir(c), n);
        return f.isFile() ? f : null;
    }

    private static long num(String s) { try { return Long.parseLong(s); } catch (RuntimeException e) { return -1; } }

    /** A run's end as the notice tells it: the cause sentence and Android's exit info it came from (reason ExitNotice.NONE without one) */
    public static final class End {
        public final String why, desc;
        public final int reason, status;
        final boolean background;
        final long rssKb;
        End(String why, int reason, int status, String desc, boolean background, long rssKb) {
            this.why = why;
            this.reason = reason;
            this.status = status;
            this.desc = desc;
            this.background = background;
            this.rssKb = rssKb;
        }
    }

    /** The record's end, or null (nothing to tell, or the process still runs). waitForAndroid: a run the app did not see end has no cause until Android has its exit info */
    static End end(Context c, Map<String, String> rec, boolean waitForAndroid) {
        if (!ExitNotice.pending(rec)) return null;
        int pid = (int) num(rec.get("pid"));
        if (pid == android.os.Process.myPid() || pid > 0 && alive(c, pid)) return null;
        ApplicationExitInfo e = exitInfo(c, pid, num(rec.get("start")));
        if (e == null && waitForAndroid && !ExitNotice.selfExplained(rec)) return null;
        boolean bg = e != null && e.getImportance() > ActivityManager.RunningAppProcessInfo.IMPORTANCE_VISIBLE;
        int reason = e == null ? ExitNotice.NONE : e.getReason(), status = e == null ? 0 : e.getStatus();
        String desc = e == null ? null : e.getDescription();
        String why = ExitNotice.cause(rec, reason, status, desc, bg, Logs.tail(logOf(c, rec), ExitNotice.LOG_TAIL));
        if (why != null && !bg && ExitNotice.memoryKill(reason, status, desc)) Prefs.memoryKilled(c, rec.get("title"), ExitNotice.runKey(rec.get("pid"), rec.get("start")));   // its next start has RAM saver on, unless the player chose
        return why == null ? null : new End(why, reason, status, desc, bg, e == null ? 0 : e.getRss());
    }

    /** The record's cause sentence, or null (as end) */
    static String cause(Context c, Map<String, String> rec, boolean waitForAndroid) {
        End e = end(c, rec, waitForAndroid);
        return e == null ? null : e.why;
    }

    // ---- The log's digest (LogDigest, with tools/log_rules.tsv and log_noise.tsv from the APK's assets) ----
    private static List<LogDigest.Row> rules, noise;

    static synchronized LogDigest newDigest(Context c) throws IOException {
        if (rules == null || noise == null) {
            rules = LogDigest.rules(asset(c, LogDigest.RULES_ASSET));
            noise = LogDigest.noise(asset(c, LogDigest.NOISE_ASSET));
        }
        return new LogDigest(rules, noise);
    }

    private static String asset(Context c, String name) throws IOException {
        try (InputStream in = c.getAssets().open(name); ByteArrayOutputStream o = new ByteArrayOutputStream()) {
            byte[] b = new byte[16384];
            for (int k; (k = in.read(b)) > 0; ) o.write(b, 0, k);
            return o.toString("UTF-8");
        }
    }

    /** The digest of the run's log for this end, its text written beside the log (<log name without .log>.digest.txt, for Share log); null when it cannot be made */
    static LogDigest.Verdict digest(Context c, File log, Map<String, String> rec, End end) {
        if (log == null) return null;
        try {
            LogDigest d = newDigest(c);
            d.readTail(log, LogDigest.TAIL_BYTES);
            LogDigest.Verdict v = d.verdict(rec, end.reason, end.status, end.desc, end.background);
            d.save(v, digestOf(log));
            return v;
        } catch (IOException | RuntimeException e) {
            return null;   // no digest: the notice keeps its sentence
        }
    }

    /** The digest file beside a run's log */
    public static File digestOf(File log) { return new File(log.getParentFile(), log.getName().replaceFirst("\\.log$", "") + LogProvider.DIGEST); }

    // ---- The launcher ----
    private static final Handler UI = new Handler(Looper.getMainLooper());
    private static Runnable poll;
    private static int waits;
    private static AlertDialog showing;
    private static boolean digesting;   // a notice's digest is being made (off the main thread): no second check meanwhile

    /** Android can restore a secondary Activity into a new :game process after the actual game dies.
     * Only GameActivity starts a run record; the replacement's PID cannot keep the packer paused. */
    public static boolean gameRunning(Context c) {
        android.app.ActivityManager am = (android.app.ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        List<android.app.ActivityManager.RunningAppProcessInfo> ps = am == null ? null : am.getRunningAppProcesses();
        if (ps != null) for (android.app.ActivityManager.RunningAppProcessInfo p : ps) {
            if ((c.getPackageName() + ":game").equals(p.processName)) {
                java.util.Map<String, String> run = read(c);
                // stopped: the game may still finish a save, and holds its memory until its process is gone
                return Integer.toString(p.pid).equals(run.get("pid")) && ("running".equals(run.get("state")) || "stopped".equals(run.get("state")));
            }
        }
        return false;
    }

    /** MainActivity.onResume: a check now, and every 2 s while it shows and a game runs */
    public static void resume(HomeScreen a) {
        pause();
        waits = 0;
        poll = new Runnable() {
            @Override public void run() {
                if (a.isFinishing() || a.isDestroyed()) return;
                if (check(a)) UI.postDelayed(this, 2000);
            }
        };
        UI.post(poll);
    }

    public static void pause() {
        if (poll != null) UI.removeCallbacks(poll);
        poll = null;
    }

    /** One check; true: look again later (a game runs, or its end is not known to Android yet) */
    private static boolean check(HomeScreen a) {
        if (showing != null && showing.isShowing() || digesting) return false;
        Map<String, String> rec = read(a);
        if (!ExitNotice.pending(rec)) return false;
        int pid = (int) num(rec.get("pid"));
        if (pid > 0 && alive(a, pid)) return true;   // still running
        // Gone: Android writes its exit info as the process dies; a run the app did not see end waits for it up to about 6 s, then is told without it
        boolean wait = waits++ < 3;
        End end = end(a, rec, wait);
        if (end != null) { show(a, rec, end); return false; }
        if (wait) return true;
        shown(a, rec);   // nothing to tell (the player swiped it away, an update, the game's own exit): not read again
        return false;
    }

    /** The notice, once the log's digest is made on a thread of its own (the end of a log of many MB is read): its likely cause and doc link when a rule matched.
     *  Marked shown only when it shows (a launcher gone meanwhile tells it at its next resume) */
    private static void show(HomeScreen a, Map<String, String> rec, End end) {
        File log = logOf(a, rec);
        digesting = true;
        new Thread(() -> {
            LogDigest.Verdict v = digest(a, log, rec, end);
            // Check the next launch's files off the UI thread. Keep this result in memory only.
            String id = rec.get("title");
            if (v != null && v.kind.equals("driver_lost")) Prefs.gpuLost(a, id);
            boolean killed = ExitNotice.memoryKill(end.reason, end.status, end.desc);
            FixFinder.Advice advice = FixFinder.advice(killed, end.background, v == null ? null : v.kind);
            String tip = advice == FixFinder.Advice.MEMORY && id != null ? FixOffer.memoryTip(a, id) : "";
            boolean offer = advice != FixFinder.Advice.NONE && tip.isEmpty();
            if (offer && v != null && id != null && !"1".equals(rec.get("soft_textures"))) {
                String key = FixFinder.key(v.rule, v.kind);
                for (FixFinder.Fix f : FixOffer.fixes(a)) {
                    if (!f.rule.equals(key) || !f.name.equals("DM_VK_TEX_SOFT")) continue;
                    if (Prefs.softOfferBlocked(id, Prefs.ramSaverLevel(a, id), RendererEnv.lines(a, id)))
                        rec.put("soft_blocked", "1");
                    break;
                }
            }
            UI.post(() -> {
                digesting = false;
                if (a.isFinishing() || a.isDestroyed()) return;
                shown(a, rec);
                ReportService.automatic(a, log, rec, end);
                File dg = log == null ? null : digestOf(log);
                String url = v == null ? null : v.docUrl();
                String likely = LogDigest.likely(v, end.why);
                FixFinder.Fix fix = offer ? FixOffer.find(a, v, rec) : null;
                AlertDialog.Builder b = new PadFocus.Builder(a).setTitle(ExitNotice.TITLE()).setMessage(ExitNotice.message(rec.get("name"), end.why, likely, log != null) + tip + ExitNotice.updateTip(rec, end.why))
                        .setPositiveButton(android.R.string.ok, null);
                android.widget.LinearLayout actions = FixOffer.add(a, b, fix, rec);
                ReportUi.of(a).crash(b, actions, log, rec, end);
                if (log != null) b.setNeutralButton(Tx.s(R.string.common_share_log), (d, w) -> a.shareLog(log, dg != null && dg.isFile() ? dg : null));
                if (v != null && v.rule != null) {
                    b.setNegativeButton(Tx.s(R.string.err_what_it_means), (d, w) -> {
                        CharSequence msg = ExitNotice.meaningMessage(v.meaning, v.cause);
                        if (v.cause != null && !v.cause.isEmpty() && v.meaning != null && !v.meaning.isEmpty()) {
                            SpannableString ss = new SpannableString(msg);
                            int start = v.meaning.length() + 2;
                            if (start < ss.length()) {
                                ss.setSpan(new RelativeSizeSpan(0.85f), start, ss.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
                                msg = ss;
                            }
                        }
                        AlertDialog.Builder mb = new PadFocus.Builder(a).setTitle(ExitNotice.MEANING_TITLE()).setMessage(msg)
                                .setPositiveButton(android.R.string.ok, null);
                        FixOffer.add(a, mb, fix, rec);
                        if (url != null) mb.setNegativeButton(Tx.s(R.string.err_more_details), (d2, w2) -> a.openLink(url));
                        showing = mb.show();
                    });
                }
                showing = b.show();
            });
        }, "exit-digest").start();
    }

    /** The restored screen takes the launcher's place for this exit, including automatic reporting. */
    public static End restoredExit(Activity a, File log, Map<String, String> rec) {
        End end = end(a, rec, false);
        if (ExitNotice.pending(rec)) {
            shown(a, rec);
            ReportService.automatic(a, log, rec, end);
        }
        return end;
    }
}
