package dev.nxnative.android;

import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.library.PackCheck;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.base.App;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.ComputeProgress;
import dev.nxnative.android.library.DumpCheck;
import dev.nxnative.android.library.DumpLayout;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.GpuCacheLease;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.LayerGuard;
import dev.nxnative.android.library.Outputs;
import dev.nxnative.android.library.PackLock;
import dev.nxnative.android.library.PackPolicy;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.library.Playable;
import dev.nxnative.android.library.PrepareLine;
import dev.nxnative.android.library.PrepareProgress;
import dev.nxnative.android.library.PrepareQueue;
import dev.nxnative.android.library.PrepareText;
import dev.nxnative.android.library.SaveStore;
import dev.nxnative.android.library.ShaderLibs;
import dev.nxnative.android.prepare.GpuPrepareService;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.prepare.PackEngine;
import dev.nxnative.android.prepare.PrepareResumeActivity;
import dev.nxnative.android.prepare.ShaderResults;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.updates.ExitWatch;

import android.app.ActivityManager;
import android.app.Application;
import android.app.ApplicationExitInfo;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ServiceInfo;
import android.os.BatteryManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.PowerManager;
import android.os.Process;
import android.os.RemoteException;
import android.os.SystemClock;
import android.util.AtomicFile;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * The on-device job (ONDEVICE.md "The service and the screen"): a foreground service of type dataSync in its own process (:pack), started by the launcher's
 * "Prepare game". It runs the job's steps in order on one worker thread with a partial wake lock, posts an ongoing notification with the step's progress and a
 * Pause action, and goes on when the app is swiped away. Every change goes to job.json, so a killed process loses at most the step in hand (the translation not even
 * that): START_STICKY brings the service back and it resumes a job that was running; the launcher's Resume does the same after a reboot or a force stop.
 * <ul>
 * <li>Pause (the notification or the launcher): the tool is interrupted (the translation stops after the shader in hand), the job is written paused, the service
 *     stops and leaves a notification with Resume.</li>
 * <li>Battery below 20 % and not charging (PackPolicy): the tool is interrupted, the job waits (paused, wake lock released) and goes on by itself when charging. Each pause and
 *     each going on is a line in the step's log with the thermal status, the thermal headroom and the battery.</li>
 * <li>One of this app's games runs (ExitWatch.gameRunning, looked at twice a second, so also a game started from elsewhere and one whose process died): the tool is interrupted and
 *     the job waits like the battery pause, reason "play", so the game has the memory; it goes on by itself when the game ends. A sticky restart while a game runs does not
 *     count the ended start toward the step's failure (PackPolicy.killCounts), and the service then ends: Home or the game's end (PrepareLine.carryOn) goes on with the job.</li>
 * <li>Android 15+'s 6 hours per 24 hours for dataSync services (onTimeout): paused like Pause, reason "timeout"; the launcher's Resume, once the app is open, goes on, and so
 *     does ChargingPrepare while the phone charges, with this service only bound.</li>
 * </ul>
 * The launcher binds with a Messenger (MSG_REGISTER with replyTo) and gets MSG_STATE messages, data "job" = job.json's text, as the job changes.
 */
public final class PackService extends Service {
    public static final String ACTION_START = "dev.nxnative.android.pack.START", ACTION_PAUSE = "dev.nxnative.android.pack.PAUSE";
    public static final String ACTION_RESUME_QUEUE = "dev.nxnative.android.pack.RESUME_QUEUE", ACTION_CANCEL_QUEUED = "dev.nxnative.android.pack.CANCEL_QUEUED";
    public static final String ACTION_QUEUE_FIRST = "dev.nxnative.android.pack.QUEUE_FIRST";
    public static final String EXTRA_PLAIN_START = "plain_start";
    public static final String EXTRA_AUTOMATIC = "automatic";
    public static final String EXTRA_RESUME_REPLY = "resume_reply";
    public static final String ACTION_GPU_RECHECK = "dev.nxnative.android.pack.GPU_RECHECK", EXTRA_RECHECK_REPLY = "recheck_reply";
    public static final String EXTRA_JOB = "job";
    /** Remove game: whatever prepares this game file or pack stops and leaves the line, the other games go on; EXTRA_DROP_REPLY is answered once nothing of it runs */
    public static final String ACTION_DROP = "dev.nxnative.android.pack.DROP", EXTRA_DUMP = "dump", EXTRA_PACK = "pack", EXTRA_DROP_REPLY = "drop_reply";
    /** ACTION_PAUSE's sender, for the logs (a job paused with reason "user"): notification, launcher or adb; missing = an intent from elsewhere */
    public static final String EXTRA_FROM = "from";
    public static final int MSG_REGISTER = 1, MSG_UNREGISTER = 2, MSG_STATE = 3;
    private static final String TAG = "nxpack", CHANNEL = "pack";
    private static final int NOTE = 1;
    /** Starts of one step the process may not live through before the job fails (Job.start) */
    private static final int MAX_STARTS = 2;
    /** How often the service looks whether one of this app's games runs (PackPolicy "play") */
    private static final long PLAY_POLL_MS = 500;
    /** How long an interrupted tool may take to stop when a game starts. The game waits for its memory (GpuSetup.takeGpuCache) */
    private static final long PLAY_STOP_MS = 5_000;
    /** A tool's "stage: <what it is doing now>" line (Job.stepNote) */
    private static final Pattern STAGE = Pattern.compile("^stage: (.+)$");

    private final List<Messenger> clients = new CopyOnWriteArrayList<>();
    private final Messenger messenger = new Messenger(new Handler(Looper.getMainLooper(), this::handle));
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Object lock = new Object();
    private NotificationManager nm;
    private PowerManager pm;
    private PowerManager.WakeLock wake;
    private static final long WAKE_MS = 7 * 3600_000L;   // one term of the wake lock; policy() renews it while the worker runs
    private PackEngine engine;
    private volatile Job job;
    private volatile Thread worker;
    private boolean gpuRecheckOnly;
    private android.os.ResultReceiver recheckReply;
    private android.os.ResultReceiver dropReply;   // the running job's game is being removed: answered when its worker has ended
    private static volatile PackService live;
    /** A Prepare job is running in this process (the engine takes one tool at a time: LayerService and the job share PackLock, which is what decides) */
    static boolean busy() { PackService s = live; return s != null && s.worker != null && s.worker.isAlive(); }
    private volatile String stopReason;   // user, timeout: the job pauses and the service stops
    private volatile String autoReason;   // battery, play, charger: the job waits and goes on by itself
    private volatile OodleService.Session decoder;
    private java.util.function.Supplier<OodleService.Session> decoderSession;   // used on the split's worker thread

    // Called by embedded Python on the split worker's first decoder request.
    static String openOodle(String modules, String build, int logFd) {
        PackService service = live;
        if (service == null || service.decoderSession == null) return "split is no longer active";
        OodleService.Session previous = service.decoder;
        if (previous != null) {
            // A rejected native split starts the game decoder in a fresh process on the same socket.
            try { if (!previous.finish()) return "archive decoder process did not exit"; } catch (IOException e) { return e.getMessage(); }
        }
        OodleService.Session session = service.decoderSession.get();
        service.decoder = session;
        if (service != live || service.autoReason != null || service.stopReason != null) return "split is no longer active";
        return session.open(modules, build, logFd);
    }

    private void stopDecoder() {
        OodleService.Session session = decoder;
        if (session != null) session.stop("split interrupted");
    }

    private volatile boolean inTool;
    private Runnable inJob;   // ChargingPrepare runs this job, not a foreground service; told when it ended (main thread)
    private boolean shuttingDown;   // Android is withdrawing this service or job. Do not promote a waiting game.
    private PrepareText.Failure failure;   // what the last step that failed said for the card (step() sets it with its reason; the worker thread only)
    private int batteryPct = 100;
    private boolean charging = true;
    private long lastNote, lastSave, lastSend;
    private final BroadcastReceiver batteryReceiver = new BroadcastReceiver() {
        @Override public void onReceive(Context c, Intent i) { battery(i); policy(); }
    };
    private final Runnable playPoll = new Runnable() {
        @Override public void run() { policy(); main.postDelayed(this, PLAY_POLL_MS); }
    };
    private final Runnable playStop = this::stopForPlay;

    private void stopForPlay() {
        Job j = job;
        if (inTool && j != null && "play".equals(autoReason) && restartsItself()) endProcess(j, "the tool did not stop within " + PLAY_STOP_MS / 1000 + " s of the game's start");
    }

    @Override public void onCreate() {
        super.onCreate();
        live = this;
        nm = getSystemService(NotificationManager.class);
        pm = getSystemService(PowerManager.class);
        NotificationChannel ch = new NotificationChannel(CHANNEL, Tx.s(R.string.prepare_notification_channel), NotificationManager.IMPORTANCE_LOW);
        ch.setDescription(Tx.s(R.string.prepare_notification_channel_description));
        nm.createNotificationChannel(ch);
        wake = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "nxnative:pack");
        wake.setReferenceCounted(false);
        engine = PackEngine.create(this);
        battery(android.os.Build.VERSION.SDK_INT >= 33 ? registerReceiver(batteryReceiver, new IntentFilter(Intent.ACTION_BATTERY_CHANGED), Context.RECEIVER_NOT_EXPORTED)
                : registerReceiver(batteryReceiver, new IntentFilter(Intent.ACTION_BATTERY_CHANGED)));
        playPoll.run();
    }

    @Override public void onDestroy() {
        if (live == this) live = null;
        stopDecoder();
        main.removeCallbacks(playPoll);
        main.removeCallbacks(playStop);
        unregisterReceiver(batteryReceiver);
        if (wake.isHeld()) wake.release();
        super.onDestroy();
    }

    @Override public IBinder onBind(Intent i) { return messenger.getBinder(); }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        try {
            return handleStart(intent, startId);
        } finally {
            // Keep the progress dialog on top through startForeground, including refusal and stale-job paths.
            if (intent != null && intent.hasExtra(EXTRA_RESUME_REPLY)) {
                android.os.ResultReceiver reply = replyReceiver(intent, EXTRA_RESUME_REPLY);
                if (reply != null) reply.send(0, null);
            }
        }
    }

    // Extras do not distinguish notification actions. Use the immutable parts of Job.sameRequest
    // so an old action cannot take on a different target when this notification is replaced.
    public static String identifier(Job j) {
        String key = j.file + "\0" + j.created() + "\0" + j.titleId() + "\0" + j.dump() + "\0" + j.pack()
                + "\0" + j.version() + "\0" + j.program() + "\0" + j.buildKey();
        return java.util.Base64.getEncoder().encodeToString(Nup.sha256().digest(key.getBytes(java.nio.charset.StandardCharsets.UTF_8)));
    }

    private static boolean matches(Intent intent, Job j) {
        return j != null && j.file.getPath().equals(intent.getStringExtra(EXTRA_JOB)) && identifier(j).equals(intent.getIdentifier());
    }

    private int handleStart(Intent intent, int startId) {
        if (worker == null) clearWriteError();
        String action = intent == null ? null : intent.getAction();
        String path = intent == null ? null : intent.getStringExtra(EXTRA_JOB);
        if (ACTION_CANCEL_QUEUED.equals(action)) {
            List<String> waiting = PrepareLine.queued(this);
            Job selected = path == null ? null : readJob(waiting, path);
            if ((matches(intent, selected) || selected == null && intent.getIdentifier() == null)
                    && waiting.remove(path)) storeQueue(waiting, PrepareLine.active(this));
            if (worker == null) stopSelf(startId);
            return worker == null ? START_NOT_STICKY : restartWithQueue();
        }
        if (ACTION_QUEUE_FIRST.equals(action)) {   // Do this first: only the order of the waiting games changes, the running job goes on
            List<String> waiting = PrepareLine.queued(this);
            Job first = path == null ? null : readJob(waiting, path);
            if (matches(intent, first) && PrepareQueue.first(waiting, path) && storeQueue(waiting, PrepareLine.active(this))) {
                if (first != null && first.automatic()) {   // the player's choice from here on: nothing asked for later goes before it
                    first.automatic(false);
                    try { first.save(); } catch (IOException | SecurityException e) { writeFailed(first.file, e); }
                }
            }
            if (worker == null) stopSelf(startId);
            return worker == null ? START_NOT_STICKY : restartWithQueue();
        }
        if (ACTION_DROP.equals(action)) return drop(intent, startId);
        if (ACTION_PAUSE.equals(action)) {
            String from = intent.getStringExtra(EXTRA_FROM);
            boolean running = worker != null && worker.isAlive();
            logPause(job, (from != null ? from : "an intent without \"from\"") + (running ? "" : ", nothing running"));
            if (path != null) pauseSelected(intent, path);
            if (worker == null) {
                stopSelf(startId);
                return START_NOT_STICKY;
            }
            return restartWithQueue();
        }
        boolean manual = ACTION_START.equals(action) && !intent.getBooleanExtra(EXTRA_AUTOMATIC, false);
        String remembered = PrepareLine.active(this);
        List<String> waiting = PrepareLine.queued(this);
        Job selected = path == null ? null : readJob(waiting, path);
        if (ACTION_START.equals(action) || ACTION_GPU_RECHECK.equals(action) || path != null) {
            if (!matches(intent, selected) || ACTION_START.equals(action) && !manual && selected.stopped() || ACTION_RESUME_QUEUE.equals(action)
                    && (remembered != null || waiting.isEmpty() || !path.equals(waiting.get(0)))) return ignoreStart(intent, startId);
            if (ACTION_RESUME_QUEUE.equals(action)) path = null;
        }
        if (worker == null && ACTION_RESUME_QUEUE.equals(action) && remembered != null) {
            // An app update cut a long preparation off, and prepared games wait for their new code. The old code may not even start on the new version: they go first, then it goes on
            Job cut = readJob(waiting, remembered);
            List<String> before = waiting;
            List<String> line = cut == null || !recoverable(cut, true) || PrepareLine.awaitingCharge(this) || cut.renewsCode() || cut.publishedPack() ? null
                    : PrepareQueue.quickFirst(waiting, remembered, p -> { Job w = readJob(before, p); return w != null && w.renewsCode(); });
            if (line != null && storeQueue(line, null)) { waiting = line; remembered = null; }
        }
        File resuming = manual && path != null && worker == null && remembered == null
                && !waiting.isEmpty() && !waiting.contains(path) ? Job.remembered(this) : null;
        if (resuming != null && !intent.hasExtra(EXTRA_RESUME_REPLY)) {
            Job held = resuming.getPath().equals(path) ? readJob(path) : null;
            if (held == null || !"paused".equals(held.state()) || !("storage".equals(held.reason()) || "user".equals(held.reason()))) resuming = null;
        }
        if (manual && path != null && PackPolicy.queueManual(worker != null, !waiting.isEmpty(), remembered, path, resuming == null ? null : resuming.getPath())) {
            if ((worker == null || !job.file.getPath().equals(path)) && !waiting.contains(path)) {
                List<String> before = waiting;
                PrepareQueue.add(waiting, path, p -> { Job w = readJob(before, p); return w != null && w.automatic(); });
                if (storeQueue(waiting, remembered, null, selected) && worker != null)
                    android.widget.Toast.makeText(this, Tx.s(R.string.prepare_name_queued, selected.name()), android.widget.Toast.LENGTH_SHORT).show();
            }
            path = null;
        }
        else if (ACTION_START.equals(action) && !manual && path != null && PackPolicy.queueAutomatic(worker != null, !waiting.isEmpty(), remembered, path)) {
            if (!waiting.contains(path)) { waiting.add(path); storeQueue(waiting, remembered, null, selected); }   // an update waits its turn here, so that it also comes with the app closed
            path = null;
        }
        if (worker != null) {
            if (ACTION_GPU_RECHECK.equals(action)) {
                android.os.ResultReceiver reply = replyReceiver(intent, EXTRA_RECHECK_REPLY);
                if (reply != null) reply.send(0, null);
            }
            if (intent != null && intent.getBooleanExtra(EXTRA_PLAIN_START, false)) return restartWithQueue();
            if (inJob == null) startForeground(job);
            else if (!shuttingDown && promote(job) && storeQueue(waiting, job.file.getPath(), false)) leaveJob();
            return restartWithQueue();
        }
        // A tap for a different game joined the line. Pick up the interrupted job first,
        // with the same pause and retry rules as reopening Home.
        boolean fromQueue = ACTION_RESUME_QUEUE.equals(action) || manual && path == null;
        boolean recovering = intent == null || fromQueue;
        File f = path != null ? new File(path) : recovering && remembered != null ? new File(remembered)
                : intent == null ? Job.remembered(this) : null;
        Job j = path != null ? selected : f == null ? null : readJob(waiting, f.getPath());
        // A queue scan or a second game joining must not jump past the job Android stopped.
        // The player's Resume (including Resume queue in the service process) can take it back.
        boolean held = remembered != null && PrepareLine.awaitingCharge(this);
        boolean resumeHeld = held && j != null && remembered.equals(j.file.getPath())
                && (manual && path != null || ACTION_RESUME_QUEUE.equals(action) && intent.hasExtra(EXTRA_RESUME_REPLY));
        if (held && !resumeHeld) return ignoreStart(intent, startId);
        // An absent card must not cost the interrupted job its place when another game takes over.
        if (recovering && remembered != null && j == null && !waiting.contains(remembered)) {
            waiting.add(0, remembered);
            storeQueue(waiting, null);
        }
        long previousSave = j == null ? 0 : j.updated();
        // Before anything decides on apkChanged (go, the GPU recheck's eligibility, work()'s "translating them again"): a finished job whose shaders are of an older Vulkan
        // chain, in a pack whose library was kept for this one (a known transition or a sampled keep), is settled by that library; whatever the start was for goes on
        if (j != null) settleKept(j);
        boolean receiptOnly = ACTION_GPU_RECHECK.equals(action);
        android.os.ResultReceiver reply = receiptOnly ? replyReceiver(intent, EXTRA_RECHECK_REPLY) : null;
        // A queued home tile can be stale by the time the service receives it.
        boolean go = receiptOnly ? acceptGpuRecheck(j) && waiting.isEmpty() : j != null && (recovering
                ? recoverable(j, remembered != null) || resumeHeld && canCharge(j)
                : !"done".equals(j.state()) || j.apkChanged() || j.needsPublishedGpuPass(this));
        if (ACTION_START.equals(action) && !manual && !waiting.isEmpty()) go = false;
        if (writeError != null) go = false;
        if (reply != null && !go) reply.send(0, null);
        boolean died = go && "running".equals(j.state()) && reportPackExit(j, previousSave);
        if (go && receiptOnly && !died) j.clearGpuStarts();   // e.g. the app was updated during an earlier pass
        // A full import originally started sticky can be killed just after publishing its pack.
        // Keep its GPU checkpoint for Home even if Android already scheduled that first restart.
        if (go && intent == null && j.gpuPhase() && !j.apkChanged() && ExitWatch.gameRunning(this)) {
            j.deferGpuForPlay();
            save(j, true);
            stopSelf(startId);
            return START_NOT_STICKY;
        }
        if (go && intent == null) {
            boolean playing = ExitWatch.gameRunning(this);
            stepLog(j, "going on after Android ended the job's process (a sticky restart; " + readings() + ")");
            if (!PackPolicy.killCounts(playing)) {
                stepLog(j, "a game runs: this end does not count toward the step's failure, and the job waits for the game");
                j.endedAll();
                // With memory short Android ends a waiting process and starts it again, over and over while the game loads (8 times in 8 minutes). Home or the game's end goes on with it
                if (remembered != null) {
                    j.state("paused", "play", null);
                    save(j, true);
                    stopSelf(startId);
                    return START_NOT_STICKY;
                }
            }
        }
        if (!go) {
            if (writeError == null && (fromQueue || intent == null && (remembered != null || !waiting.isEmpty()))) {
                if (j != null) Job.rememberCompleted(this, j);
                if (startNext()) return restartWithQueue();
            }
            // startForegroundService must be answered by startForeground even when there is nothing to do
            if (intent != null) promote(receiptOnly ? null : j);
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf(startId);
            return START_NOT_STICKY;
        }
        if (!startForeground(receiptOnly ? null : j)) {
            // Android refused a foreground service here (a start from the background): the job stays as it is, the launcher's Resume starts it
            if (reply != null) reply.send(0, null);
            stopSelf(startId);
            return START_NOT_STICKY;
        }
        if (!receiptOnly && !storeQueue(waiting, j.file.getPath(), false, j)) {
            showWritePause(j);
            stopForeground(STOP_FOREGROUND_DETACH);
            nm.notify(NOTE, note(job));
            stopSelf(startId);
            return START_NOT_STICKY;
        }
        // Home recovers a cut-off job with an intent too: only the player's own start forgets how often the step was ended
        prepareWorker(j, intent != null && !receiptOnly && (manual && path != null || !died || intent.hasExtra(EXTRA_RESUME_REPLY)), receiptOnly, reply);
        worker.start();
        return restartWithQueue();
    }

    /** Answer a foreground start that lost its target, without starting or pausing any other request. */
    private int ignoreStart(Intent intent, int startId) {
        if (intent != null) {
            if (intent.hasExtra(EXTRA_RECHECK_REPLY)) {
                android.os.ResultReceiver reply = replyReceiver(intent, EXTRA_RECHECK_REPLY);
                if (reply != null) reply.send(0, null);
            }
            if (!intent.getBooleanExtra(EXTRA_PLAIN_START, false) && (worker == null || inJob != null)) {
                // A foreground request sent before the charging handoff can arrive after a restart.
                Job shown = job;
                if (worker == null) {
                    PrepareQueue.Line line = PrepareLine.queue(this);
                    if (line.charging) shown = readJob(line, line.get(0));
                }
                if (promote(shown)) stopForeground(shown == null ? STOP_FOREGROUND_REMOVE : STOP_FOREGROUND_DETACH);
            }
        }
        if (worker == null) stopSelf(startId);
        return worker == null ? START_NOT_STICKY : restartWithQueue();
    }

    private void pauseSelected(Intent intent, String path) {
        Job j = worker == null ? readJob(PrepareLine.queued(this), path) : job;
        if (!matches(intent, j)) return;
        boolean head = path.equals(PrepareLine.active(this));
        if (worker == null && !(head && (recoverable(j, true) || canCharge(j))) && !(PrepareLine.active(this) == null && j.interruptedGpuPass())) return;
        synchronized (j) {
            if ("done".equals(j.state()) || "failed".equals(j.state()) || "storage".equals(j.reason())) return;
            if (j.gpuPhase()) j.pauseGpuByUser();
            else j.state("paused", "user", null);
        }
        if (worker != null) requestStop("user");
        save(j, true);
        if (worker == null && writeError == null) {
            if (head) storeQueue(PrepareLine.queued(this), null);
            nm.notify(NOTE, note(j));
        }
    }

    private static android.os.ResultReceiver replyReceiver(Intent intent, String key) {
        return android.os.Build.VERSION.SDK_INT >= 33 ? intent.getParcelableExtra(key, android.os.ResultReceiver.class)
                : (android.os.ResultReceiver) intent.getParcelableExtra(key);
    }

    private static boolean recoverable(Job j, boolean remembered) {
        return !j.gpuUserPaused() && (j.interruptedGpuPass() || "running".equals(j.state()) || remembered && "pending".equals(j.state())
                || "paused".equals(j.state()) && PackPolicy.waits(j.reason()));
    }

    private void prepareWorker(Job j, boolean userStart, boolean receiptOnly, android.os.ResultReceiver reply) {
        job = j;
        shuttingDown = false;
        stopReason = null;
        if (userStart) { j.resumeGpuByUser(); j.endedAll(); }
        if (!receiptOnly || otherDone(j)) Job.remember(this, j.file);   // a stopped job of another game keeps its card and its Resume
        recheckReply = reply;
        gpuRecheckOnly = receiptOnly || j.gpuRecheck() && !j.apkChanged() && j.next() < 0;
        worker = new Thread(this::work, "nxpack-job");
        policy();
    }

    public static boolean joinsChargingQueue(Context c, Job j, boolean automatic) {
        PrepareQueue.Line line = PrepareLine.queue(c);
        return line.charging && (automatic || !j.file.getPath().equals(line.get(0)));
    }

    public static Job queuedJob(Context c, String path) throws IOException {
        return Job.queued(new File(path), PrepareLine.queue(c).requests.get(path));
    }

    /** Settings' removal worker must see the service's queue change before deleting the pack. */
    public static boolean removeQueued(Context c, Job selected) {
        String path = selected.file.getPath();
        java.util.concurrent.CountDownLatch done = new java.util.concurrent.CountDownLatch(1);
        try {
            c.startService(new Intent(c, PackService.class).setAction(ACTION_CANCEL_QUEUED).setIdentifier(identifier(selected)).putExtra(EXTRA_JOB, path)
                    .putExtra(EXTRA_RESUME_REPLY, new android.os.ResultReceiver(null) {
                        @Override protected void onReceiveResult(int code, Bundle data) { done.countDown(); }
                    }));
            return done.await(5, java.util.concurrent.TimeUnit.SECONDS) && !PrepareQueue.read(PrepareLine.queueFile(c)).contains(path);
        } catch (IOException | InterruptedException | RuntimeException e) { return false; }
    }

    private boolean storeQueue(List<String> paths, String active) {
        return storeQueue(paths, active, inJob == null ? null : Boolean.TRUE);
    }

    private boolean storeQueue(List<String> paths, String active, Boolean charging) {
        return storeQueue(paths, active, charging, null);
    }

    private boolean storeQueue(List<String> paths, String active, Boolean charging, Job selected) {
        if (queueFailed) return false;
        try {
            PrepareQueue.write(PrepareLine.queueFile(this), paths, active, path -> {
                if (selected != null && selected.file.getPath().equals(path)) return selected.json();
                Job request = readJob(path);
                return request == null ? null : request.json();
            }, charging);
            return true;
        } catch (IOException | SecurityException e) {
            queueFailed = true;
            writeFailed(PrepareLine.queueFile(this), e);
            return false;
        }
    }

    private static Job readJob(String path) {
        return readJob(null, path);
    }

    private static Job readJob(List<String> line, String path) {
        try {
            Job j = Job.queued(new File(path), PrepareQueue.request(line, path));
            if (line != null && (AppStorage.away(App.context, j.file) || AppStorage.away(App.context, j.dump()) || AppStorage.away(App.context, j.pack()))) return null;
            return j;
        } catch (IOException | SecurityException e) {
            Log.w(TAG, "job: " + e.getMessage());
            return null;
        }
    }

    private boolean startNext() {
        List<String> waiting = PrepareLine.queued(this);
        for (java.util.Iterator<String> it = waiting.iterator(); it.hasNext();) {
            String path = it.next();
            Job next = readJob(waiting, path);
            if (next == null) continue;   // it is there but can't be read now (its card is out): it keeps its place
            boolean done = "done".equals(next.state());
            if (done || "pending".equals(next.state()) && (!next.adopted().isEmpty() || next.next() < 0)) {
                File root = getExternalFilesDir(null);
                if (root == null || !root.isDirectory() || !root.canRead() || AppStorage.away(this, next.pack())) continue;
                next = next.forTurn(done && !next.apkChanged());
            }
            it.remove();
            settleKept(next);
            if (writeError != null) return false;
            if ("done".equals(next.state()) && !next.apkChanged() && !next.needsPublishedGpuPass(this)) continue;
            if (!startForeground(next)) return false;
            // A sticky restart must recognize this job even if the process dies before its worker starts.
            next.resumeGpuByUser();
            next.endedAll();
            next.state("running", null, null);
            try { next.save(); }
            catch (IOException | SecurityException e) { writeFailed(next.file, e); showWritePause(next); return false; }
            if (!storeQueue(waiting, next.file.getPath())) { showWritePause(next); return false; }
            prepareWorker(next, false, false, null);
            worker.start();
            publish(next, true);
            return true;
        }
        storeQueue(waiting, null);
        return false;
    }

    // A waiting queue keeps the service sticky between jobs, but never overrides restartMode's not-sticky rule for a GPU pass: a death while a game runs must not
    // restart the packer (the panel's Resume starts the queue again then)
    private int restartWithQueue() {
        if (writeError != null) return START_NOT_STICKY;
        int mode = restartMode();
        return mode == START_NOT_STICKY || PrepareLine.queued(this).isEmpty() ? mode : START_STICKY;
    }

    /** Home resumes a published GPU pass from disk. A death while a game runs must not restart the packer. */
    private int restartMode() {
        return gpuRecheckOnly || job != null && job.preparesGpu() && job.next() < 0 && !job.apkChanged()
                ? START_NOT_STICKY : START_STICKY;
    }

    /** Persist the selected request before letting the worker or the service disappear. */
    private boolean holdForCharge(Job j, String reason) {
        if (android.os.Build.VERSION.SDK_INT < 35 || j == null || writeError != null) return false;
        boolean terminal;
        synchronized (j) {
            if (worker != null && (stopReason != null || "storage".equals(j.reason()))) return false;
            // Android can withdraw the worker after its last checkpoint but before finished().
            terminal = worker != null && ("done".equals(j.state()) || "failed".equals(j.state()));
            if (!terminal) {
                if (worker == null) j.resumeGpuByUser();   // an accepted Resume was refused before prepareWorker
                j.state("paused", reason, null);
            }
        }
        shuttingDown = true;
        if (worker != null && !terminal) requestStop("timeout");
        save(j, true);
        if (writeError != null || recheckReply != null) return false;
        List<String> waiting = PrepareLine.queued(this);
        waiting.remove(j.file.getPath());
        // Keep a completed head only as a handoff to the next game. Never restart it.
        if ("done".equals(j.state()) || "failed".equals(j.state())) {
            if (waiting.isEmpty()) return false;
        } else if (!PackPolicy.resumeInPack(android.os.Build.VERSION.SDK_INT, false, j.state(), j.reason())) return false;
        if (!storeQueue(waiting, j.file.getPath(), true, j)) return false;
        job = j;   // a refusal can come just as the next game takes over
        return true;
    }

    /** Android 15+'s daily dataSync limit (6 h): pause cleanly and stop within the seconds Android gives (else it ends the app) */
    @Override public void onTimeout(int startId, int fgsType) {
        Job j = job;
        shuttingDown = true;
        stepLog(j, "pausing: timeout: Android's daily limit for background work (6 h of dataSync) is reached; " + readings());
        boolean held = worker != null && holdForCharge(j, "timeout");
        stopForeground(STOP_FOREGROUND_DETACH);
        if (j != null) {
            nm.notify(NOTE, note(writeError == null ? j : null));
            if (held) ChargingPrepare.schedule(this);
        }
        stopSelf();
    }

    private static boolean canCharge(Job j) {
        return android.os.Build.VERSION.SDK_INT >= 35 && !j.gpuUserPaused() && (PackPolicy.goOnInJob(android.os.Build.VERSION.SDK_INT, j.state(), j.reason())
                || recoverable(j, true) || j.interruptedGpuPass());
    }

    /** ChargingPrepare's start: the job the limit stopped (or one Android ended while such a job ran it) goes on with this service only bound. False: nothing to go on with */
    static boolean goOnInJob(Runnable ended) {
        PackService s = live;
        if (s == null || s.worker != null) return false;
        PrepareQueue.Line line = PrepareLine.queue(s);
        if (!line.charging) return false;
        List<String> waiting = PrepareQueue.waiting(line, f -> AppStorage.away(s, f));
        Job j = readJob(waiting, line.get(0));
        if (j == null) return false;   // storage may be away
        s.clearWriteError();
        if (!canCharge(j)) {
            if (("done".equals(j.state()) || "failed".equals(j.state())) && !waiting.isEmpty()) {
                Job.rememberCompleted(s, j);
                s.inJob = ended;
                if (s.startNext()) return true;
                s.inJob = null;   // the caller releases its own binding on a failed start
                return false;
            }
            s.storeQueue(waiting, null);
            return false;
        }
        s.inJob = ended;
        s.prepareWorker(j, PackPolicy.resumeInPack(android.os.Build.VERSION.SDK_INT, false, j.state(), j.reason()), false, null);
        s.stepLog(j, "going on while charging, after Android's daily limit for background work; " + s.readings());
        s.nm.notify(NOTE, s.note(j));
        s.worker.start();
        return true;
    }

    /** Android ends the charging job: the preparation pauses as at the limit. True: a new job is to go on with it */
    static boolean stopInJob(Runnable owner) {
        PackService s = live;
        if (s == null || s.inJob != owner) return false;
        s.shuttingDown = true;
        s.stepLog(s.job, "pausing: Android ended the charging job; " + s.readings());
        return s.holdForCharge(s.job, "timeout");
    }

    private void leaveJob() {
        Runnable ended = inJob;
        inJob = null;
        if (ended != null) ended.run();
    }

    private boolean promote(Job j) {
        try {
            startForeground(NOTE, note(j), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
            return true;
        } catch (RuntimeException e) {   // ForegroundServiceStartNotAllowedException, or the type's time limit used up
            Log.w(TAG, "startForeground refused: " + e);
            stepLog(j, "refused by Android: " + e);
            return false;
        }
    }

    private boolean startForeground(Job j) {
        if (inJob != null || promote(j)) return true;
        if (j != null) {
            stepLog(j, "pausing: refused: no foreground service now");
            if (holdForCharge(j, "timeout".equals(j.reason()) ? "timeout" : "refused")) {
                nm.notify(NOTE, note(j));
                ChargingPrepare.schedule(this);
            }
        }
        return false;
    }

    /** A pause the user asked for, in logcat (nxpack) and in the current step's log (ondevice/logs/<step>.log): who asked and when */
    private void logPause(Job j, String from) { stepLog(j, "pause asked (from " + from + ")"); }

    private static AtomicFile packProcessFile(Job j) {
        return new AtomicFile(new File(j.dir(), "pack-process"));
    }

    private void recordPackProcess(Job j) {
        AtomicFile file = packProcessFile(j);
        FileOutputStream out = null;
        try {
            out = file.startWrite();
            String record = System.currentTimeMillis() + " " + Process.myPid();
            out.write(record.getBytes(StandardCharsets.US_ASCII));
            file.finishWrite(out);
        } catch (IOException e) {
            file.failWrite(out);
            Log.w(TAG, "record pack process", e);
        }
    }

    private boolean reportPackExit(Job j, long previousSave) {
        ApplicationExitInfo exit = packExit(j, previousSave);
        if (exit == null) {
            // A reboot can leave no exit record. Home must keep an unfinished step's attempts
            // unless a newer install interrupted it. The player's Retry or Resume still starts fresh.
            int i = j.next();
            int starts = i < 0 ? j.gpuStarts() : j.starts(Job.STEPS[i]);
            if (starts == 0 || previousSave <= 0 || Job.installed(this) > previousSave) return false;
            if (i >= 0) j.crash(Job.STEPS[i], null);
            stepLog(j, "the build was interrupted, Android has no matching exit record");
            return true;
        }
        String reason;
        switch (exit.getReason()) {
            case ApplicationExitInfo.REASON_CRASH_NATIVE: reason = "native crash"; break;
            case ApplicationExitInfo.REASON_CRASH: reason = "Java crash"; break;
            case ApplicationExitInfo.REASON_LOW_MEMORY: reason = "low memory"; break;
            default: reason = "reason " + exit.getReason(); break;
        }
        String description = exit.getDescription();
        String ended = "pack process " + exit.getPid() + " ended (" + reason + ", status " + exit.getStatus()
                + (description == null || description.isEmpty() ? "" : ", " + description)
                + ", last seen with " + (exit.getRss() >> 10) + " MiB resident, " + (exit.getPss() >> 10) + " MiB its own share)";
        stepLog(j, ended);
        boolean own = exit.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE || exit.getReason() == ApplicationExitInfo.REASON_CRASH;
        if (j.next() >= 0) {
            String s = Job.STEPS[j.next()];
            j.crash(s, own ? ended : "");
            if (exit.getReason() == ApplicationExitInfo.REASON_LOW_MEMORY || exit.getReason() == ApplicationExitInfo.REASON_SIGNALED
                    && exit.getStatus() == 9 && description != null && description.toLowerCase(Locale.ROOT).contains("lowmem")) j.lowMemory(s);
        }
        return PackPolicy.exitCounts(exit.getReason());
    }

    private ApplicationExitInfo packExit(Job j, long previousSave) {
        AtomicFile file = packProcessFile(j);
        if (!file.getBaseFile().isFile()) return null;
        try {
            String[] record = new String(file.readFully(), StandardCharsets.US_ASCII).split(" ", 2);
            if (record.length != 2) return null;
            long started = Long.parseLong(record[0]);
            int pid = Integer.parseInt(record[1]);
            // The saved job must belong to the run that wrote this record.
            if (started <= 0 || started < j.created() || started > previousSave || pid <= 0) return null;
            ActivityManager am = getSystemService(ActivityManager.class);
            if (am == null) return null;
            String process = Application.getProcessName();
            ApplicationExitInfo exit = null;
            // A PID can be reused. Take its first matching exit after the job's last save.
            for (ApplicationExitInfo e : am.getHistoricalProcessExitReasons(getPackageName(), pid, 0)) {
                if (e.getPid() == pid && process.equals(e.getProcessName()) && e.getTimestamp() >= previousSave
                        && (exit == null || e.getTimestamp() < exit.getTimestamp())) exit = e;
            }
            return exit;
        } catch (IOException | RuntimeException e) {
            Log.w(TAG, "read pack process exit", e);
            return null;
        }
    }

    /** One line, with the time, in logcat (nxpack) and in the current step's log (ondevice/logs/<step>.log) */
    static void note(String what) { if (live != null) stepLog(live.job, what); }
    private static void stepLog(Job j, String what) {
        String line = "[pack] " + new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date()) + " " + what;
        Log.i(TAG, line);
        if (j == null) return;
        int i = j.current();
        if (i < 0) return;
        File logs = new File(j.dir(), "logs");
        try {
            logs.mkdirs();
            // A terminated tool can leave an unfinished line, including the last bytes of a private path.
            Files.write(new File(logs, Job.STEPS[i] + ".log").toPath(), ("\n" + line + "\n").getBytes(StandardCharsets.UTF_8),
                    java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
        } catch (IOException e) {
            Log.w(TAG, "step log: " + e);
        }
    }

    private void requestStop(String reason) {
        stopReason = reason;
        stopDecoder();
        if (inTool) engine.interrupt();
        synchronized (lock) { lock.notifyAll(); }
        Thread w = worker;
        // a tool that does not stop within 20 s goes with the process: every step is restartable, and the job says paused
        main.postDelayed(() -> {
            if (w != null && w.isAlive() && worker == w) {
                Job j = job;
                stepLog(j, "the tool did not stop within 20 s of the " + reason + " pause: ending the process (the step runs again on Resume)");
                if (j != null) {
                    save(j, true);
                    stopForeground(STOP_FOREGROUND_DETACH);
                    nm.notify(NOTE, note(writeError == null ? j : null));
                }
                Process.killProcess(Process.myPid());
            }
        }, 20_000);
    }

    // ---- Automatic pauses and diagnostic readings ----

    private void battery(Intent i) {
        if (i == null) return;
        int level = i.getIntExtra(BatteryManager.EXTRA_LEVEL, -1), scale = i.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
        if (level >= 0 && scale > 0) batteryPct = level * 100 / scale;
        charging = i.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) != 0;
    }

    /** The thermal headroom now (getThermalHeadroom: 1.0 is SEVERE), NaN when the phone has none or it was asked less than a second ago */
    private float headroom() {
        try {
            return pm.getThermalHeadroom(0);
        } catch (RuntimeException e) {
            return Float.NaN;
        }
    }

    private String readings() {
        int thermal;
        try { thermal = pm.getCurrentThermalStatus(); }
        catch (RuntimeException e) { thermal = -1; }
        return PackPolicy.readings(batteryPct, charging, thermal, headroom());
    }

    /** The GPU pass handles play itself. All steps share the other automatic pauses. */
    private void policy() {
        Job j = job;
        boolean playing = !gpuRecheckOnly && (j == null || !j.gpuPhase()) && ExitWatch.gameRunning(this);
        String r = PackPolicy.reason(batteryPct, charging, playing, Setting.ONLY_CHARGING.get(this));
        String was = autoReason;
        autoReason = r;
        boolean working = worker != null && worker.isAlive();
        if (r != null && !r.equals(was)) {
            String why = r.equals("battery") ? "battery below " + PackPolicy.BATTERY_MIN + " % and not charging"
                    : r.equals("play") ? "a game of this app runs, so it has the memory; the job goes on when it ends"
                    : "onlyCharging=true";
            if (working) stepLog(j, "pausing: " + r + ": " + why + "; " + readings());
            else Log.i(TAG, "pausing: " + r + " (no job running): " + readings());
            stopDecoder();
            if (inTool) engine.interrupt();
            main.removeCallbacks(playStop);
            if (r.equals("play")) main.postDelayed(playStop, PLAY_STOP_MS);
        }
        if (r == null && was != null) {
            if (working) stepLog(j, "going on after the " + was + " pause: " + readings());
            else Log.i(TAG, "going on: " + readings());
        }
        if (was != null && !was.equals(r)) synchronized (lock) { lock.notifyAll(); }
        // Renewed at every look (PLAY_POLL_MS): a step can take longer than one term, and with the screen off the phone would sleep in the middle of it. The term ends a lock
        // whose process hung. A lock the worker let go meanwhile ends with the service (onDestroy)
        if (r == null && working && wake.isHeld()) wake.acquire(WAKE_MS);
    }

    // ---- The job ----

    private static final long SPLIT_SCAN_KEEP_MS = 7L * 24 * 3600 * 1000, SPLIT_UNREAD_KEEP_MS = 60L * 24 * 3600 * 1000;   // the second: of a search that left files out
    private static final String SPLIT_UNREAD = "unread";   // in a scan kept because files were left out
    private static final long SPLIT_UNREAD_FREE = 8L << 30;   // bytes: such results reach some GB (Metroid Prime 4), so they stay only beside this much free storage

    /**
     * Deletes the split's kept scan results (Job.splitScan, in the app's own storage) of other games that no search added to for a week (a game that was
     * removed, a job never resumed). Newer ones stay: a search that stopped goes on from them, also when the next game in the line ran meanwhile.
     * Decided from the job that runs, read from its job.json, never from the remembered path: shared storage that is briefly unreadable deletes nothing.
     */
    private void dropOtherSplitScans(Job j) {
        String keep = j.splitScan(this).getName();
        if (keep.isEmpty()) return;
        File[] games = j.splitScan(this).getParentFile().listFiles();
        if (games != null) for (File g : games) if (!g.getName().equals(keep) && System.currentTimeMillis() - g.lastModified() > (new File(g, SPLIT_UNREAD).isFile() ? SPLIT_UNREAD_KEEP_MS : SPLIT_SCAN_KEEP_MS)) {
            Log.i(TAG, "deleting another game's old split results: " + g);
            Job.deleteTree(g);
        }
    }

    /** Deletes the split's scan results, no longer needed once its tables are published. Not when it left files out: the app version that can read them then scans those alone */
    private void dropScan(Job j) {
        File scan = j.splitScan(this);
        Profile p = j.profile();
        // (nor after a search that found no shader: its files count as read, and a later reader has to see them again)
        if (p != null && p.unreadable > 0 && !p.asksAll && scan.isDirectory() && scan.getUsableSpace() > SPLIT_UNREAD_FREE) try {
            new File(scan, SPLIT_UNREAD).createNewFile();
            return;
        } catch (IOException e) { Log.w(TAG, "split scan not kept: " + e); }
        Job.deleteTree(scan);
    }

    /** The split and the translation results are not needed once the library is in the pack */
    private void dropWork(Job j) {
        try {
            Outputs.delete(new File(j.dir(), "split"));
        } catch (IOException e) {
            Log.w(TAG, "split: " + e.getMessage());
        }
        dropScan(j);
        j.deleteResults(this);
        Job.deleteTree(new File(j.dir(), "lib"));
    }

    /** Job.settleKeptChain, saved and logged: the job's shader step counts as done by the pack's kept library, so no run of it translates the whole set again */
    private void settleKept(Job j) {
        String old = j.settleKeptChain();
        if (old == null) return;
        stepLog(j, "the job's shaders are from the Vulkan chain " + old + ", but the pack's library of " + BuildConfig.NX_DMSH_VK_CHAIN
                + " was kept for this one (sampled keep): not translating them again");
        try {
            j.save();
        } catch (IOException | SecurityException e) {
            writeFailed(j.file, e);
        }
    }

    private boolean acceptGpuRecheck(Job j) {
        if (j == null || !j.homeGpuPass(this) || ExitWatch.gameRunning(this)) return false;
        if (otherDone(j)) return true;
        try { return Job.read(Job.remembered(this)).stopped(); }
        catch (IOException e) { return false; }
    }

    /** Whether no other game's unfinished job is the remembered one */
    private boolean otherDone(Job j) {
        File other = Job.remembered(this);
        if (other == null || other.equals(j.file) || !other.isFile()) return true;
        try { return "done".equals(Job.read(other).state()); }
        catch (IOException e) { return false; }
    }

    private void work() {
        Thread self = Thread.currentThread();
        Job j = job;
        wake.acquire(WAKE_MS);
        boolean ownsPython = !gpuRecheckOnly;
        if (ownsPython) PackLock.beginJob();
        try {
            if (stopReason != null) return;
            // A queued job can start long after the picker checked the dump. One that has steps done holds most of what it needs, and a write that fails stops it
            String low = j.next() != 0 || j.codeOnly() ? null : DumpCheck.room(null, true, j.dir(), j.pack(), AppStorage.root(this), getCacheDir(), getNoBackupFilesDir());
            if (low != null) {
                j.state("paused", "storage", null);
                j.reasonDetail(low);
                save(j, true);
                return;
            }
            recordPackProcess(j);
            // A job of a game this app version does not include (a job.json an APK with its profile made: the launcher remembers it across installs): its steps would
            // run with no profile in tools.zip and stop at an error no one can act on. One sentence instead, and no Retry (the card shows none for FIX_NONE)
            String missing = Profile.missing(j.titleId(), j.name());
            if (gpuRecheckOnly) {
                if (missing == null) runGpuRecheck(j);
                return;
            }
            if (missing != null) {
                stepLog(j, "not started: " + missing);
                j.fail(PrepareText.notIncluded(missing));
                save(j, true);
                return;
            }
            if (j.buildKey() != null) {
                DumpLayout.Found now = DumpLayout.find(j.dump(), false, j.program());
                if (now.error != null || now.profile == null || !j.buildKey().equals(now.profile.buildKey) || !j.titleId().equals(now.titleId)) {
                    String error = now.error == null ? Tx.s(R.string.prepare_imported_changed) : now.error;
                    j.fail(new PrepareText.Failure(error, "", PrepareText.FIX_RETRY));
                    save(j, true);
                    return;
                }
            }
            if (j.buildKey() != null) {
                Profile p = j.profile();
                if (p != null && !new File(new File(p.gamesDir, j.titleId()), "game.tsv").isFile()) j.stepState("rewrite", "pending");
                if (j.next() < 0 && !j.publishedPack()) j.stepState("pack", "pending");
                if (p == null || p.shaderInputs.isEmpty()) {
                    if (j.codeOnly()) {
                        stepLog(j, "no finished shader search of this game: the whole preparation runs, not the code alone");
                        j.needsSearch();
                    }
                    j.stepState("split", "pending");
                    j.stepState("shaders", "pending");
                    j.stepState("pack", "pending");
                }
                if (!j.codeOnly() && j.next() >= Job.SHADERS && Ondevice.retrySearch(this, p)) {
                    stepLog(j, p.asksAll ? "the previous search found no shaders, checking again with this app's readers"
                            : p.searchOld(BuildConfig.NX_SEARCH_VERSION) ? "an older app version searched this game: this one searches it again and keeps the finished shaders"
                            : "an older app version left " + p.unreadable + " file(s) out of the shader search: this one tries them before it goes on");
                    j.stepState("split", "pending");
                    j.stepState("shaders", "pending");
                    j.stepState("pack", "pending");
                }
            }
            if (j.needsPublishedGpuPass(this)) {
                // A completed import may predate offline compute preparation, or it was stopped in the driver's pass: the published library is used directly.
                PackLock.endJob();
                ownsPython = false;
                j.state("running", null, null);
                save(j, true);
                if (finishGpu(j)) {
                    j.state("done", null, null);
                    save(j, true);
                    dropWork(j);   // (left when the pass was stopped the first time)
                } else save(j, true);
                return;
            }
            dropOtherSplitScans(j);
            if (j.apkChanged()) {
                stepLog(j, "checking the previous version’s shaders for reuse");
                j.resetChainSteps();
                j.deleteResults(this);
                Job.deleteTree(new File(j.dir(), "lib"));
            }
            if (j.keptLibraryEndsReset()) {   // reset for the chain, but the pack is complete and plays a library kept for this chain: nothing to translate
                stepLog(j, "the pack is complete and its library of " + BuildConfig.NX_DMSH_VK_CHAIN + " was kept for this chain: the job's remaining steps ("
                        + Job.STEPS[j.next()] + " on) are recorded done from the pack, nothing is translated");
                j.endWithKeptLibrary();
            }
            if (j.keepLibrary()) stepLog(j, "only the code is updated: the pack's shaders are this version's and stay, nothing is translated");
            ranNow.clear();
            retriedRewrite = false;
            leavesOut.clear();
            dropMissing(j, "before it goes on");
            j.state("running", null, null);
            save(j, true);
            int i;
            while ((i = j.next()) >= 0) {
                if (!waitWhileAuto(j)) break;
                if (!waitForLayer(j, Job.STEPS[i])) break;
                String s = Job.STEPS[i];
                if (s.equals("shaders") && playsBeforeWholeSet(j)) {
                    stepLog(j, "the scan found " + j.profile().shaderTotal + " shaders: the game may start now and builds the ones it asks for; Build all makes the whole set");
                    j.codeOnly(true);
                    save(j, true);
                    continue;
                }
                j.stepState(s, "running");
                int starts = j.start(s);
                if (starts <= MAX_STARTS) j.beginLogs(s);
                save(j, true);
                if (starts > MAX_STARTS) {   // twice interrupted inside this step: stop instead of looping
                    String crash = j.crash(s);   // the app's own fault is not called a lack of memory: closing other apps would not help
                    String why = crash == null ? getString(R.string.prepare_missing_exit_record) : crash.isEmpty() ? "ended by Android (most likely for memory)" : crash;
                    stepLog(j, "stopping: the pack process went " + (starts - 1) + " times inside the step, " + why + "; " + readings());
                    j.ended(s);
                    j.stepState(s, "pending");
                    if (crash == null) j.fail(new PrepareText.Failure(PrepareText.failedText(Job.stepText(i), "", false), why, PrepareText.FIX_RETRY));
                    else j.fail(crash.isEmpty() ? PrepareText.killed(Job.stepText(i), starts - 1, s.equals("rewrite") ? "2.7" : "1.5") : PrepareText.crashed(Job.stepText(i), crash));
                    save(j, true);
                    break;
                }
                failure = null;
                String fail;
                try { fail = step(j, i); }
                catch (IOException e) {
                    if (!PrepareText.storageFull(e.getMessage())) throw e;
                    stopReason = "storage";
                    fail = "interrupted";
                }
                j.ended(s);
                boolean published = j.preparesGpu() && s.equals("pack") && fail == null;
                if (stopReason != null && !published) { j.stepState(s, "pending"); break; }
                // interrupted by the policy (which may have cleared since): wait if it still holds, then run the step again
                String pause = autoReason;
                if (fail != null && (pause != null || fail.equals("interrupted"))) { j.stepState(s, "pending"); continue; }
                if (fail != null) {
                    j.stepState(s, "pending");
                    stepLog(j, "failed: " + fail);
                    j.fail(failure != null ? failure : new PrepareText.Failure(PrepareText.capital(fail), "", PrepareText.FIX_RETRY));
                    if (PrepareText.FIX_UPDATE.equals(j.fix())) j.failApk(Job.installed(this));   // this install cannot do it; another one may
                    save(j, true);
                    break;
                }
                j.stepState(s, "done");
                ranNow.add(s);
                if (s.equals("rewrite")) j.codeModules(Outputs.codeModules(j.pack()));   // what the pack step and a later check of this step look for
                save(j, true);
                if (s.equals("split")) dropScan(j);   // recorded done
                File made = s.equals("pack") && !j.keepsShaders() && !j.codeOnly() && !engine.simulated() ? Pack.libraryOf(j.pack()) : null;
                if (made != null) LayerGuard.tried(made, BuildConfig.NX_CONVERTER);   // what failed is not tried again before the converter changes
            }
            if (j.next() < 0) {
                if (j.preparesGpu() && !j.gpuCompleteFor(this)) {
                    PackLock.endJob();
                    ownsPython = false;
                    if (!finishGpu(j)) { save(j, true); return; }
                }
                j.state("done", null, null);
                save(j, true);
                dropWork(j);
                return;
            } else if (stopReason != null) {
                j.state("paused", stopReason, null);
                stepLog(j, "paused: " + stopReason + " (" + Job.reasonText(stopReason) + ")");
            }
            save(j, true);
        } catch (WriteStopped e) {
            // The previous checkpoint still owns its work. finished() shows the pause.
        } catch (Exception e) {
            Log.e(TAG, "job", e);
            j.fail(PrepareText.crashed(Job.stepText(j.current()), String.valueOf(e)));
            checkpoint(j, true);
        } finally {
            if (ownsPython) PackLock.endJob();
            if (writeError == null && "done".equals(j.state()) && !gpuRecheckOnly) programs = otherPrograms(j);
            if (wake.isHeld()) wake.release();
            main.post(() -> finished(self));
        }
    }

    private void runGpuRecheck(Job j) throws InterruptedException {
        if (j.buildKey() != null) {
            DumpLayout.Found now = DumpLayout.find(j.dump(), false, j.program());
            if (now.error != null || now.profile == null || !j.buildKey().equals(now.profile.buildKey) || !j.titleId().equals(now.titleId)) return;
        }
        if (!j.publishedPack()) return;
        if (j.needsPublishedGpuPass(this)) {
            j.startGpuRecheck();
            save(j, true);
            if (!finishGpu(j)) { save(j, true); return; }
        } else if (!j.interruptedGpuPass() || !j.gpuCompleteFor(this)) {
            return;   // a stale request must never claim completion
        } else j.finishGpu(this);
        j.state("done", null, null);
        save(j, true);
        dropWork(j);   // (left when the driver's pass of its first preparation was stopped)
    }

    /** Replacements after a disconnect or a memory stop without new saved work, across the whole pass. */
    private static final int GPU_AGAIN = 24;

    /** Only an acknowledged native success completes the optional pass. The published pack stays playable through every outcome. */
    private boolean finishGpu(Job j) throws InterruptedException {
        int stalled = 0;
        ComputeProgress.Saved saved = new ComputeProgress.Saved();
        boolean started = false;
        File scope = GpuCacheLease.scope(getNoBackupFilesDir(), j.titleId(), j.buildKey());
        keepOlder(j);
        if (j.publishedPack()) dropWork(j);   // before the pass, whose store needs the room: the library lies in the pack too, 2 GB of a big game's (Kirby Air Riders on the Thor: no shader part was made)
        while (waitWhileAuto(j)) {
            if (gameNeedsGpu(j, scope)) {
                j.stepNote("pack", getString(R.string.prepare_gpu_wait_game));
                j.deferGpuForPlay();   // on disk too: if Android ends this process meanwhile, Home goes on with the pass
                save(j, true);
                if (wake.isHeld()) wake.release();
                // What the steps before left here is the game's too. Home or the game's end (PrepareLine.carryOn) starts the pass again
                if (inJob == null && PackPolicy.endsForPlay("play", ownKb(), PackLock.layerRunning())) Process.killProcess(Process.myPid());
                // Waits here: a service that ended could not start again until Home is in front, and a game may be left for another launcher
                synchronized (lock) {
                    while (stopReason == null && gameNeedsGpu(j, scope)) lock.wait(PLAY_POLL_MS);
                }
                if (stopReason == null) j.state("running", null, null);
                continue;
            }
            if (!wake.isHeld()) wake.acquire(WAKE_MS);
            int starts = j.gpuStarts();
            if (!started || starts == 0) {   // a normal pause clears the count even if this service survives
                if (starts >= MAX_STARTS) {
                    String detail = getString(R.string.prepare_gpu_interrupted);
                    stepLog(j, detail);
                    j.fail(new PrepareText.Failure(getString(R.string.prepare_gpu_failed), detail, PrepareText.FIX_RETRY));
                    return false;
                }
                saved.advanced(this, j.titleId(), j.buildKey());   // baseline before the first process
                j.startGpuAttempt();   // only an actual start replaces the previous pass's diagnostics
                started = true;
            }
            j.stepNote("pack", getString(R.string.prepare_gpu));
            j.beginLogs("gpu");
            save(j, true);
            j.beginGpu(this);
            GpuPrepareService.Result gpu = GpuPrepareService.run(this, j, () -> {
                if (stopReason != null || autoReason != null || gameNeedsGpu(j, scope)) return true;
                if (SystemClock.elapsedRealtime() - lastSave >= 2000) save(j, false);
                return false;
            });
            stepLog(j, gpu.message);
            if (gpu.storageFull) stopReason = "storage";
            if (stopReason != null) break;
            if (gpu.complete) { j.finishGpu(this); return true; }
            if (gpu.again) {
                // Sample even on a disconnect so the next process cannot claim its progress.
                boolean advanced = saved.advanced(this, j.titleId(), j.buildKey());
                if (!gpu.disconnected && !advanced) j.gpuNoProgress();
                if (gpu.disconnected || !advanced) stalled++;
                if (stalled <= GPU_AGAIN) {
                    j.gpuRetry();
                    continue;
                }
            }
            if (!gpu.cancelled) {
                j.fail(new PrepareText.Failure(getString(R.string.prepare_gpu_failed), gpu.message, PrepareText.FIX_RETRY));
                return false;
            }
        }
        j.state("paused", stopReason, null);
        return false;
    }

    private boolean gameNeedsGpu(Job j, File scope) {
        return GpuCacheLease.playRequested(scope) || ExitWatch.gameRunning(this);
    }

    /** Before the driver builds the new library's shaders: an older library it has built completely plays until they are done (PackCheck.olderWhileBuilding) */
    private void keepOlder(Job j) {
        boolean built = ComputeProgress.builtOnce(this, j.pack(), j.titleId());   // notes a complete record before the pass opens it: Play then goes on without a question
        if (j.gpuComplete() || j.gpuRecheck() || j.keepsShaders() || j.hadLibrary() || !built) return;   // the record is still the older library's
        File older = Pack.olderLibrary(j.pack(), j.titleId());
        if (older == null) return;
        j.oldBuilt(older.getParentFile().getName());
        save(j, true);
    }

    /**
     * Waits while a shader layer build (LayerService, a game's shaders built while it plays) runs in this process: the two would run tools in one Python at once (PackLock). The
     * build is asked to stop (PackEngine.interrupt, every 2 s until it has: the translation stops after the shader in hand, its results stay for the next build), and the card
     * says {@link PackLock#WAITING}. An interrupt that lands only after the build ended can stop this job's next tool: that step then runs again, as after any interrupt.
     * → false when the job is to stop (Pause) meanwhile
     */
    private boolean waitForLayer(Job j, String step) throws InterruptedException {
        if (!PackLock.layerRunning()) return stopReason == null;
        stepLog(j, "a shader build of a game being played runs in this process: it is asked to stop after the shader in hand, and the job waits for it");
        j.stepNote(step, PackLock.WAITING);
        save(j, true);
        while (stopReason == null) {
            engine.interrupt();
            if (PackLock.awaitLayerEnd(2000)) { stepLog(j, "the shader build ended: the job goes on"); return stopReason == null; }
        }
        return false;
    }

    private volatile List<String> programs = new ArrayList<>();   // the finished job's otherPrograms, for the queue (its one writer is the main thread)

    /** After the main job, prepare the other programs too, except an Edition the player never prepared. */
    private List<String> otherPrograms(Job j) {
        List<String> out = new ArrayList<>();
        if (j.program() == 0) for (Job next : otherPrograms(this, j.dump(), j)) out.add(next.file.getPath());
        return out;
    }

    /** Home (j == null) only updates playable packs. A finished preparation also makes missing ones. Off the main thread. */
    public static List<Job> otherPrograms(Context c, File dump, Job j) {
        List<Job> out = new ArrayList<>();
        for (int n : DumpLayout.programs(dump)) {
            try {
                String id = DumpLayout.programId(dump, n);
                if (id == null) continue;
                File pack = AppStorage.programPack(c, dump, id);
                Pack p = pack == null ? null : Playable.pack(c, dump, id, pack);
                Ondevice.Refresh refresh = null;
                if (p != null) {
                    if (p.program != n || p.simulated || ExitWatch.gameRunning(c) || !Ondevice.ownPack(dump, pack, id)
                            || Prefs.shaderUpdateDismissed(c, id, BuildConfig.NX_DMSH_VK_CHAIN)) continue;
                    refresh = Ondevice.refresh(c, dump, p);
                    if (refresh == null || !refresh.needed()) continue;
                } else if (j == null || Edition.isEdition(id, j.titleId())) continue;
                DumpCheck.Result r = DumpCheck.check(dump, true, false, n);
                if (!r.ok()) { stepLog(j, "program " + n + " (" + id + ") is not prepared: " + r.error + " " + r.detail); continue; }
                File file = Job.fileOf(r.work);
                Job of = file.isFile() ? readJob(file.getPath()) : null;
                List<String> line = PrepareLine.queue(c);
                if (line.contains(file.getPath()) || of != null && of.stopped()) continue;
                if (j == null && line.get(0).isEmpty() && line.size() > 1) continue;   // the line waits for Resume
                if (refresh != null) {
                    if (of != null && !"done".equals(of.state())) continue;
                    if (!id.equals(r.titleId) || r.buildKey != null && !r.buildKey.equals(p.generatedKey())
                            || DumpCheck.room(r, true, pack, AppStorage.root(c), c.getCacheDir(), c.getNoBackupFilesDir()) != null) continue;
                    of = refresh.adopt(r, pack);
                    of.automatic(true);
                    if (j != null) of.save();   // Home saves only when it can send the job
                } else if (of == null || "done".equals(of.state()) && !of.apkChanged() || !of.dump().getPath().equals(r.dump.getPath()) || of.version() != r.version) {
                    of = Job.create(r, AppStorage.pack(c, r.dump, r.titleId));
                    of.save();
                }
                stepLog(j, "program " + n + " (" + id + ") is prepared next");
                out.add(of);
            } catch (IOException | org.json.JSONException | RuntimeException e) {
                stepLog(j, "program " + n + " is not prepared: " + e.getMessage());
            }
        }
        return out;
    }

    private void finished(Thread completed) {
        if (worker != completed) return;
        worker = null;
        List<String> next = programs;
        programs = new ArrayList<>();
        android.os.ResultReceiver removed = dropReply;
        dropReply = null;
        if (removed != null) {   // Home hears that it ended; then nothing here may show, record or resume it
            publish(job, true);
            if (job.file.equals(Job.remembered(this))) Job.remember(this, null);   // else the next job leaves a card for it (Job.remember)
            job = null;
            next.clear();
        }
        List<String> waiting = PrepareLine.queued(this);
        next.removeAll(waiting);
        if (writeError == null && waiting.addAll(0, next)) storeQueue(waiting, PrepareLine.active(this));
        finished();
        if (removed != null) removed.send(0, null);
    }

    private void finished() {
        Job j = job;
        if (writeError == null) publish(j, true);
        if (writeError == null && j != null && recheckReply == null) Job.rememberCompleted(this, j);
        if (writeError == null && !shuttingDown && (j == null || !"storage".equals(j.reason())) && !PrepareLine.queued(this).isEmpty()) {
            if (recheckReply != null) { recheckReply.send(0, null); recheckReply = null; }
            if (startNext()) return;
        }
        boolean handoff = shuttingDown && job != null && ("done".equals(job.state()) || "failed".equals(job.state())) && !PrepareLine.queued(this).isEmpty();
        boolean held = job != null && PackPolicy.resumeInPack(android.os.Build.VERSION.SDK_INT, false, job.state(), job.reason());
        if (!(handoff || held) || !PrepareLine.awaitingCharge(this))
            storeQueue(PrepareLine.queued(this), null);
        if (writeError != null && j != null && j == job) showWritePause(j);   // a failed startNext already showed its own pause
        stopForeground(recheckReply == null && (job != null || writeError != null) ? STOP_FOREGROUND_DETACH : STOP_FOREGROUND_REMOVE);
        if ((job != null || writeError != null) && recheckReply == null) nm.notify(NOTE, note(job));
        if (recheckReply != null) { recheckReply.send(0, null); recheckReply = null; }
        stopSelf();
        leaveJob();
    }

    /** Ends this process when a game starts and the interrupted step left much memory here (PackPolicy.endsForPlay): the sticky service comes back and waits for the game with little */
    private void endForPlay(Job j, String reason) {
        if (!restartsItself()) return;
        long kb = ownKb();
        if (PackPolicy.endsForPlay(reason, kb, PackLock.layerRunning())) endProcess(j, (kb >> 10) + " MB stayed in this process");
    }

    private boolean restartsItself() { return inJob == null && restartWithQueue() == START_STICKY; }

    private static long ownKb() {
        try { return PackPolicy.privateKb(Files.readAllLines(new File("/proc/self/status").toPath())); }
        catch (IOException | RuntimeException e) { Log.w(TAG, "own memory: " + e); return 0; }
    }

    private void endProcess(Job j, String why) {
        stepLog(j, "a game runs and " + why + ": it ends, and a new one waits for the game");
        j.state("paused", "play", null);
        j.endedAll();
        save(j, true);
        Process.killProcess(Process.myPid());
    }

    /** Waits while the policy pauses the job; false when the job is to stop */
    private boolean waitWhileAuto(Job j) throws InterruptedException {
        if (autoReason == null) return stopReason == null;
        String shown = null;
        boolean yielded = false;   // no tool runs while a game plays: its shader layer builds meanwhile (PackLock.yieldJob); the step loop's waitForLayer stops it after
        try {
            synchronized (lock) {
                String r;
                while ((r = autoReason) != null && stopReason == null) {
                    if (!yielded) endForPlay(j, r);
                    if (!yielded && "play".equals(r)) { PackLock.yieldJob(); yielded = true; }   // also when the game starts during another pause
                    if (wake.isHeld()) wake.release();
                    if (!r.equals(shown)) {   // the card and the notification: why and the readings
                        shown = r;
                        j.state("paused", r, null);
                        j.reasonDetail(readings());
                        save(j, true);
                    }
                    lock.wait(30_000);
                }
            }
        } finally {
            if (yielded) PackLock.reclaimJob();
        }
        if (stopReason != null) return false;
        wake.acquire(WAKE_MS);
        j.state("running", null, null);
        save(j, true);
        return true;
    }

    /** The open descriptors of the .nup files used where they are, by stand-in path: opened once per process, kept for its life (the tools duplicate them) */
    private static final java.util.Map<String, android.os.ParcelFileDescriptor> nupFds = new java.util.HashMap<>();

    /** A descriptor of a picked .nup for the tools (PickedNup.descriptor: a plain sentence when the app can no longer open it) */
    private int nupFd(File dump) throws IOException {
        synchronized (nupFds) {
            android.os.ParcelFileDescriptor p = nupFds.get(dump.getAbsolutePath());
            if (p == null) nupFds.put(dump.getAbsolutePath(), p = PickedNup.descriptor(this, dump));
            return p.getFd();
        }
    }

    /** Whether this job of a game with no bundled profile stops before the translation (ShaderLibs.startsBeforeWholeSet): its scan is published, the layer builds the rest in play. Not with the shader parts made before play: they need the whole set */
    private boolean playsBeforeWholeSet(Job j) {
        Profile p = j.buildKey() == null ? null : j.profile();
        if (p != null && p.asksAll) return true;   // no list to translate from
        return p != null && !ComputeProgress.partsWanted(this, j.titleId()) && ShaderLibs.layerInputs(p.generated, p.shaderInputs)
                && ShaderLibs.startsBeforeWholeSet(ShaderLibs.layerCovers(j.titleId(), Prefs.layerEnv(this, j.titleId())), j.adopted().isEmpty(), p.shaderTotal);
    }

    /** Runs step i; null when it is done, else why it failed */
    private String step(Job j, int i) throws IOException {
        String s = Job.STEPS[i];
        if (s.equals("identify")) {
            boolean any = j.tryAnyway() && Profile.anywayHolds(j.titleId());   // (for shader files that can't be read it holds in any case)
            DumpCheck.Result r = DumpCheck.check(j.dump(), false, any, j.program());
            if (!r.ok()) {
                if (!any) j.tryAnyway(false);   // the card then offers it again, with the question
                failure = new PrepareText.Failure(r.error, r.detail, r.otherBuild ? PrepareText.FIX_ANYWAY : PrepareText.FIX_RETRY);
                return r.error;
            }
            if (!r.titleId.equals(j.titleId()) || r.version != j.version()) return "the dump changed: it is now " + r.titleId + " " + r.version;
            j.stepProgress(s, 1, 1, "identify");
            return null;
        }
        File od = j.dir(), dump = j.dump(), pack = j.pack();
        DumpLayout.Split pair = DumpLayout.Split.from(dump);
        if (pair != null && (!pair.title.equals(j.titleId()) || pair.version != j.version() || j.program() != 0
                || j.tryAnyway() || j.codeOnly() || j.modArgs().length != 0))
            return Tx.s(R.string.prepare_imported_changed);
        Profile profile = j.profile();
        if (profile == null) return Tx.s(R.string.prepare_imported_changed);
        boolean generated = profile.generated;
        if (generated && (profile.gamesDir == null || j.codeOnly() && !ShaderLibs.layerInputs(true, profile.shaderInputs))) return Tx.s(R.string.prepare_generated_split_missing);
        File profileDir = generated ? new File(profile.gamesDir, j.titleId()) : null;
        String v = String.valueOf(j.version());
        // The update's RomFS and main: folders of the dump, or (a .nup) <file>.nup:update/<version>/romfs and …/exefs/main (base/… for version 0), which the
        // tools take where they take the folders (platform/android/NUP.md "Naming a package"); the dump itself goes to pack_android.py as it is, folder or .nup
        String upRomfs = DumpCheck.versionPath(dump, j.version(), "romfs"), upMain = DumpCheck.versionPath(dump, j.version(), "exefs/main");
        if (j.program() > 0) {   // program n (pack_android.py --program): its own main with program 0's newest RomFS, its "conorig"
            upRomfs = DumpCheck.versionPath(dump, DumpLayout.originalVersion(dump), "romfs");
            if (Nup.isNup(dump)) upMain = Nup.spec(dump, "program/" + j.program(), "exefs/main");
            else {
                File pd = DumpLayout.programDir(dump, j.program());
                if (pd == null) { j.stepState("identify", "pending"); return "interrupted"; }
                upMain = new File(pd, "exefs/main").getPath();
            }
        }
        File split = new File(od, "split"), splitTmp = new File(od, "split.tmp"), splitScan = j.splitScan(this), xlate = j.results(this), lib = new File(od, "lib");
        String tool;
        String[] argv;
        List<String> selected = null;
        String keysFrom = ShaderLibs.SELECTED;   // where the shaders step's key list comes from, for its log line
        String otherVersionsNote = null;   // the line for a dump that lacks only other listed versions' shaders (ShaderLibs.otherVersionsLine), for the step's log
        // The tools' arguments: the in-process forms (pack_android.py --in-process: the rewriter in the same Python; shader_split.py with J=1 below: no process pool;
        // vk_android_build.py with the translator and the validator as libraries, XLATE / SPIRV_VAL below; the app's process must not fork, ONDEVICE.md "No subprocesses").
        // The split is resumable by RomFS file: its scan results are kept in the app's own storage (Job.splitScan, DM_SPLIT_RESUME, scan_cache.py ScanCache) and a rerun scans only the files
        // that have none; it writes its outputs into split/ at its end, which counts as complete only once its marker is written after them (Outputs: no folder is
        // renamed on shared storage, where MediaProvider may refuse it).
        // The shaders step is resumable by shader: each result is a file in the app's own storage (Job.results, DMSH_VK_RESULTS) and a rerun skips the shaders that have one; it writes the
        // library (lib/v-<DMSH_VK_CHAIN>/) from the results at its end. The pack step copies the library into the pack (--shader-cache)
        switch (s) {
            case "rewrite":
                tool = "prepare/pack/pack_android.py";
                argv = j.rewriteArgs();
                break;
            case "split":
                // only outputs a stopped run may have half written: the split writes them all at its end; what it kept is in Job.splitScan. The marker goes first
                Outputs.begin(split);
                Job.deleteTree(splitTmp);   // left by an older build, which wrote into split.tmp/ and renamed it
                tool = generated ? "prepare/pack/split_android.py" : "prepare/shaders/shader_split.py";
                argv = new String[] {upRomfs, upMain, new File(split, "pkg").getPath(),
                        new File(split, "shader_map.tsv").getPath(), new File(split, "shader_facts.tsv").getPath(), new File(split, "shader_pairs.tsv").getPath(),
                        new File(split, "pso_pairs.tsv").getPath()};
                break;
            case "shaders": {
                boolean splitReady = Outputs.complete(split, ranNow.contains("split"));
                if (profile.noShaders && splitReady) {
                    stepLog(j, "the game draws with Vulkan or OpenGL and brings its own shaders: nothing to translate");
                    j.stepProgress(s, 1, 1, "");
                    return null;
                }
                if (!splitReady || generated && profile.shaderInputs.isEmpty()
                        || pair != null && !new File(split, "pkg/.split-source").isFile()) {
                    j.stepState("split", "pending");
                    return "interrupted";
                }
                // Single results are taken over only with the proof of the very tools that made them (prepare_shaders.py). This version's own library needs none: the same shaders come out
                if (pair == null && !engine.simulated() && ShaderLibs.current(pack, j.titleId(), BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI, profile.shaderInputs, profile.shaderTotal)
                        && j.takeLibrary()) {
                    stepLog(j, "the pack's library is this version's, made from the same shader tables: kept");
                    j.stepProgress(s, 1, 1, "");
                    return null;
                }
                // Try anyway: the split need not be the profile's list byte for byte; vk_android_build.py still finds each shader by its key, and with DMSH_VK_REQUIRE_ALL=0 (below)
                // writes the library without the shaders this build of the game lacks, counted in one [RED] line of shaders.log
                String bad = j.tryAnyway() ? null : splitMatchesProfile(j, split);
                if (bad != null) return bad;
                tool = "prepare/shaders/vk_android_build.py";
                argv = new String[] {"--target", "vulkan", new File(split, "pkg").getPath(), lib.getPath()};
                // a profile with a selected set (shader_seen.tsv): only its keys, with their paired pixel shaders (platform/android/SHADERS.md "Selected shaders")
                selected = pair == null ? selection(j) : null;
                // a split without some of the profile's optional shaders (shader_optional.tsv, splitMatchesProfile): the key list is the map's (or the selection's) other
                // keys, so vk_android_build.py with DMSH_VK_REQUIRE_ALL=1 neither stops on them nor passes a shader that did not build
                // (or the shaders only another version in the profile's shader_versions has, ShaderLibs.otherVersionKeys: a dump of one of the versions the tables are the union of)
                List<String> absent = generated || j.tryAnyway() || engine.simulated() ? null
                        : ShaderLibs.absentOptional(new File(PackNative.repo(), "titles/" + j.titleId()), new File(split, "shader_map.tsv"), j.version());
                if (absent != null) {
                    if (selected == null) selected = new java.util.ArrayList<>(new java.util.TreeSet<>(ShaderLibs.mapKeys(new File(PackNative.repo(), "titles/" + j.titleId() + "/shader_map.tsv"))));
                    selected.removeAll(absent);
                    keysFrom = "shader_map.tsv without " + absent.size() + " of " + ShaderLibs.OPTIONAL;
                    File prof = new File(PackNative.repo(), "titles/" + j.titleId());
                    java.util.Set<String> theirs = ShaderLibs.otherVersionKeys(prof, j.version());
                    theirs.retainAll(absent);
                    if (!theirs.isEmpty()) {   // one plain line, in logcat and in the step's log (prepare/pack/pack_android.py prints the same)
                        String line = ShaderLibs.otherVersionsLine(theirs.size(), ShaderLibs.mapKeys(new File(prof, "shader_map.tsv")).size(), ShaderLibs.otherVersions(prof, j.version()), j.version());
                        Log.i(TAG, "shaders: " + line);
                        otherVersionsNote = line;
                        keysFrom = "shader_map.tsv without " + absent.size() + " shaders of other versions of the game";
                    }
                }
                if (selected != null && selected.isEmpty()) return "the profile's " + ShaderLibs.SELECTED + " names none of the shaders of its shader_map.tsv";
                // a split that kept the code of another selection (DM_SPLIT_SELECTED below; an older app's set): split again
                if (!splitHolds(split, selected)) {
                    Outputs.delete(split);
                    j.stepState("split", "pending");
                    return "interrupted";
                }
                if (selected != null) {
                    String[] a = java.util.Arrays.copyOf(argv, argv.length + selected.size());
                    for (int k = 0; k < selected.size(); k++) a[argv.length + k] = selected.get(k);
                    argv = a;
                }
                break;
            }
            case "pack": {
                if (j.redoesPairs() && PackCheck.shaders(pack, j.titleId()) != null) {
                    stepLog(j, "the search found other shader tables than the pack's library was made from: the shaders are made again");
                    j.pairsNeedShaders();
                    return "interrupted";
                }
                // the code and the library it takes may have gone since their steps were recorded done (the pack folder went with an uninstalled app, BananaNative
                // issue #3): those steps run again first, instead of pack_android.py --keep-code stopping at a missing module
                List<String> gone = dropMissing(j, "before the pack step");
                if (!gone.isEmpty()) {
                    for (String g : gone) if (ranNow.contains(g)) {   // made in this very run and gone already: something else deletes it, a rerun would loop
                        String why = "the " + g + " step's outputs are gone right after it finished (pack folder " + pack + ")";
                        failure = PrepareText.crashed(Job.stepText(i), why);
                        return why;
                    }
                    return "interrupted";   // work() sets this step pending and goes on with the first step not done
                }
                tool = "prepare/pack/pack_android.py";
                argv = j.programArgs(new String[] {dump.getPath(), "--version", v, "--out", pack.getPath(), "--shader-cache", j.shaderCache().getPath(), "--shader-pkg", new File(split, "pkg").getPath(), "--keep-code", "-j", "1", "--in-process",
                        "--made-by", "app " + BuildConfig.VERSION_NAME});   // the pack's own marker: the launcher updates its code by itself when only the tools change (Ondevice.ownPack)
                // a code-only job (Job.codeOnly) makes a valid pack with no shader library: it takes a current one from the cache when there is one, else packs without
                // (pack_android.py --optional-shaders); the game builds its shaders while it plays (platform/android/SHADERS.md "Prepare without shaders")
                if (j.codeOnly()) {
                    argv = java.util.Arrays.copyOf(argv, argv.length + 1);
                    argv[argv.length - 1] = "--optional-shaders";
                }
                break;
            }
            default:
                return "unknown step " + s;
        }
        if (pair != null && tool.equals("prepare/pack/pack_android.py")) {
            argv[0] = pair.index.getPath();
            argv = prepend(argv, "--split-zip", pair.first.getPath());
        }
        File logs = new File(od, "logs");
        logs.mkdirs();
        File log = new File(logs, s + ".log");
        int cores = Runtime.getRuntime().availableProcessors(), workers = Math.max(1, cores - 2);
        PackPolicy.Budget budget = PackEngine.budget(this, cores, s.equals("shaders") ? Setting.SHADER_WORKERS.get(this) : 0, j.memoryLimited(s));
        String head = "\n== " + new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date()) + " " + Prefs.buildTag(this) + ", engine " + BuildConfig.NX_PACK_ENGINE + ": "
                + tool + " " + (selected == null ? String.join(" ", argv)
                        : String.join(" ", java.util.Arrays.copyOf(argv, argv.length - selected.size())) + " <" + selected.size() + " keys of " + keysFrom + ">") + "\n";
        Files.write(log.toPath(), (head + budget.reading(s)).getBytes(StandardCharsets.UTF_8), java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
        if (otherVersionsNote != null) Files.write(log.toPath(), ("shaders: " + otherVersionsNote + "\n").getBytes(StandardCharsets.UTF_8), java.nio.file.StandardOpenOption.APPEND);
        if (s.equals("shaders")) {   // a failed shader's kept result would fail every Retry the same way: those shaders are translated again (ShaderResults)
            List<ShaderResults.Failed> again = ShaderResults.dropFailed(xlate);
            StringBuilder b = new StringBuilder();
            for (ShaderResults.Failed f : again) b.append("[retry] translating again, it failed before: ").append(f).append('\n');
            if (b.length() > 0) Files.write(log.toPath(), b.toString().getBytes(StandardCharsets.UTF_8), java.nio.file.StandardOpenOption.APPEND);
        }
        PackEngine.setenv("DM_GAME", j.titleId());
        PackEngine.setenv("NX_GAME_RECORD", ExitWatch.record(this).getPath());   // the rewrite puts its new code in when no game runs (pack_android.py swap_in)
        PackEngine.setenv("DM_REWRITE_J", String.valueOf(budget.rewrite));
        PackEngine.setenv("NX_PACK_JOBS", String.valueOf(workers));
        PackEngine.setenv("J", s.equals("split") ? "1" : String.valueOf(workers));   // the split's J is its process pool: 1 = in this process
        File lists = Pack.libraryOf(pack);   // (a list of shader pairs by an older rule, or an older search, needs every file read again)
        PackEngine.setenv("DM_SPLIT_MISSING", new File(splitScan, SPLIT_UNREAD).isFile() && j.profile() != null && j.profile().search.equals(BuildConfig.NX_SEARCH_VERSION) && (lists == null || !ShaderLibs.pairsOld(lists)) ? "1" : "0");
        PackEngine.setenv("DM_SPLIT_HAD", !Pack.libraryVersions(pack).isEmpty() ? "1" : "0");   // a search that finds no shader is then a fault, not a game without a reader (split_android.py)
        PackEngine.setenv("DM_SPLIT_RESUME", splitScan.getPath());   // the split's kept scan results (only shader_split.py reads it)
        // the dump the split's RomFS is of: a program n > 0 (a Switch 2 Edition's program 1) keeps its shaders in its application's add-ons, which the split then
        // reads too, as pack_android.py does (prepare/formats/gamedump.py split_addons; BananaNative issue #356: only the base's RomFS was read)
        PackEngine.setenv("DM_SPLIT_DUMP", pair == null && s.equals("split") ? dump.getPath() : "");
        // a profile with a selected set: the split keeps the code of only those shaders (and their pixel shaders), as the shaders step builds only them; a full
        // package of Pokopia held 4.3 GB and its scan ran out of memory (docs/reference/memory.md, A shader split that keeps every shader's code in memory)
        PackEngine.setenv("DM_SPLIT_SELECTED", pair == null && s.equals("split") && selection(j) != null ? "1" : "0");
        // Try anyway: the split publishes without the files and parts it could not read (shader_split.py DM_SPLIT_INCOMPLETE), as a copy of Pokémon Legends: Z-A
        // with 72 MB of zeros over its French text needs; without it such a split stops (PrepareText.toolStopped offers Try anyway)
        PackEngine.setenv("DM_SPLIT_INCOMPLETE", s.equals("split") && (j.tryAnyway() || leavesOut.contains(s)) ? "1" : "0");
        // the split reads only the files the profile's shader_map.tsv names when the dump's build is the profile's, and keeps that result only when its tables are the
        // profile's; otherwise it scans every file (platform/android/SHADERS.md, Targeted split)
        PackEngine.setenv("DM_SPLIT_TARGETED", pair == null ? "1" : "0");
        PackEngine.setenv("DM_OODLE_OOZ_LIB", "libunoodle.so");
        PackEngine.setenv("DM_OODLE_STATS", "");
        PackEngine.setenv("DM_NUP_IMPORTS", Nup.imports == null ? "" : Nup.imports.getPath());   // an update or DLC the app imported belongs to a game outside its folder too
        PackEngine.setenv("DM_PACKER_COMMIT", BuildConfig.NX_COMMIT);   // pack.tsv's packer: no repository on the phone to ask
        PackEngine.setenv("NX_SPLIT_READER", s.equals("split") ? PackNative.reader(this) : "");
        PackEngine.setenv("NX_PACK_WORK", od.getPath());
        PackEngine.setenv("NX_PACK_VERSION", v);
        PackEngine.setenv("TMPDIR", getCacheDir().getPath());
        // A .nup used where it is (PickedNup): the tools read its stand-in path through a descriptor this process holds (prepare/formats/nup.py, DM_NUP_FD=<fd>:<path>);
        // empty for any other dump
        String nupFd = "";
        if (Nup.picked(dump)) {
            try {
                nupFd = nupFd(dump) + ":" + dump.getAbsolutePath();
            } catch (IOException e) {   // moved, deleted, or its permission taken back: the user picks it again (its card), then Retry
                failure = new PrepareText.Failure(e.getMessage(), "", PrepareText.FIX_RETRY);
                return e.getMessage();
            }
        }
        PackEngine.setenv("DM_NUP_FD", nupFd);
        // vk_android_build.py: the per-shader results (kept until the job is done: a rerun resumes from them), the translator and SPIRV-Tools from the APK's lib/
        // (bare names: the linker finds them in the APK, as System.loadLibrary does; ctypes loads them in this process)
        PackEngine.setenv("DMSH_VK_RESULTS", xlate.getPath());
        // the delta update: entries of the pack's older libraries that the profile's manifest has unchanged are kept, only the rest translated (platform/android/SHADERS.md#delta-updates)
        // and the library the run-time shader layer built for the game (<pack>/shaders/layer/lib/v-<V>, LayerService): its entries are taken only at the manifest's hash like any
        // older library's, so a full-build entry the layer holds is kept and any other (a vertex entry padded for a request-only pair differs) is translated; no manifest row, no reuse
        PackEngine.setenv("DMSH_VK_DELTA_FROM", new File(pack, "shaders").getPath() + File.pathSeparator + new File(pack, "shaders/layer/lib").getPath());
        PackEngine.setenv("XLATE", "libdmsh_xlate.so");
        PackEngine.setenv("SPIRV_VAL", "libSPIRV-Tools-shared.so");
        if (s.equals("shaders")) {
            PackEngine.setenv("J", String.valueOf(budget.shaders));
            PackEngine.setenv("DMSH_VK_PROCS", String.valueOf(budget.shaders));
            PackEngine.setenv("DMSH_VK_XLATE_J", String.valueOf((budget.shaders + 1) / 2));
            PackEngine.setenv("DMSH_VK_ROWS", "0");   // compute modules only DM_VK_SHUFFLE_LDS=2 would take (without them it takes the usual ones): up to a quarter of a library
            PackEngine.setenv("DMSH_VK_ZSTD", "3");   // as in play. Resume keeps results made at earlier levels.
        }
        // Tests: ondevice/env.txt, KEY=VALUE lines, overrides any of the above for the tools (e.g. DMSH_VK_XLATE_J=6 to compare the translator's threads)
        File envFile = new File(od, "env.txt");
        int requestedSplitWorkers = 4;   // env.txt DM_SPLIT_WORKERS=1..4 caps the split's workers; DM_PREPARE_REUSE=0 builds without the Prepare cache (test comparisons)
        String prepareReuse = "1", shaderBatch = String.valueOf(budget.batch);
        String capturePath = null;
        if (envFile.isFile()) for (String l : Files.readAllLines(envFile.toPath(), StandardCharsets.UTF_8)) {
            int eq = l.indexOf('=');
            if (eq > 0 && !l.startsWith("#")) {
                String key = l.substring(0, eq).trim(), value = l.substring(eq + 1).trim();
                if (key.equals("DM_GLSLC_CAPTURE")) capturePath = value;
                else if (key.equals("DM_SPLIT_WORKERS")) requestedSplitWorkers = Integer.parseInt(value);
                else if (key.equals("DM_PREPARE_REUSE")) prepareReuse = value;
                else if (key.equals("DMSH_VK_BATCH") && s.equals("shaders")) shaderBatch = value;
                else PackEngine.setenv(key, value);
                Files.write(log.toPath(), ("[env.txt] " + l.trim() + "\n").getBytes(StandardCharsets.UTF_8), java.nio.file.StandardOpenOption.APPEND);
            }
        }
        if (j.starts(s) > 1) requestedSplitWorkers = 1;   // the process went inside this step before: one search at a time needs the least memory
        if (s.equals("split") && capturePath == null && !engine.simulated()) {
            try {
                List<String> captures = prepareGlslc(j, upRomfs);
                if (captures != null) {
                    List<String> args = new ArrayList<>(java.util.Arrays.asList(argv));
                    args.add("");   // optional DLC roots precede the capture files
                    args.addAll(captures);
                    argv = args.toArray(new String[0]);
                }
            } catch (InterruptedException e) { return "interrupted"; }
            catch (IOException e) {
                if (PrepareText.storageFull(e.getMessage())) throw e;
                return e.getMessage();
            }
        }
        boolean asksInPlay = generated && ShaderLibs.layerCovers(j.titleId(), Prefs.layerEnv(this, j.titleId()));
        PackEngine.setenv("DMSH_VK_PARTIAL", s.equals("shaders") && leavesOut.contains(s) ? "1" : "0");
        // Pack checks generated libraries against the complete scan, even after a Try anyway at an earlier step.
        PackEngine.setenv("DMSH_VK_REQUIRE_ALL", !generated && j.tryAnyway() ? "0" : "1");
        PackEngine.setenv("DM_GAMES_DIR", generated ? profile.gamesDir.getPath() : "");
        PackEngine.setenv("DM_GAMES_FIRST", generated ? "1" : "");
        if (generated) {
            PackEngine.setenv("DM_GAME", j.titleId());
            PackEngine.setenv("DM_SPLIT_TARGETED", "0");
            PackEngine.setenv("DM_SPLIT_SELECTED", "0");
            // Previously prepared builds of this title can supply individual entries.
            // The builder checks the game, the full dependency proof and the entry hash.
            StringBuilder roots = new StringBuilder(new File(pack, "shaders").getPath());
            File parent = pack.getParentFile();
            File[] builds = parent == null ? null : parent.listFiles(f -> f.isDirectory()
                    && !f.equals(pack) && f.getName().startsWith(j.titleId() + "-"));
            if (builds != null) for (File other : builds)
                roots.append(File.pathSeparator).append(new File(other, "shaders").getPath());
            PackEngine.setenv("DMSH_VK_DELTA_FROM", roots.toString());
        }
        PackEngine.setenv("DM_PREPARE_HEADS", "");
        if (!j.codeOnly() && !engine.simulated()) {
            File cache = new File(new File(getCacheDir(), "prepare"), splitScan.getName());
            // the survey keeps the first bytes of a package's files here, and the split need not open them all again for them (prepare/formats/romfs.py)
            if (prepareReuse.equals("1")) PackEngine.setenv("DM_PREPARE_HEADS", new File(cache, "heads").getPath());
            if (prepareReuse.equals("1") && (s.equals("split") || s.equals("shaders"))) {
                try {   // a new version of a generated game: only the shaders that changed are done again
                    String seeded = ShaderResults.seed(cache, j.titleId(), s);
                    if (seeded != null) Log.i(TAG, "prepare: " + seeded);
                } catch (IOException e) {
                    Log.w(TAG, "prepare: the " + s + " cache does not start from another build's: " + e);
                }
            }
            if (s.equals("split")) {
                int count = Math.max(1, Math.min(budget.split, requestedSplitWorkers));
                if (pair != null || count > 1 || prepareReuse.equals("1")) {
                    argv = prepend(argv, String.valueOf(count), prepareReuse.equals("1") ? new File(cache, "split").getPath() : "", new File(tool).getName());
                    tool = "prepare/shaders/prepare_split.py";
                }
            } else if (s.equals("shaders")) {
                File index = new File(getNoBackupFilesDir(), "shader-index/" + j.titleId() + "/" + splitScan.getName() + ".tsv");
                PackEngine.setenv("DMSH_VK_PREPARE_INDEX", index.getPath());
                // Legacy jobs on shared storage must keep strict split results temporary.
                boolean legacySplit = j.dir().equals(xlate.getParentFile()) && new File(split, "pkg/.split-source").isFile();
                argv = prepend(argv, prepareReuse.equals("1") && !legacySplit ? new File(cache, "shaders").getPath() : "");
                tool = "prepare/shaders/prepare_shaders.py";
            } else if (s.equals("rewrite")) {
                argv = prepend(argv, "--prepare-reuse", prepareReuse);
            }
        }
        if (s.equals("shaders")) j.shadersMissing(0, 0);   // the step's own count (Tail), not an earlier run's
        Tail tail = new Tail(j, s, log);
        int code;
        tail.start();
        inTool = true;
        try {
            if (s.equals("split") && !engine.simulated()) {
                String socket = "nxoodle." + java.util.UUID.randomUUID();
                decoderSession = () -> new OodleService.Session(this, j.titleId(), pack, profileDir, socket);
                PackEngine.setenv("J", "1");   // one Python worker owns the decoder session and stream
                PackEngine.setenv("DM_OODLE_SOCKET", socket);
            }
            if (autoReason != null || stopReason != null) return "interrupted";
            if (s.equals("split")) PackEngine.setenv("DM_GLSLC_CAPTURE", capturePath == null ? "" : capturePath);
            if (s.equals("shaders")) PackEngine.setenv("DMSH_VK_BATCH", shaderBatch);
            PackEngine.setenv("DM_PREPARE_WINDOW_MIB", String.valueOf(budget.windowMiB));
            code = engine.run(tool, argv, log.getPath());
        } finally {
            OodleService.Session session = decoder;
            decoderSession = null;
            decoder = null;
            inTool = false;
            try {
                PackEngine.setenv("DM_PREPARE_WINDOW_MIB", "");
                if (s.equals("shaders")) PackEngine.setenv("DMSH_VK_BATCH", "64");
                if (s.equals("split")) {
                    PackEngine.setenv("DM_GLSLC_CAPTURE", "");
                    PackEngine.setenv("DM_OODLE_SOCKET", "");
                }
            } finally {
                try { if (session != null && !session.finish()) Log.w(TAG, s + ": the archive decoder is still running"); }
                finally { tail.finish(); }
            }
        }
        Log.i(TAG, s + ": exit " + code);
        if (code == PackEngine.INTERRUPTED) return "interrupted";
        if (PackPolicy.retryRewrite(s, generated, code, retriedRewrite)) {
            retriedRewrite = true;
            j.retryRewrite(code == PackPolicy.STALE_SURVEY);
            save(j, true);
            return "interrupted";
        }
        if (code != 0) {
            String why = tail.reason();   // the last [RED] line, or a traceback's last line after it (PrepareText.StopReason)
            if (why != null && why.matches("(?:\\[RED\\] )?MemoryError(?:[: ].*)?")) j.lowMemory(s);
            if (code == PackEngine.NO_SPACE || PrepareText.storageFull(why)) {
                stopReason = "storage";   // keep the step pending and the rest of the queue waiting for Resume
                return "interrupted";
            }
            // Once more, from the kept results: only what did not read or build is tried again, then left out and counted (Pack.incomplete tells the player)
            if (asksInPlay && PrepareText.canLeaveOut(why) && leavesOut.add(s)) {
                stepLog(j, "tries again, and goes on without what still fails: " + why);
                return "interrupted";
            }
            failure = PrepareText.toolStopped(Job.stepText(i), code, why, log.getPath(), generated);
            // a split that offers Try anyway (a damaged dump, files that did not read) keeps its scan: Try anyway publishes it and reads again only what did not read
            // (ScanCache keeps no unreadable result), not the whole game a second time (Yoshi and the Mysterious Book: 21 GB)
            if (generated && s.equals("split") && !splitSkipped(log).isEmpty() && !PrepareText.FIX_ANYWAY.equals(failure.fix)) Job.deleteTree(splitScan);
            return s + " stopped with code " + code + (why != null ? ": " + why.replaceFirst("^\\[RED\\] ", "") : "") + " (log: " + log + ")";
        }
        if (generated && s.equals("rewrite") && !new File(profileDir, "game.tsv").isFile())
            return Tx.s(R.string.prepare_generated_split_missing);
        if (s.equals("split")) {
            if (generated) {
                if (j.profile().shaderInputs.isEmpty()) return Tx.s(R.string.prepare_imported_incomplete_shader_scan);
            }
            Outputs.finish(split);   // every output synced, then the marker: a reboot after the step is recorded done cannot leave cut tables accepted in split/
            // the scan results go only once job.json records the split done (work()): a kill before that resumes from them instead of scanning everything again
        }
        if (generated && s.equals("pack")) {
            String problem = Pack.finishProblem(pack, j.titleId(), j.codeOnly(), Prefs.layerEnv(this, j.titleId()));
            if (problem != null && j.codeOnly()) {   // Retry repeated the same code update and stopped here every time
                stepLog(j, "the whole preparation runs, not the code alone: " + problem);
                j.needsSearch();
                return "interrupted";
            }
            if (problem != null) return problem;
        } else if (s.equals("pack") && j.program() == 0 && !"fake".equals(BuildConfig.NX_PACK_ENGINE)) {
            String problem = BuildCheck.target(Pack.read(pack), dump, j.titleId(), j.version());
            if (problem != null) return problem;
        }
        long t = j.stepTotal(i);
        j.stepProgress(s, t > 0 ? t : 1, t > 0 ? t : 1, "");
        return null;
    }

    /** The steps that finished in this run of the job (work()): a step whose outputs are already gone again is not run a third time */
    private final java.util.Set<String> ranNow = new java.util.HashSet<>();
    private boolean retriedRewrite;
    /** The steps of this run that go on without what stopped them once (PrepareText.canLeaveOut) */
    private final java.util.Set<String> leavesOut = new java.util.HashSet<>();

    private static String[] prepend(String[] args, String... prefix) {
        String[] result = java.util.Arrays.copyOf(prefix, prefix.length + args.length);
        System.arraycopy(args, 0, result, prefix.length, args.length);
        return result;
    }

    /** Capture during split, after rewrite but before this build necessarily has a published pack or library. */
    private List<String> prepareGlslc(Job j, String romfs) throws IOException, InterruptedException {
        if (j.buildKey() != null) return discoverGlslc(j, romfs);
        File games = new File(PackNative.repo(), "titles");
        File profile = new File(games, j.titleId()), map = new File(profile, "shader_map.tsv");
        if (!map.isFile()) return null;
        // Most maps only name files shipped with the game. Avoid reopening the dump in that case.
        try (java.util.stream.Stream<String> rows = Files.lines(map.toPath(), StandardCharsets.UTF_8)) {
            if (rows.noneMatch(row -> row.contains("/glslc_capture/"))) return null;
        }
        DumpLayout.Found found = DumpLayout.find(j.dump());
        if (found.error != null || !j.titleId().equals(found.titleId) || j.version() != found.version) return null;
        String build = Profile.buildKey(found.version, found.buildIds);
        if (build == null) return null;
        Set<String> expected = glslcFiles(map, found.build);
        if (expected.isEmpty()) return null;
        File title = new File(getNoBackupFilesDir(), "glslc/" + j.titleId());
        File captured = new File(new File(title, build), "glslc_capture");
        Set<String> missing = new java.util.HashSet<>(expected);
        missing.removeIf(name -> GpuPrepareService.validOutput(new File(captured, name), name));
        if (missing.isEmpty()) return capturePaths(captured, expected);
        File supplied = new File(DumpLayout.dir(j.dump(), found.version), "glslc_capture");
        if (missing.size() == expected.size() && missing.stream().allMatch(name -> GpuPrepareService.validOutput(new File(supplied, name), name)))
            return capturePaths(supplied, expected);
        if (supplied.isDirectory()) {
            Files.createDirectories(captured.toPath());
            File staging = new File(captured, ".import");
            try {
                for (java.util.Iterator<String> it = missing.iterator(); it.hasNext();) {
                    String name = it.next();
                    File source = new File(supplied, name);
                    if (!source.isFile()) continue;
                    try (FileOutputStream dst = new FileOutputStream(staging)) {
                        if (!GpuPrepareService.readOutput(source, name, dst)) continue;
                    }
                    Files.move(staging.toPath(), new File(captured, name).toPath(), java.nio.file.StandardCopyOption.ATOMIC_MOVE);
                    it.remove();
                }
            } finally { Files.deleteIfExists(staging.toPath()); }
            if (missing.isEmpty()) return capturePaths(captured, expected);
        }
        if (!importsGlslc(j.pack(), false)) return null;
        GpuPrepareService.Result result = bootGlslc(j, found, profile, romfs, captured, missing);
        if (result.complete) return capturePaths(captured, expected);
        if (j.tryAnyway()) return null;
        throw new IOException(result.message + " (capture log: " + new File(new File(j.dir(), "logs"), "glslc.log") + ")");
    }

    /**
     * A game without a bundled profile has no list of the shaders it compiles itself, so whatever its start compiles is taken. Azure Striker Gunvolt's stages stayed black on the
     * first visit without them. It never stops a preparation: what is not found here, the shader layer builds during play.
     */
    private List<String> discoverGlslc(Job j, String romfs) throws InterruptedException {
        try {
            if (!importsGlslc(j.pack(), false) || !importsGlslc(j.pack(), true)) return null;   // (an import no module defines is never bound)
            DumpLayout.Found found = DumpLayout.find(j.dump(), false, j.program());
            if (found.error != null) throw new IOException(found.error);
            String build = Profile.buildKey(found.version, found.buildIds);
            if (build == null || !build.equals(j.buildKey()) || !j.titleId().equals(found.titleId)) throw new IOException("the dump is not the build being prepared");
            File captured = new File(new File(getNoBackupFilesDir(), "glslc/" + j.titleId()), build + "/glslc_capture"), done = new File(captured, ".whole");   // (".done" of earlier builds: without the programs the game does not compile itself)
            boolean complete = true;
            if (!done.isFile()) {
                String own = j.program() > 0 ? DumpLayout.programRomfs(j.dump(), j.program()) : null;   // a program starts with its own files, not those it is searched with
                GpuPrepareService.Result result = bootGlslc(j, found, new File(j.profile().gamesDir, j.titleId()), own != null ? own : romfs, captured, null);
                complete = result.complete;   // (its message is in the step's log)
            }
            Set<String> outputs = validOutputs(captured);
            if (complete && !outputs.isEmpty() && !done.isFile()) Files.createFile(done.toPath());   // (nothing found: looked for again at the next preparation)
            return outputs.isEmpty() ? null : capturePaths(captured, outputs);
        } catch (IOException e) {
            stepLog(j, "Run-time shaders not captured: " + e.getMessage());
            return null;
        }
    }

    private static Set<String> validOutputs(File dir) {
        Set<String> names = new java.util.HashSet<>();
        String[] all = dir.list();
        if (all != null) for (String name : all) if (name.endsWith(".glslc") && GpuPrepareService.validOutput(new File(dir, name), name)) names.add(name);
        return names;
    }

    /** Start the game unseen until it has compiled the expected shaders, or (null) until it compiles no more. */
    private GpuPrepareService.Result bootGlslc(Job j, DumpLayout.Found found, File profile, String romfs, File captured, Set<String> expected)
            throws IOException, InterruptedException {
        // The profile gives load order. A previous pack.tsv may still name another version's modules.
        List<String> modules = new ArrayList<>(), builds = new ArrayList<>();
        File game = new File(profile, "game.tsv");
        for (String line : Files.readAllLines(game.toPath(), StandardCharsets.UTF_8)) if (line.startsWith("modules\t")) {
            for (String module : line.substring(8).trim().split("\\s+")) {
                String id = found.buildIds.get(module);
                if (id == null) continue;
                String stamp = id.substring(0, 32);
                File fixups = new File(j.pack(), module + ".fixups.tsv");
                if (!Files.readAllLines(fixups.toPath(), StandardCharsets.UTF_8).contains("# BUILD_ID\t" + stamp))
                    throw new IOException("Rewritten " + module + " differs from the dump selected for shader capture");
                modules.add(module);
                builds.add(module + "=" + stamp);
            }
            break;
        }
        if (!modules.contains("main")) throw new IOException("No main module for shader capture");
        Bundle request = new Bundle();
        File log = new File(new File(j.dir(), "logs"), "glslc.log");
        request.putString("log", log.getPath());
        request.putString("title", j.titleId());
        request.putString("pack", j.pack().getPath());
        request.putString("profile", game.getPath());
        request.putString("modules", String.join(" ", modules));
        request.putString("build", "v" + found.version + "\t" + String.join("\t", builds));
        request.putString("romfs", romfs);
        request.putString("threads", String.join("\n", DumpLayout.npdmEnv(j.dump(), j.program(), found.version)));   // as at a normal start: Gunvolt's first thread asks for 32 MiB of stack
        request.putString("capture", captured.getPath());
        File scratch = new File(getCacheDir(), "glslc-boot");
        request.putString("scratch", scratch.getPath());
        File scope = GpuCacheLease.scope(getNoBackupFilesDir(), j.titleId(), j.buildKey());
        java.util.function.BooleanSupplier cancelled = () -> stopReason != null || autoReason != null || gameNeedsGpu(j, scope);
        if (cancelled.getAsBoolean()) { main.post(this::policy); throw new InterruptedException(); }
        Files.createDirectories(captured.toPath());
        stepLog(j, "Booting to capture run-time shaders; log: " + log);
        GpuPrepareService.CaptureWatch watch = new GpuPrepareService.CaptureWatch(captured, expected, SystemClock.elapsedRealtime());
        GpuPrepareService.Result result = GpuPrepareService.run(this, request, cancelled, () -> watch.poll(SystemClock.elapsedRealtime()));
        stepLog(j, result.message);
        if (result.cancelled) { main.post(this::policy); throw new InterruptedException(); }
        return result;
    }

    private static List<String> capturePaths(File dir, Set<String> names) {
        List<String> paths = new ArrayList<>();
        for (String name : new java.util.TreeSet<>(names)) paths.add(new File(dir, name).getPath());
        return paths;
    }

    /** Whether main or an NRO of the pack imports glslcCompile, or (defines) whether a module of it holds the compiler. */
    private static boolean importsGlslc(File pack, boolean defines) throws IOException {
        String[] images = pack.list((d, n) -> n.matches(defines ? "(subsdk[0-9]+|sdk|nro[0-9]+)\\.patched\\.bin" : "main\\.patched\\.bin"));
        List<String> all = new ArrayList<>(images == null ? List.of() : List.of(images));
        File nros = new File(pack, "nro.tsv");
        if (!defines && nros.isFile()) for (String row : Files.readAllLines(nros.toPath(), StandardCharsets.UTF_8)) {
            String module = row.split("\t", 2)[0];
            if (module.matches("nro[0-9]+")) all.add(module + ".patched.bin");
        }
        for (String image : all) if (importsCompiler(new File(pack, image), defines)) return true;
        return false;
    }

    /** Patched images retain MOD0 and the ELF64 dynamic symbol table. An undefined symbol is an import. */
    private static boolean importsCompiler(File image, boolean defined) throws IOException {
        byte[] name = "glslcCompile\0".getBytes(StandardCharsets.US_ASCII);
        try (FileChannel f = FileChannel.open(image.toPath())) {
            ByteBuffer b = f.map(FileChannel.MapMode.READ_ONLY, 0, f.size()).order(ByteOrder.LITTLE_ENDIAN);
            int mod = b.getInt(4);
            if (b.getInt(mod) != 0x30444f4d) return false;   // MOD0
            int dyn = Math.addExact(mod, b.getInt(mod + 4));
            int symbols = 0, strings = 0, hash = 0;
            for (int p = dyn; b.getLong(p) != 0; p = Math.addExact(p, 16)) {
                long tag = b.getLong(p);
                if (tag == 4) hash = Math.toIntExact(b.getLong(p + 8));       // DT_HASH
                if (tag == 5) strings = Math.toIntExact(b.getLong(p + 8));    // DT_STRTAB
                if (tag == 6) symbols = Math.toIntExact(b.getLong(p + 8));    // DT_SYMTAB
            }
            if (symbols <= 0 || strings <= 0 || strings > b.limit()) return false;
            int n = hash == 0 ? (strings - symbols) / 24 : b.getInt(hash + 4);
            if (n < 0 || n > (b.limit() - symbols) / 24) throw new IOException("Invalid symbol count in " + image);
            for (int i = 1; i < n; i++) {
                int sym = symbols + i * 24;
                if (b.getShort(sym + 6) != 0 != defined) continue;
                int offset = b.getInt(sym);
                if (offset < 0 || offset > b.limit() - strings - name.length) continue;
                int pos = strings + offset, k = 0;
                while (k < name.length && b.get(pos + k) == name[k]) k++;
                if (k == name.length) return true;
            }
            return false;
        } catch (ArithmeticException | IndexOutOfBoundsException e) {
            throw new IOException("Invalid dynamic tables in " + image, e);
        }
    }

    /** One compiler output can supply several shader keys. Splitter source paths name the whole output by hash. */
    static java.util.Set<String> glslcFiles(File map, long version) throws IOException {
        java.util.Set<String> files = new java.util.HashSet<>();
        Pattern source = Pattern.compile("(?:/v" + version + ")?/glslc_capture/([0-9a-f]{16}\\.glslc)#.*");
        try (java.io.BufferedReader rows = Files.newBufferedReader(map.toPath(), StandardCharsets.UTF_8)) {
            for (String line; (line = rows.readLine()) != null;) {
                if (!line.contains("/glslc_capture/")) continue;
                String[] row = line.split("\\t", 6);
                if (row.length < 5 || !row[0].endsWith(".bin")) continue;
                Matcher m = source.matcher(row[4]);
                if (m.matches()) files.add(m.group(1));
            }
        }
        return files;
    }

    /** Job.dropMissing with a line in the step's log for each step that runs again; → those steps */
    private List<String> dropMissing(Job j, String when) {
        File cache = j.shaderCache();   // before the check: a library the pack held that went is no longer the job's
        List<String> gone = j.dropMissing(!ranNow.contains("shaders") && !engine.simulated());
        if (!gone.isEmpty()) {
            stepLog(j, "outputs missing " + when + ": " + String.join(", ", gone) + " recorded done, but "
                    + (gone.contains("rewrite") ? "the pack folder " + j.pack() + " has no complete " + String.join(", ", j.codeModules()) + " (patched.bin and its key)" : "")
                    + (gone.contains("rewrite") && gone.contains("shaders") ? " and " : "")
                    + (gone.contains("shaders") ? "no shader library v-" + BuildConfig.NX_DMSH_VK_CHAIN + " in " + cache : "")
                    + ": running " + (gone.size() == 1 ? "it" : "them") + " again (finished shader results are kept)");
            save(j, true);
        }
        return gone;
    }

    /** The profile's selected shader keys (ShaderLibs.selection), null when it has no selected set (or the engine is simulated: no repository) */
    private List<String> selection(Job j) throws IOException {
        if (engine.simulated() || j.buildKey() != null) return null;
        return ShaderLibs.selection(new File(PackNative.repo(), "titles/" + j.titleId()));
    }

    /**
     * null when the split found the shaders the app's profile lists (the rows of its shader_map.tsv), else what to do.
     * vk_android_build.py builds the keys of the profile's map from the split's package: another map means a dump with other shaders (modified, or incomplete).
     */
    private String splitMatchesProfile(Job j, File split) {
        if (engine.simulated()) return null;
        File have = new File(split, "shader_map.tsv");
        try {
            File want = j.buildKey() == null ? new File(PackNative.repo(), "titles/" + j.titleId() + "/shader_map.tsv")
                    : new File(new File(j.profile().gamesDir, j.titleId()), "shader_map.tsv");
            if (ShaderLibs.sameMap(want, have)) return null;   // row by row: the comment lines are the split tool's wording, which changed (ShaderLibs.tableRows)
            if (ShaderLibs.absentOptional(want.getParentFile(), have, j.version()) != null) return null;   // a registered build that lacks only the profile's optional shaders, or only what another listed version of the game has (the shaders step leaves them out)
        } catch (IOException | RuntimeException | UnsatisfiedLinkError e) {
            // the app's own list is missing (work() refuses a game this APK does not include, so this is an app built without the profile's tables) or the split's
            String why = "cannot compare the dump's shaders with the app's list: " + e.getMessage();
            failure = PrepareText.crashed(Tx.s(R.string.prepare_check_graphics), why);
            return why;
        }
        try {
            Outputs.delete(split);   // a Retry splits again, from the start
        } catch (IOException e) {
            Log.w(TAG, "split: " + e.getMessage());   // its step is pending: the next run's Outputs.begin tries again
        }
        Job.deleteTree(j.splitScan(this));
        j.stepState("split", "pending");
        // a file the split could not read is not the dump's fault when the phone ran out of memory reading it: say what happened (its "unreadable:" lines)
        List<String> skipped = splitSkipped(new File(new File(j.dir(), "logs"), "split.log"));
        String mem = null;
        for (String w : skipped) if (w.contains("MemoryError")) { mem = w; break; }
        String log = "Log: " + new File(new File(j.dir(), "logs"), "split.log");
        if (mem != null) {
            failure = new PrepareText.Failure(Tx.s(R.string.prepare_the_phone_ran_out_of).trim(), "Left out: " + mem + "\n" + log, PrepareText.FIX_RETRY);
            return "the phone ran out of memory while finding the shaders in " + mem.replaceFirst(":.*", "") + " (its shaders were left out). Close other apps, then Retry";
        }
        if (!skipped.isEmpty()) {
            // Try anyway splits again and takes the result without the profile's check (splitMatchesProfile), the files that did not read left out
            failure = new PrepareText.Failure(Tx.s(R.string.prepare_some_files_of_your_game),
                    "Not read (" + skipped.size() + "): " + String.join("\n", skipped) + "\n" + log, PrepareText.FIX_ANYWAY);
            return "the split could not read " + skipped.size() + (skipped.size() == 1 ? " file" : " files") + " of the dump (" + skipped.get(0)
                    + "), so its shaders are not the ones this app knows for " + j.name() + ". The file may be damaged: dump the game again, then Retry";
        }
        failure = PrepareText.shadersDiffer(j.name(), Profile.versionName(j.version()), "The split's " + have.getName() + " differs from the app's titles/" + j.titleId()
                + "/shader_map.tsv.\n" + log);
        return "the dump's shaders are not the ones this app knows for " + j.name() + " (" + Profile.versionName(j.version()) + ", " + have.getName()
                + " differs). The dump may be incomplete or modified: dump the game again, then Retry";
    }

    /** The files the last split left out and why: its "unreadable: <file>: <reason>" lines after the log's last "== " header (shader_split.py); empty when none or no log */
    static List<String> splitSkipped(File log) {
        List<String> out = new java.util.ArrayList<>();
        try {
            for (String l : Files.readAllLines(log.toPath(), StandardCharsets.UTF_8)) {
                if (l.startsWith("== ")) out.clear();
                else if (l.startsWith("unreadable: ")) out.add(l.substring(12).trim());
            }
        } catch (IOException | RuntimeException e) {
            Log.w(TAG, "split log: " + e);
        }
        return out;
    }

    /** Whether the split's package holds the code of every selected shader: a package written with DM_SPLIT_SELECTED lists its keys in pkg/selected.txt; a full one has none */
    static boolean splitHolds(File split, List<String> selected) {
        File f = new File(new File(split, "pkg"), "selected.txt");
        if (!f.isFile()) return true;
        if (selected == null) return false;
        try {
            java.util.Set<String> have = new java.util.HashSet<>(Files.readAllLines(f.toPath(), StandardCharsets.UTF_8));
            return have.containsAll(selected);
        } catch (IOException e) {
            return false;
        }
    }

    /** Reads the step's log as it grows: progress lines into the job, the reason for a failure's message (the last [RED] line, or a traceback's: PrepareText.StopReason) */
    private final class Tail extends Thread {
        private final Job j;
        private final String step;
        private final File log;
        private volatile boolean done;
        private long pos;
        private String rewriteModule;
        private final StringBuilder partial = new StringBuilder();
        private final PrepareText.StopReason stop = new PrepareText.StopReason();

        Tail(Job j, String step, File log) {
            super("nxpack-tail");
            this.j = j;
            this.step = step;
            this.log = log;
            pos = log.length();
        }

        @Override public void run() {
            while (!done) {
                if (!read()) SystemClock.sleep(300);
            }
            while (read()) { /* Drain the finished tool's log through its summary. */ }
        }

        void finish() {
            done = true;
            boolean interrupted = false;
            while (isAlive()) {
                try { join(); }
                catch (InterruptedException e) { interrupted = true; }
            }
            if (interrupted) Thread.currentThread().interrupt();
        }

        /** True when another chunk was already available. */
        private boolean read() {
            boolean more;
            try (RandomAccessFile f = new RandomAccessFile(log, "r")) {
                long len = f.length();
                if (len <= pos) return false;
                f.seek(pos);
                byte[] b = new byte[(int) Math.min(len - pos, 1 << 20)];
                f.readFully(b);
                pos += b.length;
                more = pos < len;
                partial.append(new String(b, StandardCharsets.UTF_8));
            } catch (IOException e) {
                return false;
            }
            int start = 0, nl;
            boolean changed = false;
            boolean rewriteProgress = false;
            while ((nl = partial.indexOf("\n", start)) >= 0) {
                String line = partial.substring(start, nl).trim();
                start = nl + 1;
                PrepareProgress.Line progress = PrepareProgress.parse(line);
                Matcher st = STAGE.matcher(line);
                if (progress != null) {
                    j.stepProgress(step, progress);
                    rewriteProgress |= rewriteModule != null && progress.kind.equals("code");
                    changed = true;
                } else if (st.find()) {
                    String text = st.group(1).trim();
                    if (step.equals("rewrite")) {
                        rewriteModule = PrepareProgress.module(text);
                        rewriteProgress = false;
                    }
                    j.stepNote(step, text);
                    changed = true;
                } else if (stop.line(line)) {
                    long[] miss = PrepareText.missingShaders(line);   // Try anyway: shaders this game version lacks, said once the game is ready (Ondevice.addGame)
                    if (miss != null) { j.shadersMissing(miss[0], miss[1]); changed = true; }
                }
            }
            partial.delete(0, start);
            if (rewriteProgress) readRewritePhase();
            if (changed) save(j, false);
            return more;
        }

        /** The packer forwards a weighted count and keeps the phase in the module log.
         * Read only after a count for this module, when its log has been opened for this attempt. */
        private void readRewritePhase() {
            File moduleLog = new File(j.pack(), "rewrite_" + rewriteModule + ".log");
            try (RandomAccessFile f = new RandomAccessFile(moduleLog, "r")) {
                long length = f.length();
                byte[] end = new byte[(int) Math.min(length, 16_384)];
                f.seek(length - end.length);
                f.readFully(end);
                String phase = PrepareProgress.rewritePhase(new String(end, StandardCharsets.UTF_8));
                if (!phase.isEmpty()) j.rewritePhase(phase);
            } catch (IOException ignored) { /* The packer can reopen the log to repeat a module. */ }
        }

        /** Why the step stopped, read once the tool is done (finish): null when its log gave no reason */
        String reason() { return stop.reason; }
    }

    // ---- State out: job.json, the notification, the launcher ----

    private volatile String writeError;
    private boolean queueFailed;   // never rewrite the line after a failed promotion

    private void clearWriteError() { writeError = null; queueFailed = false; }

    private void writeFailed(File file, Exception error) {
        Log.e(TAG, "Could not save " + file, error);
        if (writeError != null) return;
        String message = Tx.s(R.string.err_could_not_save_job, file + " (" + error.getMessage() + ")");
        writeError = message;
        stopReason = "storage";
        Thread interrupted = worker;
        main.post(() -> {
            if (interrupted != null && worker == interrupted) requestStop("storage");
            android.widget.Toast.makeText(this, message, android.widget.Toast.LENGTH_LONG).show();
        });
    }

    /** Report only saved progress. When the queue failed, the job itself can still record the pause for Home. */
    private void showWritePause(Job current) {
        Job saved = readJob(current.file.getPath());
        job = saved;
        if (saved == null) return;   // storage went away: the notification shows only the error
        if (!"done".equals(saved.state())) {
            saved.state("paused", "storage", null);
            saved.reasonDetail(writeError);
            if (queueFailed) try { saved.save(); }
            catch (IOException | SecurityException e) { Log.w(TAG, "Cannot record the pause: " + e); }
        }
        publish(saved, true);
    }

    /** Only the worker unwinds. A write from the log reader or service thread asks the worker to stop instead. */
    private static final class WriteStopped extends RuntimeException {
        private static final long serialVersionUID = 1;
    }

    private void save(Job j, boolean force) {
        if (!checkpoint(j, force) && Thread.currentThread() == worker) throw new WriteStopped();
    }

    /** Writes job.json (at most every 2 s unless forced) and tells the notification and the launcher. */
    private boolean checkpoint(Job j, boolean force) {
        long now = SystemClock.elapsedRealtime();
        synchronized (this) {
            if (writeError != null) return false;
            if (force || now - lastSave >= 2000) {
                try {
                    synchronized (j) {
                        // A late step update, including the 20-second stop timer, cannot undo Pause.
                        if (worker != null && j == job && ("user".equals(stopReason) || "timeout".equals(stopReason))
                                && !"done".equals(j.state()) && !"failed".equals(j.state()) && !"storage".equals(j.reason()))
                            j.state("paused", stopReason, null);
                        j.saveProgress(this, force);
                    }
                    lastSave = now;
                } catch (IOException | SecurityException e) {
                    writeFailed(j.file, e);
                    return false;
                }
            }
        }
        main.post(() -> { if (writeError == null) publish(j, force); });
        return true;
    }

    private void publish(Job j, boolean force) {
        if (j == null || worker != null && (j != job || writeError != null)) return;
        long now = SystemClock.elapsedRealtime();
        if (force || now - lastSend >= 250) {
            lastSend = now;
            Message m = Message.obtain(null, MSG_STATE);
            Bundle b = new Bundle();
            b.putString("job", j.json());
            b.putString("file", j.file.getPath());
            b.putBoolean("alive", worker != null);
            m.setData(b);
            for (Messenger c : clients) {
                try {
                    c.send(Message.obtain(m));
                } catch (RemoteException e) {
                    clients.remove(c);
                }
            }
        }
        if (worker != null && (force || now - lastNote >= 1000)) {
            lastNote = now;
            nm.notify(NOTE, note(j));
        }
    }

    private boolean handle(Message m) {
        switch (m.what) {
            case MSG_REGISTER:
                if (m.replyTo != null) {
                    clients.add(m.replyTo);
                    if (job != null) publish(job, true);
                }
                return true;
            case MSG_UNREGISTER:
                clients.remove(m.replyTo);
                return true;
            default:
                return false;
        }
    }

    private Notification note(Job j) {
        Intent open = App.home(this).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        Notification.Builder b = new Notification.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_banana_mono).setOnlyAlertOnce(true)
                .setCategory(Notification.CATEGORY_PROGRESS).setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE)
                .setContentIntent(PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT));
        String name = j == null ? Tx.s(R.string.prepare_a_game) : j.name();
        String sim = engine.simulated() ? Tx.s(R.string.prepare_simulated) : "";
        b.setContentTitle(name + sim);
        if (j == null) {
            String text = Tx.s(writeError == null ? R.string.job_setup : R.string.job_failed);
            return b.setContentText(text).setStyle(new Notification.BigTextStyle().bigText(writeError == null ? text : writeError)).build();
        }
        String state = j.state();
        int pct = j.percent();
        int i = j.current();
        if (state.equals("done")) {
            long room = ComputeProgress.partsRoom(this, j.titleId(), j.buildKey());
            String full = room > 0 ? Tx.s(R.string.compute_short, SaveStore.size(room)) : Tx.s(R.string.prepare_open_and_tap_play);
            return b.setContentText(Tx.s(R.string.home_ready)).setStyle(new Notification.BigTextStyle().bigText(full)).setAutoCancel(true).build();
        }
        boolean running = state.equals("running") && worker != null;
        boolean waiting = state.equals("paused") && worker != null;   // the policy's pause: it goes on by itself
        boolean failed = state.equals("failed");
        String shortText = Tx.s(running ? R.string.job_setup : waiting ? R.string.job_wait : failed ? R.string.job_failed : R.string.job_hold);
        String full = j.summary(false);
        if (running) {
            String eta = Job.etaText(j.shadersEta());
            full += (eta.isEmpty() ? "" : " · " + eta) + j.quietText();
        }   // The sheet keeps storage paths and device readings.
        b.setContentText(shortText).setSubText(Tx.s(R.string.prepare_progress_percent, pct))
                .setStyle(new Notification.BigTextStyle().bigText(full));
        String target = identifier(j);
        Intent pause = new Intent(this, PackService.class).setAction(ACTION_PAUSE).setIdentifier(target).putExtra(EXTRA_FROM, "notification").putExtra(EXTRA_JOB, j.file.getPath());
        Notification.Action pauseAction = new Notification.Action.Builder(null, Tx.s(R.string.prepare_pause),
                PendingIntent.getService(this, 1, pause, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT)).build();
        if (waiting) {
            b.setOngoing(true).addAction(pauseAction);
            return b.build();
        }
        if (running) {
            b.setProgress(100, pct, false);
            b.setOngoing(true).addAction(pauseAction);
        } else {
            b.setOngoing(false);
            boolean inPack = PackPolicy.resumeInPack(android.os.Build.VERSION.SDK_INT, false, state, j.reason());
            if (inPack) b.addAction(pauseAction);
            Intent resume = new Intent(this, inPack ? PrepareResumeActivity.class : PackService.class).setAction(ACTION_START).setIdentifier(target).putExtra(EXTRA_JOB, j.file.getPath());
            int flags = PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT;
            PendingIntent action = inPack ? PendingIntent.getActivity(this, 2, resume, flags) : PendingIntent.getForegroundService(this, 2, resume, flags);
            b.addAction(new Notification.Action.Builder(null, Tx.s(state.equals("failed") ? R.string.prepare_retry : R.string.prepare_resume), action).build());
        }
        return b.build();
    }

    // ---- Remove game (Ondevice.stopFor) ----

    private int drop(Intent intent, int startId) {
        String dump = intent.getStringExtra(EXTRA_DUMP), pack = intent.getStringExtra(EXTRA_PACK);
        android.os.ResultReceiver reply = replyReceiver(intent, EXTRA_DROP_REPLY);
        List<String> waiting = PrepareLine.queued(this), left = new ArrayList<>(waiting);
        left.removeIf(p -> uses(readJob(waiting, p), dump, pack));
        String active = PrepareLine.active(this);
        if (worker != null) {
            if (left.size() < waiting.size()) storeQueue(left, active);
            if (uses(job, dump, pack)) {
                logPause(job, "Remove game");
                dropReply = reply;
                requestStop("user");
            } else if (reply != null) reply.send(0, null);
            return restartWithQueue();
        }
        boolean cut = active != null && uses(readJob(waiting, active), dump, pack), held = PrepareLine.awaitingCharge(this);
        if (cut || left.size() < waiting.size()) storeQueue(left, cut ? null : active);
        File shown = Job.remembered(this);
        if (shown != null && uses(readJob(shown.getPath()), dump, pack)) {
            nm.cancel(NOTE);   // its "paused" notification would resume it
            Job.remember(this, null);   // else the next job leaves a card for it on Home (Job.remember)
        }
        boolean next = cut && !held && !left.isEmpty() && startNext();
        if (reply != null) reply.send(0, null);
        if (next) return restartWithQueue();
        stopSelf(startId);
        return START_NOT_STICKY;
    }

    public static boolean uses(Job j, String dump, String pack) {
        return j != null && (GameList.samePath(dump, j.dump().getPath()) || GameList.samePath(pack, j.pack().getPath()));
    }

    /** Ends every preparation of this game and waits for it, off the main thread; false when it did not end */
    public static boolean drop(Context c, String dump, String pack) {
        for (int i = 0; i < 2; i++) {   // a tool that hangs goes with the process after 20 s (requestStop), and the answer with it: asked again
            java.util.concurrent.CountDownLatch done = new java.util.concurrent.CountDownLatch(1);
            try {
                c.startService(new Intent(c, PackService.class).setAction(ACTION_DROP).putExtra(EXTRA_DUMP, dump).putExtra(EXTRA_PACK, pack)
                        .putExtra(EXTRA_DROP_REPLY, new android.os.ResultReceiver(null) {
                            @Override protected void onReceiveResult(int code, Bundle data) { done.countDown(); }
                        }));
                if (done.await(25, java.util.concurrent.TimeUnit.SECONDS)) return true;
            } catch (InterruptedException | RuntimeException e) {
                Log.w(TAG, "Remove game: the preparation was not stopped: " + e);
                return false;
            }
        }
        return false;
    }

    public static int shaderWorkerLimit(Context c, int requested) {
        android.app.ActivityManager.MemoryInfo m = new android.app.ActivityManager.MemoryInfo();
        c.getSystemService(android.app.ActivityManager.class).getMemoryInfo(m);
        return PackPolicy.shaderWorkers(requested, Runtime.getRuntime().availableProcessors(), m.availMem, m.threshold, m.lowMemory);
    }
}
