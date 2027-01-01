"""Exercise the import client's actual Java method with a scheduled Binder test double.

The compiler can reply before its process exits. Completion and cancellation must
both await that exit, and cancellation must survive a policy change after it fires.
The APK build separately checks the complete service against the Android SDK.
"""
from contextlib import ExitStack
import re
import select
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from zipfile import ZipFile, ZipInfo
import launcher_src

REPO = Path(__file__).resolve().parents[2]
SERVICE = launcher_src.APP / 'ondevice/java/dev/nxnative/android/GpuPrepareService.java'

HARNESS = r'''
import java.io.*;
import java.nio.*;
import java.nio.file.Files;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;
import java.util.function.BooleanSupplier;

class Looper {
    static final ExecutorService main = Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "test-main"); t.setDaemon(true); return t;
    });
    static Looper getMainLooper() { return new Looper(); }
}
class Handler {
    interface Callback { boolean handle(Message m); }
    Callback callback;
    Handler(Looper l) {}
    Handler(Looper l, Callback c) { callback = c; }
    void post(Runnable r) { Looper.main.execute(r); }
}
class Bundle extends HashMap<String, String> {
    void putString(String k, String v) { put(k, v); }
    String getString(String k) { return get(k); }
    void putInt(String k, int v) { put(k, Integer.toString(v)); }
    int getInt(String k) { return Integer.parseInt(getOrDefault(k, "0")); }
}
class Message {
    Messenger replyTo;
    Bundle data; int what;
    static Message obtain(Object unused, int what) { Message m = new Message(); m.what = what; return m; }
    Bundle getData() { return data; }
    void setData(Bundle b) { data = b; }
}
class RemoteException extends Exception {}
class IBinder {
    interface DeathRecipient { void binderDied(); }
    DeathRecipient recipient;
    final CountDownLatch requested = new CountDownLatch(1);
    Messenger reply;
    final CountDownLatch stop = new CountDownLatch(1);
    boolean dead;
    synchronized boolean isBinderAlive() { return !dead; }
    synchronized void linkToDeath(DeathRecipient r, int flags) throws RemoteException {
        if (dead) throw new RemoteException();
        recipient = r;
    }
    synchronized void die() { dead = true; if (recipient != null) recipient.binderDied(); }
    void finish(String outcome) throws RemoteException {
        Message m = new Message(); Bundle b = new Bundle(); b.putString("result", "compiled"); b.putString("outcome", outcome);
        if (outcome.equals("failed") || outcome.equals("storage")) b.putInt("nativeError", -28);
        m.setData(b);
        reply.send(m);
    }
}
class Messenger {
    Handler handler; IBinder binder;
    Messenger(Handler h) { handler = h; }
    Messenger(IBinder b) { binder = b; }
    void send(Message m) throws RemoteException {
        if (handler != null) handler.post(() -> handler.callback.handle(m));
        else if (m.what == GpuPrepareService.STOP) binder.stop.countDown();
        else { binder.reply = m.replyTo; binder.requested.countDown(); }
    }
}
class ComponentName {}
class Intent { Intent(Context c, Class<?> cls) {} }
interface ServiceConnection {
    void onServiceConnected(ComponentName n, IBinder b);
    void onServiceDisconnected(ComponentName n);
    void onBindingDied(ComponentName n);
    void onNullBinding(ComponentName n);
}
class Context {
    static final int BIND_AUTO_CREATE = 1;
    final IBinder binder = new IBinder();
    final CountDownLatch unbound = new CountDownLatch(1);
    String mode = "connected"; volatile ServiceConnection delayed;
    String getPackageName() { return "test"; }
    ActivityManager getSystemService(Class<ActivityManager> cls) { return new ActivityManager(binder); }
    boolean bindService(Intent i, ServiceConnection c, int flags) {
        if (mode.equals("refused")) return false;
        if (mode.equals("delayed")) { delayed = c; return true; }
        Looper.main.execute(() -> {
            if (mode.equals("null")) c.onNullBinding(new ComponentName());
            else c.onServiceConnected(new ComponentName(), binder);
        });
        return true;
    }
    void unbindService(ServiceConnection c) {
        unbound.countDown();
        if (mode.equals("refused")) throw new IllegalArgumentException("never bound");
    }
}
class ActivityManager {
    static class RunningAppProcessInfo {
        String processName = "test:gpu_prepare"; int uid = 7, pid;
    }
    final IBinder binder;
    ActivityManager(IBinder binder) { this.binder = binder; }
    List<RunningAppProcessInfo> getRunningAppProcesses() {
        RunningAppProcessInfo p = new RunningAppProcessInfo();
        p.pid = System.identityHashCode(binder);
        TestProcess.workers.put(p.pid, binder);
        return List.of(p);
    }
}
class TestProcess {
    static final Map<Integer, IBinder> workers = new ConcurrentHashMap<>();
    static int myUid() { return 7; }
    static boolean confirmKill = true;
    static int kills;
    static void killProcess(int pid) { kills++; if (confirmKill) workers.get(pid).die(); }
}
class SystemClock { static volatile long step; static long now; static synchronized long elapsedRealtime() { return now += step; } }
class Job {
    static int disconnects;
    long gpuSeen() { return 5; }
    static int error;
    void gpuError(int code) { error = code; }
    void gpuDisconnected(long from, long to) {
        if (from <= 0 || from > to) throw new AssertionError("invalid compiler interval");
        disconnects++;
    }
    String titleId() { return "0400000000000000"; }
    File pack() { return new File("pack"); }
    File dir() { return new File("job"); }
    static void deleteTree(File f) { f.delete(); }
}

public class GpuPrepareService {
METHOD
    static void check(boolean b, String message) { if (!b) throw new AssertionError(message); }
    static void await(CountDownLatch l) throws Exception { check(l.await(3, TimeUnit.SECONDS), "callback did not arrive"); }
    static FutureTask<Result> start(Context c, AtomicBoolean cancel) {
        Job.error = 0;
        FutureTask<Result> f = new FutureTask<>(() -> run(c, new Job(), cancel::get));
        new Thread(f).start(); return f;
    }
    public static void main(String[] args) throws Exception {
        GpuPrepareService gpu = new GpuPrepareService();
        gpu.openLog(0);
        gpu.openLog(-1);
        gpu.openLog(-28);
        check(gpu.prepare(1).equals("again"), "wrong retry");
        check(gpu.prepare(0).equals("complete"), "lost completed pass");
        check(gpu.prepare(-3).equals("failed"), "lost checkpoint failure");
        check(gpu.prepare(-28).equals("storage"), "lost full disk");
        Context c = new Context(); AtomicBoolean cancel = new AtomicBoolean();
        FutureTask<Result> f = start(c, cancel);
        await(c.binder.requested); c.binder.finish("complete"); await(c.binder.stop); await(c.unbound);
        check(!f.isDone(), "reply exposed completion before compiler exit");
        c.binder.die(); Result r = f.get(3, TimeUnit.SECONDS);
        check(r.complete && !r.cancelled && r.message.equals("compiled"), "lost successful reply");

        c = new Context(); cancel = new AtomicBoolean(); f = start(c, cancel);
        await(c.binder.requested); cancel.set(true); await(c.binder.stop); await(c.unbound);
        check(!f.isDone(), "cancel exposed completion before compiler exit");
        cancel.set(false); c.binder.die(); r = f.get(3, TimeUnit.SECONDS);
        check(r.cancelled, "forgot cancellation when policy cleared");

        for (String mode : new String[]{"busy", "failed", "again", "storage"}) {
            c = new Context(); f = start(c, new AtomicBoolean());
            await(c.binder.requested); c.binder.finish(mode); await(c.unbound);
            c.binder.die(); r = f.get(3, TimeUnit.SECONDS);
            check(!r.complete && r.cancelled == mode.equals("busy"), "wrong resume/failure semantics for " + mode);
            check(r.again == mode.equals("again"), "lost retry policy for " + mode);
            check(!r.disconnected, "a reply was mistaken for a disconnect");
            boolean nativeFailure = mode.equals("failed") || mode.equals("storage");
            check(Job.error == (nativeFailure ? -28 : 0), "wrong checkpoint status for " + mode);
            check(r.storageFull == mode.equals("storage"), "lost full disk for " + mode);
        }
        check(Job.disconnects == 0, "a planned restart or cancellation is not a compiler loss");
        c = new Context(); f = start(c, new AtomicBoolean());
        await(c.binder.requested); c.binder.die();
        r = f.get(3, TimeUnit.SECONDS);
        check(!r.cancelled && !r.complete && r.again && r.disconnected, "compiler death must retry the pass");
        check(r.message.contains("process exited before returning a result"), "missing compiler exit reason");
        check(r.message.contains(new File("job/logs/gpu.log").getPath()), "missing GPU log path");
        check(Job.disconnects == 1, "missing interval for an unexpected compiler exit");
        await(c.unbound);
        StallWatch w = new StallWatch(); long at = 0;
        for (int i = 0; i < 2; i++) {   // each limit once, anew after progress
            List<Integer> steps = new ArrayList<>();
            for (int s = 0; s <= 9; s++) { int step = w.poll(i, at += 1000); if (step != 0) { steps.add(s); steps.add(step); } }
            check(steps.equals(List.of(2, StallWatch.LOOK_MS, 4, StallWatch.END_MS)), "stall watch: " + steps);
        }
        w = new StallWatch(); w.poll(1, 0); check(w.poll(1, 7200_000) == 0, "a frozen phone is no stall");
        File thread = new File(args[0], "7"); thread.mkdirs();
        Files.write(new File(thread, "stat").toPath(), "7 (nx) gpu) R 1 1 0 0 -1 0 0 0 0 0 4100 100 0 0".getBytes());
        check(threads(new File(args[0])).equals("nx) gpu R 42") && threads(new File(args[0], "none")).equals("not readable"), threads(new File(args[0])));
        int kills = TestProcess.kills; SystemClock.step = 1000;
        c = new Context(); f = start(c, new AtomicBoolean()); r = f.get(5, TimeUnit.SECONDS); SystemClock.step = 0;
        check(TestProcess.kills == kills + 1 && r.again && r.disconnected, "a stuck compiler is ended and the pass goes on");
        check(r.message.contains("no progress for") && Job.disconnects == 2, "stall not told: " + r.message);
        Job.disconnects = 1;
        for (String mode : new String[]{"null", "refused"}) {
            c = new Context(); c.mode = mode; f = start(c, new AtomicBoolean());
            r = f.get(3, TimeUnit.SECONDS); await(c.unbound);
            String reason = mode.equals("null") ? "empty binding" : "could not bind";
            check(!r.again && r.message.contains(reason), "wrong failure reason for " + mode);
        }
        c = new Context(); c.mode="delayed"; cancel=new AtomicBoolean(); f=start(c,cancel);
        while (c.delayed == null) Thread.sleep(2);
        cancel.set(true); await(c.unbound); check(f.get(3, TimeUnit.SECONDS).cancelled, "cancel while binding");
        c.delayed.onServiceConnected(new ComponentName(), c.binder);
        check(c.binder.requested.getCount()==1, "late service connection started a cancelled compiler");
        c = new Context(); f = start(c, new AtomicBoolean(true));
        check(f.get(3, TimeUnit.SECONDS).cancelled, "pre-cancel must stop before binding");
        check(c.unbound.getCount() == 1, "pre-cancel unexpectedly bound");
        check(Job.disconnects == 1, "binding failure counted as a lost compiler");
        System.out.println("ok: completion, cancellation, policy clear, crash, null/refused binding, pre-cancel");
    }
}
'''

def client_source(service):
    opened = service[service.index('File log = new File(request.getString("log"));'):service.index('List<String> env = new ArrayList<>();')]
    native = service[service.index('int rc = Native.prepareCompute('):service.index('result = "GPU import preparation returned')]
    prepare = r'''
    static class PackService { static int shaderWorkerLimit(GpuPrepareService c, int cap) { return cap; } }
    interface PackEngine { int NO_SPACE = -28; }
    static class Native {
        static int rc, limit;
        static int openLog(String file) { return rc; }
        static int prepareCompute(java.util.function.IntSupplier workers) { limit = workers.getAsInt(); return rc; }
    }
    void openLog(int code) {
        Native.rc = code;
        String outcome = "failed";
        Bundle data = new Bundle(), request = new Bundle();
        request.putString("log", "example.log");
        try {
''' + opened + '''
            check(code == 0, "continued after log failure");
        } catch (IOException e) {
            check(code != 0, "rejected valid log");
        }
        check(data.getInt("nativeError") == code, "lost log open failure");
        check(outcome.equals(code == PackEngine.NO_SPACE ? "storage" : "failed"), "wrong log open status");
    }
    String prepare(int code) {
        Native.rc = code; int requested = 3;
        String outcome;
        Bundle data = new Bundle();
''' + native + '''
        check(Native.limit == requested, "wrong checkpoint limit");
        check(data.getInt("nativeError") == Math.min(code, 0), "wrong native error in reply");
        return outcome;
    }
'''
    method = service[service.index('    static final int STOP'):service.rfind('}')]
    return prepare + method.replace('android.app.ActivityManager', 'ActivityManager').replace('android.os.Process', 'TestProcess')


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class GpuPrepareClient(unittest.TestCase):
    def test_lifecycle(self):
        service = SERVICE.read_text()
        method = service[service.index('    static void reapCaptureTemps'):service.index('    @Override public IBinder')] + client_source(service)
        with tempfile.TemporaryDirectory() as d:
            java = Path(d) / 'GpuPrepareService.java'
            java.write_text(HARNESS.replace('METHOD', method.replace('5 * 60_000', '2000').replace('20 * 60_000', '4000')))
            subprocess.run(['javac', '-d', d, str(java)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', d, 'GpuPrepareService', d + '/task'], capture_output=True, text=True, timeout=15)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('ok:', r.stdout)

    def test_wake_lock_is_renewed_while_the_worker_runs(self):
        """A step longer than one term of the wake lock: each look at the policy starts the term again, excluding waits and idle time."""
        java = SERVICE.parent
        worker = (java / 'PackService.java').read_text()
        policy = worker[worker.index('    private float headroom()'):worker.index('    // ---- The job ----')]
        wait = worker[worker.index('    private boolean waitWhileAuto('):worker.index('    /** The open descriptors')]
        restart = worker[worker.index('    private static boolean recoverable('):worker.index('    static boolean joinsChargingQueue(')]
        restart += worker[worker.index('    private static boolean canCharge('):worker.index('    /** ChargingPrepare')]
        stop = worker[worker.index('    private void requestStop('):worker.index('        Thread w = worker;', worker.index('    private void requestStop('))] + '    }\n'
        interval = '\n'.join(l for l in worker.splitlines() if re.search(r'static final long PLAY_(POLL|STOP)_MS =', l))
        poll = interval + '\n' + worker[worker.index('    private final Runnable playPoll'):worker.index('    @Override public void onCreate()')]
        paused = worker[worker.index('            } else if (stopReason != null) {', worker.index('    private void work()')):worker.index('        } catch (WriteStopped e)')]
        source = 'package dev.nxnative.android;\nimport java.util.concurrent.*;\npublic class Renew {\n' + poll + policy + wait + restart + stop + """
    Renew main = this, pm = this;
    int stopWaits, ended;
    void postDelayed(Runnable task, long delay) {
        if (task == playStop) { check(delay == PLAY_STOP_MS, "time to stop"); stopWaits++; }
        else check(task == playPoll && delay <= 1000, "a game waits for this look");
    }
    void removeCallbacks(Runnable task) { check(task == playStop, "unexpected stop"); }
    boolean restartsItself() { return true; } void endProcess(Job j, String why) { ended++; }
    int measured, calls;
    int getCurrentThermalStatus() {
        calls++;
        if (measured < 0) throw new IllegalStateException("unavailable");
        return measured;
    }
    float getThermalHeadroom(int seconds) { return 1.5f; }
    static final long WAKE_MS = 1;
    static class SystemClock { static long now; static long elapsedRealtime() { return now; } }
    static class android { static class os {
        static class ResultReceiver {}
        static class Build { static class VERSION { static int SDK_INT = 35; } }
    } }
    android.os.ResultReceiver recheckReply;
    static class Job {
        boolean gpu;
        boolean gpuPhase() { return gpu; }
        String state = "running", reason, file;
        static String reasonText(String s) { return s; }
        String state() { return state; } String reason() { return reason; }
        void state(String s, String r, String error) { state = s; reason = r; }
        void reasonDetail(String detail) {}
        boolean manual;
        boolean gpuUserPaused() { return manual; }
        boolean interruptedGpuPass() { return gpu; }
        boolean gpuRecheck() { return false; }
        boolean apkChanged() { return false; } int next() { return -1; }
        void endedAll() {} void resumeGpuByUser() {}
        static void remember(Renew r, String file) {}
    }
    static class PackLock { static void yieldJob() {} static void reclaimJob() {} }
    boolean otherDone(Job j) { return true; } void endForPlay(Job j, String r) {}
    final CountDownLatch paused = new CountDownLatch(1);
    void save(Job j, boolean force) { if ("battery".equals(j.reason)) paused.countDown(); }
    boolean continued, shuttingDown;
    void work() {
        Job j = job;
        try {
            if (waitWhileAuto(j)) {
                continued = true;
            """ + paused + """
        } catch (InterruptedException e) { throw new AssertionError(e); }
    }
    static class Log { static void i(String t, String m) {} }
    static class Engine { int stops; void interrupt() { stops++; } }
    static class ExitWatch { static boolean playing; static boolean gameRunning(Object o) { return playing; } }
    """ + launcher_src.settings('static class', ONLY_CHARGING='Boolean false') + """
    static class Wake { volatile boolean held = true; int renewed, released; void release() { held = false; released++; } boolean isHeld() { return held; } void acquire(long ms) { held = true; renewed++; } }
    static final String TAG = ""; final Object lock = new Object(); final Engine engine = new Engine(); final Wake wake = new Wake();
    Job job = new Job(); Thread worker; boolean gpuRecheckOnly, inTool, charging; int batteryPct = 50;
    volatile String autoReason, stopReason;
    void stepLog(Job j, String m) {} void stopDecoder() {}
    static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }
    public static void main(String[] a) throws Exception {
        Renew r = new Renew();
        if (a.length > 0) {
            r.charging = true;
            if (a[0].equals("restart")) {
                r.job.state("paused", "thermal", null);
                check(recoverable(r.job, true) && canCharge(r.job), "service forgot the automatic wait");
                r.job.manual = r.job.gpu = true;
                check(!recoverable(r.job, true) && !canCharge(r.job), "overrode a manual GPU pause");
                r.job.manual = r.job.gpu = false;
                for (int status = -1; status <= 6; status++) {
                    Renew fresh = new Renew(); fresh.measured = status;
                    check(fresh.readings().startsWith("thermal status " + status + " "), "missing diagnostic");
                    fresh.prepareWorker(r.job, false, false, null);
                    fresh.worker.setDaemon(true); fresh.worker.start(); fresh.worker.join(1000);
                    check(fresh.continued, "stalled after legacy pause at " + status);
                    check(fresh.autoReason == null, "restart at " + status);
                }
                Renew busy = new Renew(); busy.measured = 3; ExitWatch.playing = true;
                busy.prepareWorker(r.job, false, false, null);
                check("play".equals(busy.autoReason), "game lost priority on restart");
                ExitWatch.playing = false; busy.policy();
                check(busy.autoReason == null, "wait after play");
                r.job.state("paused", "user", null);
                check(!recoverable(r.job, true) && !canCharge(r.job), "restarted the player's pause");
                return;
            }
            r.prepareWorker(r.job, false, false, null);
            r.inTool = true;
            for (int status : new int[]{2, 3, 2, 3, 4, 5, 6, -1}) {
                r.measured = status;
                r.playPoll.run();
                check(r.autoReason == null && r.engine.stops == 0, "stopped tool at " + status);
            }
            check(r.calls == 0, "polled temperature while working");
            r.charging = false; r.batteryPct = 8; r.policy();
            check("battery".equals(r.autoReason) && r.engine.stops == 1, "did not interrupt on low battery");
            r.inTool = false;
            r.worker.setDaemon(true); r.worker.start();
            check(r.paused.await(2, TimeUnit.SECONDS) && !r.wake.held, "did not release lock while paused");
            boolean stop = !a[0].equals("cycle");
            if (stop) r.requestStop(a[0].equals("player") ? "user" : "timeout");
            else { r.charging = true; r.policy(); }
            r.worker.join(1000);
            check(!r.worker.isAlive() && r.continued == !stop, "wrong owner after battery wait");
            if (!stop) check(r.wake.held && r.autoReason == null, "did not resume");
            if (stop) check((a[0].equals("player") ? "user" : "timeout").equals(r.job.reason()) && !recoverable(r.job, true), "lost stop");
            return;
        }
        int calls = r.calls;
        r.policy(); check(r.wake.renewed == 0 && r.calls == calls, "idle service polled or took the wake lock");
        r.worker = new Thread(() -> { try { Thread.sleep(60_000); } catch (InterruptedException e) { } }); r.worker.start();
        r.policy(); r.policy(); check(r.wake.renewed == 2, "a running step");
        r.batteryPct = 10; r.policy(); check(r.wake.renewed == 2, "a pause");
        r.batteryPct = 50; r.wake.held = false; r.policy(); check(!r.wake.held, "a lock the worker let go");
        r.worker.interrupt();
        r.worker.join();
        Setting.ONLY_CHARGING.now = true;
        for (boolean recheck : new boolean[] {false, true}) {
            r.gpuRecheckOnly = recheck;
            r.policy(); check("charger".equals(r.autoReason), "off charger, recheck=" + recheck);
            r.charging = true; r.policy(); check(r.autoReason == null, "connected");
            r.charging = false; r.policy(); check("charger".equals(r.autoReason), "unplugged again");
        }
        Setting.ONLY_CHARGING.now = false; r.policy(); check(r.autoReason == null, "preference turned off");
        r.gpuRecheckOnly = false;
        ExitWatch.playing = r.inTool = true; r.policy(); check(r.stopWaits == 1, "a game's start gives the tool its time");
        r.inTool = false; r.playStop.run(); check(r.ended == 0, "a tool that stopped in time");
        r.inTool = true; r.playStop.run(); check(r.ended == 1, "a tool that goes on beside the game");
        ExitWatch.playing = false; r.policy(); r.playStop.run(); check(r.ended == 1, "the game ended first");
        r.inTool = false;
    }
}
"""
        with tempfile.TemporaryDirectory() as td:
            file = Path(td) / 'Renew.java'
            file.write_text(source)
            subprocess.run(['javac', '-d', td, str(file), str(java / 'PackPolicy.java')], check=True)
            for case in ([], ['cycle'], ['player'], ['stop'], ['restart']):
                with self.subTest(case=case):
                    # Both Prefs and the running service must see the same eight-core device.
                    subprocess.run(['java', '-XX:ActiveProcessorCount=8', '-cp', td, 'dev.nxnative.android.Renew', *case], check=True, timeout=6)

    def test_an_unfinished_preparation_leaves_a_receipt_when_another_takes_its_place(self):
        """Paused or failed while other games wait: the next one is the remembered job then, and Home knows the first only by its receipt."""
        job = (SERVICE.parent / 'Job.java').read_text()
        body = job[job.index('    static File remembered(Context c)'):job.rindex('\n}')]
        source = r"""
import java.io.*; import java.nio.charset.StandardCharsets; import java.nio.file.*; import java.util.*;
public class Left {
    static File root; static Map<String, String> prefs = new HashMap<>();
    static class Context { File getFilesDir() { return root; } }
    static class Edit { Edit putString(String k, String v) { prefs.put(k, v); return this; } boolean commit() { return true; } }
    static class Prefs { static Prefs open(Context c, String n) { return new Prefs(); } String getString(String k, String d) { return prefs.getOrDefault(k, d); } Edit edit() { return new Edit(); } }
    static class AppStorage { static boolean away(Context c, File f) { return false; } }
    static class android { static class util {
        static class Log { static int w(String t, String m) { return 0; } static int e(String t, String m, Throwable x) { throw new AssertionError(x); } }
        static class AtomicFile { final File f; AtomicFile(File f) { this.f = f; f.getParentFile().mkdirs(); }
            FileOutputStream startWrite() throws IOException { return new FileOutputStream(f); } void finishWrite(FileOutputStream o) throws IOException { o.close(); } void failWrite(FileOutputStream o) {} } } }
    static class Job {
        final File file; Job(File f) { file = f; }
        String state() { try { return Files.readString(file.toPath()); } catch (IOException e) { throw new UncheckedIOException(e); } }
        long created() { return 7; } boolean gpuPhase() { return false; } boolean apkChanged() { return false; } boolean publishedPack() { return true; }
        static Job read(File f) throws IOException { if (!f.isFile()) throw new FileNotFoundException(f.getPath()); return new Job(f); }
        static boolean unfinished(File f) { return f.isFile() && !"done".equals(new Job(f).state()); }
""" + body + r"""
    }
    static File job(String name, String state) throws IOException { File f = new File(root, name + ".json"); Files.writeString(f.toPath(), state); return f; }
    static String left() throws IOException { File[] all = Job.completedDir(null).listFiles(); if (all == null || all.length == 0) return "";
        if (all.length > 1) throw new AssertionError("one each"); Job j = Job.readCompleted(all[0]); all[0].delete(); return j.file.getName(); }
    static void check(boolean b) { if (!b) throw new AssertionError(); }
    public static void main(String[] a) throws IOException {
        root = new File(a[0]); Context c = new Context();
        File first = job("first", "paused"), next = job("next", "running"), last = job("last", "running");
        Job.remember(c, first); check(left().isEmpty());
        Job.remember(c, first); check(left().isEmpty());                                  // itself again: Resume
        Job.remember(c, next); check(Job.receipts(c).equals(List.of(first.getPath())));   // (AppStorage.ownPack: it keeps the host it began with)
        check(left().equals("first.json") && Job.remembered(c).equals(next));
        Files.writeString(next.toPath(), "done"); Job.remember(c, last); check(left().isEmpty());   // (rememberCompleted writes a finished one's)
        Files.writeString(last.toPath(), "failed"); Job.remember(c, null); check(left().isEmpty());  // forgotten by the player
        Job.remember(c, last); last.delete(); Job.remember(c, first); check(left().isEmpty());       // its files are gone
    }
}
"""
        source = source.replace('new File(c.getFilesDir()', 'new File(root')
        with tempfile.TemporaryDirectory() as td:
            file = Path(td) / 'Left.java'
            file.write_text(source)
            subprocess.run(['javac', '-d', td, str(file)], check=True)
            subprocess.run(['java', '-cp', td, 'Left', td], check=True)
        home = (SERVICE.parent / 'Ondevice.java').read_text()
        seen = home.split('void collectCompleted() {', 1)[1].split('\n        }', 1)[0]
        self.assertIn('else if (done != null && Job.unfinished(done.file)) keepCard(done);', seen)
        card = home.split('private void keepCard(Job j) {', 1)[1].split('\n        }', 1)[0]
        self.assertLess(card.index('g.titleId.equals(j.titleId())'), card.index('Game.put(a, game(j));'), 'a card the game has already stays: it may be playable')

    def test_job_publication_pause_retry_and_native_failure(self):
        """Run the production worker loop and the launcher's readiness predicate with controlled job and compiler outcomes."""
        java = SERVICE.parent
        worker = (java / 'PackService.java').read_text()
        finish = worker[worker.index('    private boolean finishGpu('):worker.index('    /**', worker.index('    private boolean finishGpu('))]
        panel = (java / 'Ondevice.java').read_text()
        ready = panel[panel.index('        boolean ready(Job j)'):panel.index('        /**', panel.index('        boolean ready(Job j)'))]
        job = (java / 'Job.java').read_text()
        phase = next(line for line in job.splitlines() if 'synchronized boolean gpuPhase()' in line)
        eligibility = job[job.index('    synchronized boolean interruptedGpuPass()'):job.index('    synchronized void startGpuRecheck()')]
        restart = worker[worker.index('    private int restartMode()'):worker.index('    private boolean holdForCharge(')]
        accept = worker[worker.index('    private boolean acceptGpuRecheck'):worker.index('    private void work()')]
        recheck = worker[worker.index('    private void runGpuRecheck'):worker.index('    /** Only an acknowledged')]
        limit = next(line for line in worker.splitlines() if 'private static final int MAX_STARTS =' in line)
        self.assertIn('if (missing == null) runGpuRecheck(j);\n                return;', worker)
        self.assertIn('gpuRecheckOnly = receiptOnly || j.gpuRecheck()', worker)
        main = (launcher_src.APP / 'main/java/dev/nxnative/android/GameChecks.java').read_text()
        self.assertIn('Ondevice.gpuRecheck(a, g)', main)
        self.assertIn('Ondevice.queueGpuRecheck(a, gpu)', main)
        self.assertNotIn('needsPublishedGpuPass', panel[panel.index('void tick()'):panel.index('void load()')])
        fixture = r"""
import java.io.File;
import java.io.IOException;
import java.util.function.BooleanSupplier;
public class Handoff {
    String stopReason, autoReason;
    OWNER_LIMIT
    static class LostOwner extends RuntimeException {}
    static final int START_STICKY=1, START_NOT_STICKY=2;
    Job job; boolean gpuRecheckOnly; long lastSave; int samples;
    static class SystemClock { static long now; static long elapsedRealtime() { return now; } }
    Object lock = new Object();
    Wake wake = new Wake();
    static final long WAKE_MS = 1, PLAY_POLL_MS = 1;
    boolean pauseInGame; int waits;
    File getNoBackupFilesDir() { return new File("."); }
    String getString(int id) { return Integer.toString(id); }
    boolean waitWhileAuto(Job j) { return stopReason == null; }
    void save(Job j, boolean send) {
        lastSave = SystemClock.elapsedRealtime();
        if (!send) samples++;
        if (!"paused".equals(j.state()) || !"game".equals(j.reason())) return;
        waits++;
        if (pauseInGame) stopReason="user"; else ExitWatch.polls=3;   // the game ends some polls later
    }
    void keepOlder(Job j) {}
    Object inJob; static long kb; static int killed; static long ownKb() { return kb; }
    static class PackPolicy { static boolean endsForPlay(String reason, long kb, boolean layer) { return kb > 1000; } }
    static class PackLock { static boolean layerRunning() { return false; } }
    static class Process { static int myPid() { return 1; } static void killProcess(int pid) { killed++; } }
    int dropped; void dropWork(Job j) { check("done".equals(j.state()) || j.publishedPack()); GpuPrepareService.dropped=true; dropped++; }
    void stepLog(Job j, String s) {}
    static class R { static class string { static int prepare_gpu_wait_game=1, prepare_gpu=2, prepare_gpu_failed=3, prepare_gpu_interrupted=4; } }
    static class Wake { boolean isHeld() { return true; } void release() {} void acquire(long ms) {} }
    static class GpuCacheLease {
        static File scope(File parent, String id, String key) { return parent; }
        static boolean playRequested(File scope) { return false; }
    }
    static class PrepareText { static String FIX_RETRY="retry"; static class Failure { Failure(String message, String detail, String fix) {} } }
    static class Job {
        void beginGpu(Handoff h) {}
        void beginLogs(String stage) { check(stage.equals("gpu")); launches++; }
        int launches;
        int owners, retries, stalled;
        void gpuNoProgress() { stalled++; }
        void gpuRetry() { retries++; }
        int gpuStarts() { return owners; }
        int startGpuAttempt() { retries=0; return ++owners; }
        String stage="running"; boolean generated=true, fresh=true, packOk=true, completed, shaders=true;
        boolean recheck, receiptCurrent, userPaused; String why="";
        File file = new File("j");
        static Job other;
        static File remembered(Handoff h) { return other == null ? null : other.file; }
        static Job read(File f) throws IOException { return other; }
        File dump() { return file; }
        boolean gpuRecheck() { return recheck; }
        boolean gpuUserPaused() { return userPaused; }
        void startGpuRecheck() { stage="running"; recheck=true; }
        void deferGpuForPlay() { state("paused","game",null); }
        String reason() { return why; }
        boolean needsPublishedGpuPass(Handoff c) { return shaders && fresh && packOk && !receiptCurrent; }
        boolean gpuCompleteFor(Handoff c) { return receiptCurrent; }
        boolean preparesGpu() { return shaders; }
        int nextStep=-1;
        int next() { return nextStep; } String state() { return stage; }
        boolean publishedPack() { return packOk; } boolean apkChanged() { return !fresh; }
        boolean outdated() { return "done".equals(state()) && apkChanged(); }
        String buildKey() { return generated ? "key" : null; } String titleId() { return "id"; } int program() { return 0; }
        void finishGpu(Handoff c) { completed=true; recheck=false; }
        void stepNote(String step, String text) { if (!"pack".equals(step)) throw new AssertionError(step); }
        void state(String s, String reason, String error) { stage=s; why=reason; if (!s.equals("running")) owners=0; }
        void fail(PrepareText.Failure f) { state("failed",null,null); }
        PHASE
        ELIGIBILITY
    }
    static class ExitWatch { static boolean game; static int polls; static boolean gameRunning(Handoff h) { if (polls>0 && --polls==0) game=false; return game; } }
    static class DumpLayout {
        static class Found { String error, titleId="id"; JobProfile profile=new JobProfile(); }
        static class JobProfile { String buildKey="key"; }
        static Found now=new Found(); static Found find(File f) { return now; } static Found find(File f, boolean anyBuild, int asked) { return now; }
    }
    static class ComputeProgress {
        static class Saved {
            int high;
            boolean advanced(Handoff context, String title, String build) {
                int made = GpuPrepareService.built;
                if (made <= high) return false;
                high = made;
                return true;
            }
        }
    }
    static class GpuPrepareService {
        static int built;
        static class Result { boolean complete, cancelled, again, storageFull, disconnected; String message="test result"; }
        static String mode; static int calls; static boolean dropped;
        static Result run(Handoff h, Job j, BooleanSupplier interrupted) {
            check(dropped || !j.packOk); calls++; Result r=new Result();   // the pass has the room the work files took
            switch(mode) {
                case "stop": h.stopReason="user"; r.cancelled=interrupted.getAsBoolean(); break;
                case "storage": r.storageFull=true; break;
                case "busy": mode="succeed"; r.cancelled=true; break;
                case "play": mode="succeed"; ExitWatch.game=true; r.cancelled=interrupted.getAsBoolean(); break;
                case "progress":
                    for (int i=0; i<40; i++) { SystemClock.now+=100; check(!interrupted.getAsBoolean()); }
                    check(h.samples==2); r.complete=true; break;
                case "succeed": r.complete=true; break;
                case "partial": break;
                case "lose worker": throw new LostOwner();
                case "dies": built++; r.again=r.disconnected=true; break;
                case "limited":
                    if (calls <= GPU_AGAIN + 3) { built++; r.again=true; } else r.complete=true;
                    break;
                case "stalled": r.again=true; break;
                case "alternating": built++; r.again=true; r.disconnected=(calls % 2 == 1); break;
                case "dies once": mode="succeed"; r.again=true; break;
                default: throw new AssertionError(mode);
            }
            return r;
        }
    }
    FINISH
    READY
    ACCEPT
    RECHECK
    RESTART
    static void check(boolean b) { if (!b) throw new AssertionError(); }
    public static void main(String[] args) throws Exception {
        Handoff service = new Handoff(); Job j = new Job();
        j.nextStep=4; check(!service.ready(j)); j.nextStep=-1; check(service.ready(j));
        j.packOk=false; check(!service.ready(j)); j.packOk=true;
        j.fresh=false; check(!service.ready(j)); j.fresh=true;
        j.generated=false; check(service.ready(j));
        j.shaders=false; check(!service.ready(j)); j.shaders=true; j.generated=true;
        GpuPrepareService.mode="storage";
        check(!service.finishGpu(j) && "storage".equals(service.stopReason) && j.state().equals("paused") && !j.completed && service.ready(j));
        service.stopReason=null; j.stage="running"; GpuPrepareService.calls=0; GpuPrepareService.mode="stop";
        check(!service.finishGpu(j) && j.state().equals("paused") && !j.completed && service.ready(j));
        service.stopReason=null; j.stage="running"; GpuPrepareService.mode="partial";
        check(!service.finishGpu(j) && j.state().equals("failed") && !j.completed && service.ready(j));
        j.stage="running"; GpuPrepareService.mode="busy";
        check(service.finishGpu(j) && j.completed && GpuPrepareService.calls==4);
        // a compile that ends the process (issue 28): the next process goes on, and a driver that ends every one fails the job after GPU_AGAIN more
        j = new Job(); j.stage="running"; GpuPrepareService.mode="dies once"; GpuPrepareService.calls=0;
        check(service.finishGpu(j) && j.completed && GpuPrepareService.calls==2);
        check(j.retries==1 && j.launches==2);
        j = new Job(); j.stage="running"; GpuPrepareService.mode="dies"; GpuPrepareService.calls=0;
        check(!service.finishGpu(j) && j.state().equals("failed") && !j.completed && GpuPrepareService.calls==1+GPU_AGAIN);
        check(j.retries==GPU_AGAIN && j.launches==1+GPU_AGAIN);
        check(j.stalled==0);
        // Saved work can take more than 24 processes. Disconnects and stalls still share a finite budget.
        j = new Job(); GpuPrepareService.mode="limited"; GpuPrepareService.calls=0;
        check(service.finishGpu(j) && j.completed && j.retries==GPU_AGAIN+3);
        check(j.stalled==0);
        j = new Job(); GpuPrepareService.mode="stalled"; GpuPrepareService.calls=0;
        check(!service.finishGpu(j) && !j.completed && j.retries==GPU_AGAIN);
        check(j.stalled==GPU_AGAIN+1);  // include the final stop that could not be retried
        j = new Job(); GpuPrepareService.mode="alternating"; GpuPrepareService.calls=0;
        check(!service.finishGpu(j) && !j.completed && j.retries==2*GPU_AGAIN);
        j = new Job(); GpuPrepareService.mode="progress";
        check(service.finishGpu(j) && j.completed);
        GpuPrepareService.calls=4;
        j = new Job(); j.stage="done"; check(service.acceptGpuRecheck(j));
        ExitWatch.game=true; check(!service.acceptGpuRecheck(j) && service.gameNeedsGpu(j, j.file));
        j.recheck=true; check(service.gameNeedsGpu(j, j.file)); j.recheck=false; ExitWatch.game=false;
        Job.other = new Job(); Job.other.file = File.createTempFile("other", ".job"); Job.other.file.deleteOnExit();
        for (String state : new String[]{"pending","running","paused","failed"}) {
            Job.other.stage=state; check(service.acceptGpuRecheck(j) == state.equals("failed") && !service.otherDone(j));
        }
        // a job that waits for the player holds no other game's pass up; one that goes on by itself does
        Job.other.stage="paused";
        for (String why : new String[]{"user","timeout","refused","play","game","battery","thermal","charger"}) {
            Job.other.why=why;
            check(service.acceptGpuRecheck(j) == (why.equals("user") || why.equals("timeout") || why.equals("refused")));
        }
        Job.other.stage="done"; check(service.acceptGpuRecheck(j)); Job.other=null;
        j.stage="paused"; check(!service.acceptGpuRecheck(j)); j.stage="done";
        j.receiptCurrent=true; check(!service.acceptGpuRecheck(j)); service.runGpuRecheck(j);
        check(!j.completed && GpuPrepareService.calls==4); j.receiptCurrent=false;
        DumpLayout.now.profile.buildKey="different"; service.runGpuRecheck(j);
        check(!j.completed && GpuPrepareService.calls==4); DumpLayout.now.profile.buildKey="key";
        j.packOk=false; service.runGpuRecheck(j); check(!j.completed); j.packOk=true;
        GpuPrepareService.mode="partial"; service.dropped=0; service.runGpuRecheck(j); check(service.dropped==1);
        check(j.recheck && !j.completed && j.stage.equals("failed"));
        GpuPrepareService.mode="succeed"; service.runGpuRecheck(j); check(service.dropped==3);
        check(j.completed && !j.recheck && j.stage.equals("done") && GpuPrepareService.calls==6);
        j=new Job(); j.generated=false; j.stage="done"; service.runGpuRecheck(j);
        check(j.completed && j.stage.equals("done") && GpuPrepareService.calls==7);
        for (boolean automatic : new boolean[]{false,true}) {
            j=service.job=new Job(); j.recheck=automatic; service.gpuRecheckOnly=automatic;
            check(service.restartMode()==START_NOT_STICKY);
            int before=GpuPrepareService.calls; GpuPrepareService.mode="play";
            // the pass gives way to a game, waits, and goes on by itself when the game ended
            service.waits=0; check(service.finishGpu(j) && j.completed && "running".equals(j.state()));
            check(service.waits==1 && !ExitWatch.game && GpuPrepareService.calls==before+2 && j.gpuStarts()==1 && killed==0);
            // Pause during that wait ends it
            j.completed=false; service.pauseInGame=true; GpuPrepareService.mode="play";
            check(!service.finishGpu(j) && "paused".equals(j.state()) && "user".equals(j.reason()) && !j.completed);
            service.pauseInGame=false; service.stopReason=null;
            // memory an earlier step left is the game's: the process ends, waiting on disk
            ExitWatch.game=false; GpuPrepareService.mode="play"; kb=2000; service.finishGpu(j); check(killed==1);
            kb=0; killed=0; GpuPrepareService.calls=before+3; ExitWatch.game=true;
            // Android ended the process while it waited: Home goes on from the state on disk
            j.state("paused","game",null); check(j.interruptedGpuPass());
            check(!service.acceptGpuRecheck(j)); ExitWatch.game=false; check(service.acceptGpuRecheck(j));
            j.state("paused","user",null); check(!j.interruptedGpuPass() && !service.acceptGpuRecheck(j));
            j.userPaused=true; j.state("running",null,null); check(!service.acceptGpuRecheck(j));
            j.userPaused=false;
            j.state("running",null,null); check(service.acceptGpuRecheck(j));
        }
        service.gpuRecheckOnly=false; j.nextStep=3; check(service.restartMode()==START_STICKY && !j.interruptedGpuPass());
        j=new Job(); j.recheck=true; j.receiptCurrent=true; service.runGpuRecheck(j);
        check(j.completed && j.stage.equals("done") && GpuPrepareService.calls==13);
        // Lose the whole service while the driver works. A new Home may recover the saved job,
        // but repeated losses without progress leave the published game playable and stop automatic work.
        j=new Job(); j.stage="done"; GpuPrepareService.mode="lose worker"; GpuPrepareService.calls=0;
        for (int i=0; i<MAX_STARTS; i++) {
            service=new Handoff(); check(service.acceptGpuRecheck(j));
            try { service.runGpuRecheck(j); throw new AssertionError("expected a worker loss"); }
            catch (LostOwner expected) { check(j.recheck && j.interruptedGpuPass()); }
        }
        j.gpuRetry();   // the last checkpoint recorded a replacement GPU process
        service=new Handoff(); check(service.acceptGpuRecheck(j));
        service.runGpuRecheck(j);
        check(j.stopped() && service.ready(j) && !service.acceptGpuRecheck(j) && GpuPrepareService.calls==MAX_STARTS);
        check(j.retries==1);   // refusing another start keeps the last pass's evidence
        GpuPrepareService.mode="succeed";
        service.runGpuRecheck(j);   // the player chose Retry
        check(j.completed && service.ready(j) && GpuPrepareService.calls==MAX_STARTS+1 && j.retries==0);
    }
}
"""
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'Handoff.java'
            src.write_text(fixture.replace('OWNER_LIMIT', limit).replace('PHASE', phase).replace('FINISH', finish).replace('READY', ready)
                           .replace('ACCEPT', accept).replace('RECHECK', recheck).replace('RESTART', restart)
                           .replace('ELIGIBILITY', eligibility.replace('Context c', 'Handoff c')))
            subprocess.run(['javac', '-d', d, str(src)], check=True)
            subprocess.run(['java', '-cp', d, 'Handoff'], check=True, timeout=5)

    def test_home_queue_respects_other_work_and_permissions(self):
        panel = (SERVICE.parent / 'Ondevice.java').read_text()
        methods = panel[panel.index('    static Job gpuRecheck'):panel.index("    /** The shader update job of this game's card")]
        drain = panel[panel.index('        void drainGpuQueue()'):panel.index('        void load()', panel.index('        void drainGpuQueue()'))]
        resume = panel[panel.index('        void resume()'):panel.index('        void pause()')]
        polling = panel[panel.index('        private final Runnable poll ='):panel.index('        void refreshQueue()')]
        watch = (launcher_src.APP / 'main/java/dev/nxnative/android/ExitWatch.java').read_text()
        playing = watch[watch.index('    static boolean gameRunning(Context c)'):].split('\n    }', 1)[0] + '\n    }'
        job_src = (SERVICE.parent / 'Job.java').read_text()
        receipts = job_src[job_src.index('    boolean needsPublishedGpuPass'):job_src.index('    synchronized boolean gpuComplete()')]
        eligible = job_src[job_src.index('    synchronized boolean interruptedGpuPass()'):job_src.index('    synchronized void startGpuRecheck()')]
        phase = next(line for line in job_src.splitlines() if 'synchronized boolean gpuPhase()' in line)
        noted = job_src[job_src.index('    synchronized void finishGpu(Context context)'):job_src.index('    /** The step to show:')]
        # Replace only the Android framework types, keeping the tile discovery and queue implementation intact.
        code = r'''
import java.io.*;
import java.util.*;
class ActivityManager {
    static class RunningAppProcessInfo {
        int pid; String processName="example:game";
    }
    static RunningAppProcessInfo process=new RunningAppProcessInfo();
    List<RunningAppProcessInfo> getRunningAppProcesses() { return process.pid>0 ? List.of(process) : List.of(); }
}
class Context {
    static int BIND_AUTO_CREATE=1; static String ACTIVITY_SERVICE="activity";
    Object getSystemService(String name) { return new ActivityManager(); }
    String getPackageName() { return "example"; }
}
class JSONException extends Exception {}
class JSONObject {
    Map<String,Object> m=new HashMap<>();
    JSONObject put(String k, Object v) throws JSONException { m.put(k,v); return this; }
    void remove(String k) { m.remove(k); }
    long optLong(String k, long other) { return m.containsKey(k) ? (Long)m.get(k) : other; }
}
class Home {
    static class HomeScreen extends Context { static int checks;
        boolean checking() { return checks > 0; }
        boolean home=true; int starts; Intent intent;
        int refreshed; void refresh() { refreshed++; }
        boolean homeForeground() { return home; }
        void startForegroundService(Intent i) { starts++; intent=i; }
        boolean bindService(Intent i, Home p, int flags) { return true; }
    }
    static class ResultReceiver { ResultReceiver(Object h) {} protected void onReceiveResult(int v, Bundle b) {} }
    static class Bundle {}
    static class Intent {
        String action; ResultReceiver reply; Intent(Context c, Class<?> cls) {}
        Intent setAction(String a) { action=a; return this; }
        Intent setIdentifier(String id) { return this; }
        Intent putExtra(String s, Object v) { if (v instanceof ResultReceiver) reply=(ResultReceiver)v; return this; }
    }
    static class PackService {
        static String ACTION_GPU_RECHECK="gpu", ACTION_RESUME_QUEUE="queue", EXTRA_JOB="job", EXTRA_RECHECK_REPLY="reply";
        static String identifier(Job j) { return j.file.getPath(); }
    }
    static class PrepareLine {
        static String active;
        static boolean awaitingCharge(Context c) { return false; }
        static String active(Context c) { return active; }
        static List<String> waiting=new ArrayList<>();
        static List<String> queued(Context c) { return waiting; }
    }
    static Set<String> autoTried=new HashSet<>();
    static class Environment { static boolean manager; static boolean isExternalStorageManager() { return manager; } }
    static class CopyPlan { static boolean inApp(File root, String s) { return new File(s).getParentFile().equals(root); } }
    static class AppStorage { static File dir; static File root(Context c) { return dir; } }
    static class Game { String titleId="title", gameDir, packDir; }
    static class DumpCheck { static File work; static File workOf(File d, String t) { return work; } }
    static class GameList { static boolean samePath(String a, String b) { return a.equals(b); } }
    static class ExitWatch {
        static Map<String,String> run=new HashMap<>();
        static Map<String,String> read(Context c) { return run; }
        PLAYING
    }
    static class ComputeProgress {
        static ComputeProgress v2=new ComputeProgress(); int done=50,total=100,skipped;
        boolean finished() { return done == total; }
        static ComputeProgress forBuild(Context c, String title, String key) { return v2; }
        static boolean roomNow; static boolean partsFitNow(Context c, String title, String key) { return roomNow; }
    }
    static class Job {
        File file, dump, pack; String state="done", reason=""; boolean savedComplete=true, userPause;
        String state() { return state; } String titleId() { return "title"; }
        File dump() { return dump; } File pack() { return pack; }
        static File fileOf(File w) { return new File(w, "job.json"); }
        static Job saved; static int reads;
        static Job read(File f) throws IOException { assert saved.file.equals(f); reads++; return saved; }
        String reason() { return reason; } String buildKey() { return null; }
        boolean gpuUserPaused() { return userPause; } boolean gpuComplete() { return savedComplete; }
        boolean preparesGpu() { return true; } boolean apkChanged() { return false; }
        boolean publishedPack() { return true; } int next() { return -1; }
        JSONObject o=new JSONObject(); static long install=1; static long installed(Context c) { return install; }
        PHASE
        NOTED
        RECEIPTS
        ELIGIBLE
    }
    static class SystemClock { static long elapsedRealtime() { return 1; } }
    static class PackUi { static boolean busy(String id) { return false; } }
    static class GameCopy { static boolean running() { return false; } }
    static class Log { static void i(String tag, String s) {} static void w(String tag, String s) {} }
    static final int CHECKS_S=20; static final Set<String> lining=new HashSet<>();
    static Home panel;
    HomeScreen a=new HomeScreen(); Timer h=new Timer(); Job job; File gpuSent, silentGpu;
    Map<File, Job> gpuQueue=new LinkedHashMap<>();
    boolean resumed=true, bound, running, inList=true, offerNotify;
    void offerNotifications() { assert resumed && offerNotify; offerNotify=false; }
    long sampleNotBefore, resumedAt;
    boolean alive() { return running; } boolean occupied() { return running || PrepareLine.active != null; } boolean sampleAny() { return false; }
    boolean listed(Job j) { return inList; }
    static class Timer {
        Runnable due, cut, free;
        boolean hasCallbacks(Runnable r) { return due==r; }
        void postDelayed(Runnable r, long delay) { if (delay==2600) { cut=r; return; } if (delay==3000) { free=r; return; } assert due==null && delay==1000; due=r; }
        void fire() { Runnable r=due; due=null; r.run(); }
    }
    Object service; boolean jobAlive;
    static class View { static final int VISIBLE=0; int visibility=1; int getVisibility() { return visibility; } }
    View view=new View(), queueButton=new View();
    void collectCompleted() {} void refreshQueue() {} void load() { job=Job.saved; } void show() {}
    POLLING
    COMEBACK
    METHODS
    DRAIN
    public static void main(String[] args) throws Exception {
        Home p=panel=new Home(); File root=new File(args[0]); AppStorage.dir=root;
        p.tick(); assert p.h.due==null;  // no recurring disk reads on an empty launcher
        p.jobAlive=true; p.tick(); assert p.h.due!=null;
        p.jobAlive=false; p.h.fire(); assert p.h.due==null;
        Game g=new Game(); Job j=Job.saved=new Job(); DumpCheck.work=new File(root, "generated-build");
        assert DumpCheck.work.mkdir(); j.file=Job.fileOf(DumpCheck.work); assert j.file.createNewFile();
        j.dump=new File(root,"dump"); j.pack=new File(root,"pack"); g.gameDir=j.dump.getPath(); g.packDir=j.pack.getPath();
        assert gpuRecheck(p.a,g)==j;
        // a complete record counts for the app install whose pass ended: an update runs one pass before the next play, and only one
        ComputeProgress.v2.done=100; assert gpuRecheck(p.a,g)==j;   // no note: from an app before it
        j.finishGpu(p.a); assert gpuRecheck(p.a,g)==null;
        ComputeProgress.v2.skipped=3; assert gpuRecheck(p.a,g)==null;   // ended with skips: no automatic repeat
        ComputeProgress.roomNow=true; assert gpuRecheck(p.a,g)==j; ComputeProgress.roomNow=false;   // unless the storage was too full for them and has room now
        ComputeProgress.v2.skipped=0;
        Job.install=2; assert gpuRecheck(p.a,g)==j; j.finishGpu(p.a); assert gpuRecheck(p.a,g)==null; ComputeProgress.v2.done=50;
        j.state="paused"; assert gpuRecheck(p.a,g)==null; j.state="done";
        g.packDir=new File(root,"other").getPath(); assert gpuRecheck(p.a,g)==null; g.packDir=j.pack.getPath();
        int reads=Job.reads; g.gameDir="/external/game"; assert gpuRecheck(p.a,g)==null && Job.reads==reads;
        g.gameDir=j.dump.getPath(); queueGpuRecheck(p.a,j); queueGpuRecheck(p.a,j); assert p.gpuQueue.size()==1;
        assert p.h.due!=null;  // a new request wakes the idle launcher once
        p.job=new Job(); p.job.state="paused"; p.drainGpuQueue(); p.job=null;
        PrepareLine.waiting.add("manual"); p.drainGpuQueue(); PrepareLine.waiting.clear();
        assert p.a.starts==0 && p.gpuQueue.size()==1 : "do not drop a deferred pass while another game waits";
        ActivityManager.process.pid=100; ExitWatch.run.put("pid","100"); ExitWatch.run.put("state","running");
        p.drainGpuQueue(); ActivityManager.process.pid=0; p.running=true; p.drainGpuQueue(); p.running=false;
        p.a.home=false; p.drainGpuQueue(); p.a.home=true; p.sampleNotBefore=2; p.drainGpuQueue(); p.sampleNotBefore=0;
        assert p.gpuQueue.size()==1 && p.a.starts==0 && Job.reads==reads;
        p.drainGpuQueue(); assert p.a.starts==1 && p.gpuSent.equals(j.file) && p.a.intent.action.equals("gpu");
        queueGpuRecheck(p.a,j); p.drainGpuQueue(); assert p.gpuQueue.isEmpty() && p.a.starts==1;
        p.a.intent.reply.onReceiveResult(0,null); assert p.gpuSent==null;
        // another game's job the player paused does not hold this one up
        p.job=new Job(); p.job.file=new File(root,"paused.json"); p.job.state="paused"; p.job.reason="user";
        queueGpuRecheck(p.a,j); p.drainGpuQueue(); assert p.a.starts==2; p.a.starts=1; p.gpuSent=null; p.job=null;
        j.dump=new File("/external/game"); queueGpuRecheck(p.a,j); p.drainGpuQueue(); assert p.a.starts==1;
        Environment.manager=true; p.inList=false; queueGpuRecheck(p.a,j); p.drainGpuQueue(); assert p.a.starts==1;
        p.inList=true; p.job=j; j.state="paused"; j.reason="game";
        queueGpuRecheck(p.a,j); p.drainGpuQueue(); assert p.a.starts==2;
        for (int n=0;n<60;n++) p.drainGpuQueue();
        assert Job.reads==reads;
        // Android killed both the game and Home. The lower-screen Activity gets a replacement process,
        // briefly finishes, and leaves it cached. The new Home has only the persisted job and run record.
        j.dump=new File(root,"dump"); g.gameDir=j.dump.getPath();
        for (boolean oldComplete : new boolean[]{true,false}) {
            j.savedComplete=oldComplete;
            p=panel=new Home(); p.resumed=false; p.offerNotify=true; p.resume(); assert !p.offerNotify;
            assert p.job.interruptedGpuPass() && gpuRecheck(p.a,g)==j;
            assert p.gpuQueue.get(j.file)==j;
            ActivityManager.process.pid=100; p.drainGpuQueue(); assert p.a.starts==0;
            ActivityManager.process.pid=101; p.drainGpuQueue(); assert p.a.starts==1;
        }
        p=panel=new Home(); p.job=j; j.userPause=true; assert gpuRecheck(p.a,g)==null;
        ExitWatch.run.put("pid","101"); ExitWatch.run.put("state","native"); assert !ExitWatch.gameRunning(p.a);
        ExitWatch.run.put("state","stopped"); assert ExitWatch.gameRunning(p.a);   // Stop: its process saves, and holds its memory until it is gone
        ExitWatch.run.put("state","running"); assert ExitWatch.gameRunning(p.a);
        ActivityManager.process.processName="other:game"; assert !ExitWatch.gameRunning(p.a);
        // An app update cut a Prepare off while it ran: its place in the line stays and nothing runs it. It goes on once; not while something runs or a game plays
        p=panel=new Home(); p.resumed=false; p.resume(); p.h.cut.run(); assert p.a.starts==0;   // an empty line
        PrepareLine.active="cut/job.json"; p.running=true; p.h.cut.run(); assert p.a.starts==0; p.running=false;
        ActivityManager.process.processName="example:game"; p.h.cut.run(); assert p.a.starts==0; ActivityManager.process.pid=0;
        HomeScreen.checks=1; p.h.due=null; p.h.cut.run(); assert p.a.starts==0 && p.h.due!=null;   // Home still looks at the games: their updates may go first
        HomeScreen.checks=0; lining.add("dump"); p.h.fire(); assert p.a.starts==0 && p.h.due!=null; lining.clear(); p.h.fire(); assert p.a.starts==1 && p.a.intent.action.equals("queue");
        autoTried.clear(); HomeScreen.checks=1; p.h.due=null; p.h.cut.run(); int looks=0; while (p.a.starts==1) { p.h.fire(); looks++; } assert looks==CHECKS_S : looks; HomeScreen.checks=0;   // not for ever
        autoTried.clear(); p.a.starts=0; p.h.cut.run(); assert p.a.starts==1;
        p.h.free.run(); assert p.a.refreshed==0; PrepareLine.active=null; p.h.free.run(); assert p.a.refreshed==1; PrepareLine.active="cut/job.json";
        p.h.cut.run(); assert p.a.starts==1;
    }
}'''
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'Home.java'
            src.write_text(code.replace('METHODS', methods).replace('DRAIN', drain)
                           .replace('COMEBACK', resume).replace('POLLING', polling)
                           .replace('PLAYING', playing).replace('PHASE', phase).replace('NOTED', noted).replace('RECEIPTS', receipts).replace('ELIGIBLE', eligible)
                           .replace('android.os.', '').replace('android.app.ActivityManager', 'ActivityManager').replace('android.util.Log', 'Log'))
            subprocess.run(['javac', '-d', d, str(src)], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'Home', d], check=True)

    def test_compute_progress_is_the_saved_percentage(self):
        src = launcher_src.APP / 'main/java/dev/nxnative/android/ComputeProgress.java'
        screen = (SERVICE.parent / 'Ondevice.java').read_text()
        part = screen[screen.index('    static float part(Job j)'):].split('\n    }', 1)[0] + '\n    }'
        job = (SERVICE.parent / 'Job.java').read_text()
        weights = '\n'.join(l for l in job.splitlines() if any(key in l for key in ('String[] STEPS =', 'int[] WEIGHT =', 'int REWRITE =', 'double ARCHIVE_SHARE =', 'int FIRST_CHAIN_STEP =')))
        reset = job[job.index('    synchronized void resetChainSteps('):job.index('    synchronized void save()')]
        reset += job[job.index('    synchronized boolean takeLibrary()'):].split('\n    }', 1)[0] + '\n    }'
        progress = job[job.index('    synchronized int percent()'):job.index('    synchronized long stepDone(')]
        state = job[job.index('    synchronized void state('):job.index('    /** Failed, with the card')]
        rewrite = job[job.index('        long d = stepDone(i), t = stepTotal(i);'):job.index('        if (i == PACK && part.equals("pack-mb")')]
        append = next(line for line in job.splitlines() if 'static String append(String text,' in line)
        save = job[job.index('    synchronized void save()'):job.index('    synchronized String json()')]
        recheck = job[job.index('    boolean needsPublishedGpuPass('):job.index('    synchronized boolean gpuRecheck()')]
        recheck += job[job.index('    synchronized void finishGpu(Context context)'):job.index('    /** The step to show:')]
        recheck += job[job.index('    boolean homeGpuPass('):job.index('    synchronized void startGpuRecheck()')]
        renderer = (src.parent / 'RendererEnv.java').read_text()
        lines = renderer[renderer.index('    static List<String> lines('):renderer.index('    /** What the pass before play')]
        prefs = (src.parent / 'Prefs.java').read_text()
        number = prefs[prefs.index('    static int textureNumber('):].split('\n    }', 1)[0] + '\n    }'
        env = ''.join(renderer[renderer.index('    static List<String> ' + name + '('):].split('\n    }', 1)[0] + '\n    }\n'
                      for name in ('envLines', 'quietEnv'))
        tx = (src.parent / 'Tx.java').read_text()
        main = (src.parent / 'GameFilesPage.java').read_text()
        detail = main[main.index('    private static String computeDetail('):main.rindex('}')]
        words = next(line for line in tx.splitlines() if 'static String percent(float part)' in line)
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / 'Context.java').write_text(
                'package android.content; public class Context {public java.io.File getExternalFilesDir(String s){return null;}}')
            (root / 'Log.java').write_text('package android.util; public class Log {public static int w(String t, String m){throw new AssertionError(m);}}')
            (root / 'ProgressTest.java').write_text('''package dev.nxnative.android;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import static dev.nxnative.android.Tx.percent;
import java.util.ArrayList;
import java.util.List;
import android.content.Context;
class Prefs {
    static String driver = "driver";
    ''' + number + '''
    static String driverChoice(Context c, String t) { return driver; }
}
''' + launcher_src.settings(EXTRA_LINES='String ""', FP16='Boolean false') + '''
class AdvancedSettings {
    static String parts;
    static String effective(Context c, String name, String title) { return name.equals("DM_VK_PARTS") ? parts : null; }
    static List<String> lines(Context c, String title, Object keys) { return parts == null ? List.of() : List.of("DM_VK_PARTS=" + parts); }
}
class RendererEnv {
    static Object PROTECTED;
    ''' + env + '''
    static boolean on;
    static boolean partsByDefault(Context c, String title) { return on; }
    ''' + lines + '''
}
class GpuCacheLease { static File cacheDirectory(File r, String t, String b) { return r; } }
class R { static class string { static int compute_checkpoint, compute_tile, compute_empty, compute_skipped; } }
class Room extends File { static long free; Room(String p) { super(p); } public long getUsableSpace() { return free; } }
class Profile { String buildKey; boolean noShaders, asksAll; int shaderTotal; }
class Pack {
    static Profile profile;
    static String problem; static File older;
    static String libraryProblem(File d, String t) { return problem; }
    static File playableLibrary(File d, String t) { return older; }
    static File legacyLibrary(File d, String t) { return null; }
    static Profile profileFor(File d, String t) { return profile; }
}
class Tx {
    static String s(int id, Object... args) { return java.util.Arrays.toString(args); }
    ''' + words + '''
}
class ProgressTest {
    // Stand in for the Android JSON codec. Use the job's writer and reopen its file between checkpoints.
    static class JSONException extends RuntimeException {}
    static class JSONObject extends java.util.Properties {
        JSONObject put(String k, Object v) { super.put(k, v.toString()); return this; }
        JSONObject getJSONObject(String key) { assert key.equals("steps"); return children; }
        JSONObject children;
        boolean has(String k) { return containsKey(k); }
        boolean optBoolean(String k) { return Boolean.parseBoolean(getProperty(k)); }
        String optString(String k) { return getProperty(k, ""); }
        long optLong(String k) { return Long.parseLong(getProperty(k, "0")); }
        long optLong(String k, long fallback) { return Long.parseLong(getProperty(k, "" + fallback)); }
        int optInt(String k, int fallback) { return Integer.parseInt(getProperty(k, "" + fallback)); }
        int optInt(String k) { return optInt(k, 0); }
        String toString(int n) throws IOException { StringWriter w = new StringWriter(); store(w, null); return w.toString(); }
    }
    static class JobHistory { static void add(JSONObject o, String change) {} static String lines(JSONObject o) { return ""; } }
    static class Job {
        String gpuStepText() { return "preparing"; }
        File file; JSONObject o = new JSONObject();
        boolean gpu = true, driver = true;
        java.util.Map<String,JSONObject> steps = new java.util.HashMap<>();
        JSONObject step(String s) { return steps.computeIfAbsent(s, k -> new JSONObject()); }
        String stepState(String s) { return step(s).optString("state"); }
        void stepState(String s, String state) { step(s).put("state", state); }
        boolean otherEngine() { return false; }   // JobKeptFixture (test_shader_library.py) has the reset after another engine
        File dir() { return file.getParentFile(); }
        File pack() { return new File(dir(), "pack"); }
        JSONObject apk() { return new JSONObject(); }
        static class Outputs { static boolean split; static boolean complete(File dir) { return split; } }
        { o.children = new JSONObject() {
            JSONObject put(String name, Object v) { steps.put(name, (JSONObject)v); return this; }
        }; }
        boolean keeping() { return false; }
        boolean codeOnly() { return !driver; }
        Job(File f) throws IOException { file = f; if (file.isFile()) o.load(new StringReader(Files.readString(file.toPath()))); }
        void notAnotherApps(File f, JSONObject s) {}
        String state() { return o.getProperty("state", "running"); } String reason() { return ""; }
        boolean gpuPhase() { return gpu && driver && !"done".equals(state()); }
        int active = PACK;
        int current() { return active; }
        Profile profile;
        Profile profile() { return profile; }
        String progressReport(long now) {
            StringBuilder b = new StringBuilder();
            progressDiagnostics(b, now);
            return new ReportLog().prepareText(b.toString());
        }
        boolean preparesGpu() { return driver; }
        boolean outdated() { return false; }
        boolean gpuUserPaused() { return false; }
        boolean interruptedGpuPass() { return false; }
        static long install = 1;
        long installed(Context c) { return install; }
        boolean publishedPack() { return true; }
        boolean apkChanged() { return false; }
        int next() { return -1; }
        ''' + recheck + '''
        String titleId() { return "title"; }
        String buildKey() { return null; }
        String stepText(int i) { return STEPS[i]; }
        long stepDone(int i) { return step(STEPS[i]).optLong("done"); }
        long stepTotal(int i) { return step(STEPS[i]).optLong("total"); }
        String rewriteText() {
            int i = REWRITE;
            ''' + rewrite + '''
            throw new AssertionError();
        }
        ''' + append + weights + progress + state + reset + save + '''
    }
    static class Game { String titleId = "title", gameDir = "dump"; }
    static class Ondevice { static float part(Job j) { return ProgressTest.part(j); } }
    static class GameChecks { static Job own; static Job stoppedJob(File dump, String title) { return own; } }
    ''' + part + detail + '''
    public static void main(String[] args) throws Exception {
        java.util.Locale.setDefault(java.util.Locale.US);
        File file = new File(args[0], "cursor");
        assert ComputeProgress.read(file) == null;
        String stamp = "1 1234567890abcdef ";
        for (String bad : new String[]{"", "2 1234567890abcdef 1 2 0", stamp+"2 1 0", stamp+"1 2 2", stamp+"1 0 0"}) {
            Files.writeString(file.toPath(), bad);
            assert ComputeProgress.read(file) == null;
        }
        Files.writeString(file.toPath(), stamp+"0 0 0");
        assert ComputeProgress.read(file).percent().equals("100%");
        Files.writeString(file.toPath(), stamp+"2900 8092 0");
        assert ComputeProgress.read(file).detail().equals("[35%, 2,900, 8,092]");
        Files.writeString(file.toPath(), stamp+"2900 8092 0\\nlanes32\\n");
        assert ComputeProgress.read(file).detail().equals("[35%, 2,900, 8,092]");
        Files.writeString(file.toPath(), stamp+"2900 8092 0\\nlanes32 4100 0\\n");
        assert ComputeProgress.read(file).detail().equals("[35%, 2,900, 8,092]");
        Files.writeString(file.toPath(), stamp+"8091 8092 0");
        assert ComputeProgress.read(file).percent().equals("99%");
        Files.writeString(file.toPath(), stamp+"8092 8092 0");
        assert ComputeProgress.read(file).percent().equals("100%");
        File cache = new File(args[0]);
        String oldName = "compute-" + java.util.UUID.nameUUIDFromBytes(
                ("driver" + (char)10 + "false").getBytes(java.nio.charset.StandardCharsets.UTF_8)) + ".progress";
        Files.writeString(new File(cache, oldName).toPath(), stamp+"8092 8092 0");
        Context context = new Context() { public File getExternalFilesDir(String unused) { return cache; } };
        assert ComputeProgress.forBuild(context, "title", null) == null;
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"100 8092 0");
        ComputeProgress atStart = ComputeProgress.forBuild(context, "title", null);
        assert atStart.done == 100;
        // The start's boot hold went on with the pass: the overlay said "Compute paused, 19%" for a whole session with every compute shader made (Ocarina on Dev 801)
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"6000 8092 0");
        ComputeProgress later = atStart.now(context, "title", null); assert later.done == 6000;
        Files.delete(ComputeProgress.file(context, cache, "title").toPath()); assert later.now(context, "title", null) == later;
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"8092 8092 0");
        for (String off : new String[]{null, "0"}) { AdvancedSettings.parts = off; assert ComputeProgress.forBuild(context, "title", null).total == 8092; }
        assert !ComputeProgress.forBuild(context, "title", null).measures();   // full while a pass runs: the screen may not say 100%
        AdvancedSettings.parts = "1";   // a game prepared before the parts were asked for: not complete until their pass ran
        assert !ComputeProgress.forBuild(context, "title", null).measures();   // only the uncounted parts are left
        // A checkpoint can advance within one percent or change scale without making anything.
        ComputeProgress.Saved saved = new ComputeProgress.Saved();
        assert saved.advanced(context, "title", null);
        File baseRecord = ComputeProgress.file(context, cache, "title");
        File plan = new File(baseRecord + ".parts"), recipes = new File(baseRecord + ".logged");
        // With no previous cache and no compute shaders, the very first saved part counts.
        Files.delete(baseRecord.toPath());
        ComputeProgress.Saved empty = new ComputeProgress.Saved();
        assert !empty.advanced(context, "title", null);
        Files.writeString(plan.toPath(), stamp+"100 16000 0");
        ComputeProgress.Saved orphan = new ComputeProgress.Saved();
        assert !orphan.advanced(context, "title", null);
        Files.writeString(baseRecord.toPath(), stamp+"0 0 0");
        assert empty.advanced(context, "title", null) : "first parts";
        assert !orphan.advanced(context, "title", null) : "previous parts";
        Files.writeString(baseRecord.toPath(), stamp+"8092 8092 0");
        Files.writeString(plan.toPath(), stamp+"0 20000 0");
        assert !saved.advanced(context, "title", null);
        Files.writeString(plan.toPath(), stamp+"1 20000 0");
        assert saved.advanced(context, "title", null);
        for (String counts : new String[]{"1 20000 0", "3 20000 2", "0 24000 0", "1 24000 0", "broken"}) {
            Files.writeString(plan.toPath(), stamp+counts);
            assert !saved.advanced(context, "title", null) : counts;
        }
        Files.writeString(plan.toPath(), stamp+"2 24000 0");
        assert saved.advanced(context, "title", null);
        Files.writeString(recipes.toPath(), stamp+"1 700 0");
        assert saved.advanced(context, "title", null);
        // Rechecking stored parts can replace an old full record long after compute
        // starts. This can happen even with the same compute cache and plan size.
        for (boolean replace : new boolean[]{false, true}) {
            Files.writeString(baseRecord.toPath(), stamp+"8092 8092 0");
            Files.writeString(plan.toPath(), stamp+"16000 16000 0");
            Files.writeString(recipes.toPath(), stamp+"700 700 0");
            ComputeProgress.Saved renewal = new ComputeProgress.Saved();
            renewal.advanced(context, "title", null);
            if (replace) Files.writeString(baseRecord.toPath(), "1 fedcba0987654321 0 4000 0");
            assert !renewal.advanced(context, "title", null);
            Files.writeString(recipes.toPath(), stamp+"0 700 0");
            assert !renewal.advanced(context, "title", null);
            for (int pass = 1; pass <= 27; pass++) {
                Files.writeString(plan.toPath(), stamp+(pass * 100)+" 16000 0");
                assert renewal.advanced(context, "title", null) == (pass > 1) : "renewal " + pass;
            }
            for (String counts : new String[]{"broken", "0 18000 0", "2700 18000 0", "2800 18000 100", "16000 16000 0", "2700 16000 0"}) {
                Files.writeString(plan.toPath(), stamp+counts);
                assert !renewal.advanced(context, "title", null) : counts;
            }
            Files.writeString(recipes.toPath(), stamp+"1 700 0");
            assert renewal.advanced(context, "title", null);
            assert !renewal.advanced(context, "title", null);
        }
        Files.writeString(baseRecord.toPath(), stamp+"8092 8092 0");
        Files.delete(plan.toPath()); Files.delete(recipes.toPath());
        assert !saved.advanced(context, "title", null);
        // The first launch can replace a previous library's large cursor. A new identity
        // alone earns nothing. New work in the replacement library must count from zero.
        String replacement = "1 fedcba0987654321 ";
        Files.writeString(baseRecord.toPath(), replacement+"0 4000 0");
        assert !saved.advanced(context, "title", null);
        for (int pass = 1; pass <= 27; pass++) {
            Files.writeString(baseRecord.toPath(), replacement+(pass * 100)+" 4000 0");
            assert saved.advanced(context, "title", null) : pass;
        }
        for (String identity : new String[]{stamp, replacement, stamp, replacement}) {
            Files.writeString(baseRecord.toPath(), identity+"2700 4000 0");
            assert !saved.advanced(context, "title", null);
        }
        Files.writeString(baseRecord.toPath(), stamp+"8092 8092 0");
        // A successful pass with parts switched off writes no .parts file. Home must agree with the pass on each return from play.
        Job published = new Job(new File(cache, "published"));
        published.finishGpu(context);
        published.state("done", null, null);
        published.save();
        assert published.homeGpuPass(context);
        Setting.EXTRA_LINES.now = "DM_VK_PARTS=0";
        assert RendererEnv.lines(context, "title").equals(List.of("DM_VK_PARTS=1", "DM_VK_PARTS=0"));
        assert !published.homeGpuPass(context) : "requeued a successful pass with parts disabled";
        AdvancedSettings.parts = null;
        RendererEnv.on = true;
        published = new Job(published.file);
        assert !published.homeGpuPass(context) : "ignored the override after reopening the job";
        Job.install++;
        assert published.homeGpuPass(context) : "an app update still needs a pass";
        Job.install--;
        RendererEnv.on = false;
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"8091 8092 0");
        assert published.homeGpuPass(context) : "unfinished compute work still needs a pass";
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"8092 8092 0");
        Path global = cache.toPath().resolve("env.txt"), local = cache.toPath().resolve("env-title.txt");
        Files.writeString(global, "DM_VK_PARTS=1");
        assert !published.homeGpuPass(context);
        Files.writeString(local, "DM_VK_PARTS=1 # build parts");
        assert published.homeGpuPass(context);
        Files.delete(local);
        AdvancedSettings.parts = "0";
        Setting.EXTRA_LINES.now = "DM_VK_PARTS=1";
        Files.delete(global);
        assert published.homeGpuPass(context);
        Setting.EXTRA_LINES.now = "";
        AdvancedSettings.parts = "1";
        Files.writeString(global, "DM_VK_PARTS=1\\nDM_VK_PARTS=0 # skip parts");
        assert !published.homeGpuPass(context);
        Files.delete(global);
        assert published.homeGpuPass(context);
        // Parts the pass left out: worth another pass only when the storage was the reason and has room now (Kirby Air Riders on the Thor: all 19,235, and the game counted as done)
        Context roomy = new Context() { public File getExternalFilesDir(String unused) { return new Room(args[0]); } };
        File left = new File(ComputeProgress.file(roomy, cache, "title") + ".parts"), why = new File(left + ".short");
        Files.writeString(left.toPath(), stamp+"19235 19235 19235"); Room.free = 100L << 30;
        assert ComputeProgress.partsRoom(roomy, "title", null) == 0 && !ComputeProgress.partsFitNow(roomy, "title", null);   // the store's own limit: room does not help
        Files.writeString(why.toPath(), "1"); long need = ComputeProgress.partsRoom(roomy, "title", null);
        assert need > 3L << 30 && need < 4L << 30 : need;
        assert ComputeProgress.partsFitNow(roomy, "title", null); Room.free = need - 1; assert !ComputeProgress.partsFitNow(roomy, "title", null);
        // pt_room checks whole MiB. Even one skipped part needs 2049 MiB free before the pass can make progress.
        Files.writeString(left.toPath(), stamp+"50 50 1");
        Room.free = (2049L << 20) - 4096;
        assert !published.homeGpuPass(roomy) : "the next pass would skip the same part again";
        Room.free = 2049L << 20;
        assert published.homeGpuPass(roomy);
        Files.writeString(left.toPath(), stamp+"19235 19235 0"); assert ComputeProgress.partsRoom(roomy, "title", null) == 0;   // made since
        Files.delete(why.toPath()); Files.delete(left.toPath());
        // No share until the parts are counted, then one that never falls (Ocarina on the Pixel: 60 %, an hour later 38 %)
        File counting = ComputeProgress.file(context, cache, "title"), laterParts = new File(counting + ".parts"); float last = -1;
        for (int[] r : new int[][]{{100, 5999, -1, 0}, {5999, 5999, -1, 0}, {5999, 5999, 0, 45429}, {5999, 5999, 20000, 45429}, {5999, 5999, 45429, 45429}}) {
            Files.writeString(counting.toPath(), stamp+r[0]+" "+r[1]+" 0"); if (r[2] >= 0) Files.writeString(laterParts.toPath(), stamp+r[2]+" "+r[3]+" 0");
            ComputeProgress p = ComputeProgress.forBuild(context, "title", null);
            assert r[2] < 0 ? p.share() == -1 && !p.percent().contains("%") && !p.detail().contains("%") : p.share() > last && p.percent().contains("%") : p.detail();
            last = p.share();
        }
        assert last == 1;
        // A second parts count adds work after the first one already appeared on Home.
        File manifest = new File(cache, "job.json");
        Job translating = new Job(manifest);
        translating.gpu = false;
        translating.active = Job.SHADERS;
        assert !translating.progressReport(0).contains("profileShaders") : "unknown profile count";
        translating.profile = new Profile();
        translating.profile.shaderTotal = 71;
        assert translating.progressReport(0).contains("profileShaders=71") : "failure before translation lost the scan count";
        assert translating.stepTotal(Job.SHADERS) == 0 : "profile and translation totals are different";
        Job job = new Job(manifest);
        job.step("pack").put("seen", 1000L);
        assert !job.progressReport(50000L).contains("quietSeconds") : "old job used completed pack time";
        assert job.startGpuAttempt() == 1;
        assert job.progressReport(job.o.optLong("gpu_attempt_at") + 5000L).contains("quietSeconds=5");
        job.saveProgress(context, true);
        job = new Job(manifest);
        assert job.startGpuAttempt() == 2;
        job.beginGpu(context);
        Files.writeString(laterParts.toPath(), stamp+"34111 38902 0");
        job.saveProgress(context, false);
        float before = part(job);
        assert job.driverProgress().done == 40110 && job.driverProgress().total == 44901;
        assert percent(before).equals("89%") : percent(before);
        assert job.o.optLong("gpu_seen") > 0 : "first GPU sample not timed";
        String checkpoint = Files.readString(manifest.toPath());
        job.o.put("gpu_seen", 1000L);
        job.saveProgress(context, false);
        assert job.o.optLong("gpu_seen") == 1000L : "polling is not progress";
        Files.writeString(laterParts.toPath(), stamp+"34112 38902 0");
        job.saveProgress(context, false);
        assert job.o.optLong("gpu_seen") > 1000L : "same-percentage progress not timed";
        String report = job.progressReport(job.o.optLong("gpu_seen") + 2000L);
        assert report.contains("quietSeconds=2") && report.contains("40111/44901") && report.contains("40110/44901") : report;
        for (int count = 34113; count <= 34114; count++) {
            Files.writeString(laterParts.toPath(), stamp+count+" 38902 0");
            job.saveProgress(context, false);
        }
        String recent = job.progressReport(System.currentTimeMillis());
        assert recent.contains("40113/44901") && recent.contains("40112/44901")
                && recent.contains("40111/44901") && !recent.contains("40110/44901") : recent;
        assert Files.readString(manifest.toPath()).equals(checkpoint) : "extra progress write";
        job.gpuNoProgress();
        job.gpuRetry();
        job.gpuDisconnected(12000L, 18000L);
        job.gpuRetry();
        job.gpuError(-28);
        job.saveProgress(context, true);
        job = new Job(manifest);
        job.state("paused", "storage", null);
        assert job.progressReport(0).contains("gpuStatus=-28") : "storage pause lost native error without a log";
        job.state("failed", null, "failed");
        assert job.progressReport(0).contains("gpuRetries=2") : "failed pass lost retries";
        assert job.progressReport(0).contains("gpuNoProgress=1") && job.progressReport(0).contains("gpuDisconnects=1")
                : "a stalled process and a crash must be distinguishable";
        assert job.gpuLossStart() == 12000L && job.gpuLossEnd() == 18000L : "failed pass lost disconnect";
        job = new Job(manifest);
        assert job.gpuStarts() == 1 : "making progress should permit another interruption";
        assert job.startGpuAttempt() == 2;
        String resumed = job.progressReport(System.currentTimeMillis());
        assert !resumed.contains("/44901") && resumed.contains("gpuRetries=0") : "stale attempt: " + resumed;
        assert job.gpuLossStart() == 0 && job.gpuLossEnd() == 0 : "stale disconnect";
        assert !resumed.contains("gpuNoProgress=") && !resumed.contains("gpuDisconnects=") : "stale stop counts";
        assert !resumed.contains("gpuStatus=") : "stale compiler error";
        job.beginGpu(context);
        Files.writeString(laterParts.toPath(), stamp+"34111 62357 0");
        ComputeProgress more = ComputeProgress.forBuild(context, "title", null);
        assert more.done == 40110 && more.total == 68356 && !more.finished();
        assert part(job) == before;
        job.saveProgress(context, false);
        assert part(job) >= before;
        assert job.gpuStarts() == 2 : "a higher total alone is not progress";
        job.state("paused", "thermal", null);
        job.saveProgress(context, true);
        float after = part(new Job(manifest));
        assert after >= before && after < 1 : percent(before) + " -> " + percent(after);
        assert more.detail(percent(after)).equals("[89%, 40,110, 68,356]");
        assert Files.readString(laterParts.toPath()).equals(stamp+"34111 62357 0");
        job = new Job(manifest);
        assert job.gpuStarts() == 0 : "an ordinary pause is not a lost process";
        job.state("running", null, null);
        job.beginGpu(context);
        Files.writeString(laterParts.toPath(), stamp+"48111 62357 0");
        job.saveProgress(context, false);
        assert job.percent() == 94 : "stuck after 14,000 more: " + job.percent();
        assert job.driverProgress().done == 54110;
        GameChecks.own = job;
        Game game = new Game();
        assert computeDetail(game, more).equals("[94%, 54,110, 68,356]");
        after = part(job);
        job = new Job(manifest);
        job.beginGpu(context);
        assert part(job) == after;
        Files.delete(laterParts.toPath());   // counting again
        job.saveProgress(context, false);
        assert part(job) == after;
        Files.writeString(laterParts.toPath(), stamp+"62356 62357 0");
        job.saveProgress(context, false);
        assert percent(part(job)).equals("99%");
        Files.writeString(laterParts.toPath(), stamp+"62357 62357 0");
        job.saveProgress(context, false);
        assert job.percent() == 99;   // full count, still waiting for the driver
        job.state("done", null, null); job.saveProgress(context, true);
        assert percent(part(new Job(manifest))).equals("100%");
        job = new Job(manifest);
        job.state("running", null, null);
        Files.writeString(laterParts.toPath(), stamp+"34111 62357 0");
        job.saveProgress(context, true);   // before the new pass starts, its files still belong to an earlier one
        assert part(job) == 0 : percent(part(job));
        job.beginGpu(context);
        for (int i=0; i<10; i++) job.saveProgress(context, false);   // a slow bind, even another pass's partial count must not appear
        assert job.percent() == 0 && job.driverProgress() == null : "stale " + job.percent();
        GameChecks.own = job; assert computeDetail(game, more).equals("preparing");
        job.gpu = false;
        Job code = new Job(new File(cache, "rewrite.json")); code.gpu = false;
        code.step("rewrite").put("state", "running").put("stage", "code").put("done", 412).put("total", 1000).put("rewrite_phase", "scan");
        code.saveProgress(context, true);
        int overall = code.percent();
        assert code.rewriteText().endsWith("412 of 1,000") : code.rewriteText();
        code.step("rewrite").put("done", 413);
        code.saveProgress(context, true);
        assert code.percent() == overall && code.rewriteText().endsWith("413 of 1,000");
        code.step("rewrite").put("state", "pending");
        assert code.rewriteText().equals("rewrite") : "stale rewrite count";
        for (String s : new String[]{"identify", "rewrite", "split"}) job.step(s).put("state", "done");
        job.saveProgress(context, true);
        assert job.percent() == 0 : "credited steps from the previous version: " + job.percent();
        job.step("shaders").put("state", "pending").put("started", 1).put("total", 100).put("done", 94);
        job.saveProgress(context, false);
        assert job.percent() == 0 : "pending step credited its last attempt";
        job.step("shaders").put("state", "running");
        job.saveProgress(context, false);
        int translated = job.percent();
        assert translated > 0 && translated < 99;
        job.step("shaders").put("done", 0); job.saveProgress(context, false);   // reopened translation
        assert job.percent() == translated;
        job.gpu = true; job.beginGpu(context);
        job.saveProgress(context, false);
        assert job.percent() == translated;
        Files.writeString(laterParts.toPath(), stamp+"35111 62357 0");
        job.saveProgress(context, false);
        assert job.percent() > translated && job.percent() < 100;
        int withDriver = job.percent();
        job = new Job(manifest); job.beginGpu(context); job.saveProgress(context, false);
        assert job.percent() == withDriver;   // rereading the same count cannot advance the bar
        Files.delete(manifest.toPath());
        job = new Job(manifest);
        assert part(job) == 0;
        for (String state : new String[]{"done", "paused"}) for (boolean kept : new boolean[]{true, false}) {
            Job changed = new Job(manifest);
            changed.gpu = false;
            changed.state(state, "thermal", null);
            changed.o.put("percent", 98).put("gpu_from", 50).put("gpu_at", 150).put("gpu_total", 1100).put("gpu_done", 1050);
            for (String name : Job.STEPS) changed.step(name).put("state", "done").put("started", 1);
            Job.Outputs.split = kept;
            changed.resetChainSteps();
            assert "paused".equals(changed.state()) && "done".equals(changed.stepState("split")) == kept;
            assert "pending".equals(changed.stepState("shaders"));
            changed.saveProgress(context, true);
            assert changed.percent() == 0 : "credited the previous job's steps";
            changed.gpu = true;
            assert changed.driverProgress() == null && !changed.o.has("gpu_from") && !changed.o.has("gpu_at");
            Files.delete(manifest.toPath());
        }
        // Pause after publishing a reused library. A translator update requires a fresh scan,
        // but the same tables can still match the pack's library under the same Vulkan chain.
        Job update = new Job(manifest) { String buildKey() { return "generated"; } };
        assert update.takeLibrary();
        for (String name : Job.STEPS) update.step(name).put("state", "done");
        update.state("paused", "user", null);
        update.o.put("percent", 47);
        Job.Outputs.split = true;
        update.resetChainSteps();
        assert update.percent() == 0 && update.stepState("split").equals("pending") && !update.o.has("shader_cache");
        update.step("split").put("state", "done");
        assert update.takeLibrary() : "a successful reuse before the scan blocked the matching library";
        update.save();
        assert !new Job(manifest).takeLibrary() : "a refusal in this run must still force translation on retry";
        Files.delete(manifest.toPath());
        // A stale parts record must not drown out the current compute count. No edits to any driver record.
        File prior = new File(counting + ".logged");
        Files.writeString(prior.toPath(), stamp+"8600 9000 0");
        Files.writeString(laterParts.toPath(), stamp+"60000 60000 0");
        job.beginGpu(context);
        Files.writeString(counting.toPath(), stamp+"100 1000 0");
        job.saveProgress(context, false);
        int early = job.percent();
        assert early > 0 && early < 10 && job.driverProgress().done == 100 && job.driverProgress().uncounted;
        Files.writeString(counting.toPath(), stamp+"900 1000 0");
        job.saveProgress(context, false);
        assert job.percent() > early && job.percent() <= 20 && job.driverProgress().done == 900;
        Files.writeString(counting.toPath(), stamp+"1000 1000 0");
        Files.writeString(prior.toPath(), stamp+"0 90 0");
        Files.writeString(laterParts.toPath(), stamp+"4000 8000 0");
        job.saveProgress(context, false);
        assert job.percent() > 20 && job.driverProgress().total == 9090 && job.driverProgress().done == 5000;
        job.state("paused", "thermal", null); job.saveProgress(context, true);
        int paused = job.percent();
        Files.writeString(laterParts.toPath(), stamp+"7900 8000 0");
        job.saveProgress(context, false);
        assert job.percent() == paused && job.driverProgress().done == 5000;
        for (int pct = 0; pct <= 100; pct++) assert percent(pct / 100f).equals(pct + "%");
        Files.delete(prior.toPath()); Files.delete(manifest.toPath());
        job = new Job(manifest);
        job.beginGpu(context);
        // The compiler can install the bundled driver after the job starts. Its old cursor must not be credited either.
        Prefs.driver = "bundled";
        File selected = ComputeProgress.file(context, cache, "title");
        Files.writeString(selected.toPath(), stamp+"900 1000 0");
        job.saveProgress(context, false);
        assert job.percent() == 0;
        Files.writeString(selected.toPath(), stamp+"200 1000 0");
        job.saveProgress(context, false);
        assert job.percent() > 0 && job.driverProgress().done == 200 : "did not follow the compiler's driver";
        Prefs.driver = "driver"; AdvancedSettings.parts = "0";
        Files.writeString(selected.toPath(), stamp+"400 1000 0");
        job.saveProgress(context, false);
        assert job.driverProgress().done == 400 && job.driverProgress().uncounted;
        // The selected driver's complete compute record allows Play, regardless of the other driver's estimate.
        int displayed = job.percent();
        assert displayed < 100 && ComputeProgress.allBuilt(context, cache, "title");
        AdvancedSettings.parts = "1";
        assert job.percent() == displayed && !ComputeProgress.allBuilt(context, cache, "title");   // parts are still missing
        Files.delete(selected.toPath()); Files.delete(manifest.toPath());
        job = new Job(manifest);
        job.driver = false;
        for (String s : Job.STEPS) job.step(s).put("started", 1).put("state", "done");
        job.saveProgress(context, false);
        assert job.percent() == 99;
        Files.delete(laterParts.toPath()); Files.writeString(counting.toPath(), stamp+"8092 8092 0");
        assert ComputeProgress.forBuild(context, "title", null).done == 8092 && ComputeProgress.forBuild(context, "title", null).total == 8093;
        Files.writeString(new File(ComputeProgress.file(context, cache, "title") + ".parts").toPath(), stamp+"0 0 0");   // (nothing to make on this driver)
        assert ComputeProgress.forBuild(context, "title", null).done == 8092 && ComputeProgress.forBuild(context, "title", null).total == 8092;
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"100 8092 0");
        Files.writeString(new File(ComputeProgress.file(context, cache, "title") + ".parts").toPath(), stamp+"10 50 0");   // the shader parts' own record
        assert ComputeProgress.forBuild(context, "title", null).measures() && ComputeProgress.forBuild(context, "title", null).done == 110 && ComputeProgress.forBuild(context, "title", null).total == 8142;
        AdvancedSettings.parts = null; assert ComputeProgress.forBuild(context, "title", null).total == 8092;   // turned off again
        // The pipelines earlier plays recorded come last: a pass with every part made is not at its end (Ocarina on Dev 763: 39,558 of 39,558, and five minutes still to come)
        File logged = new File(ComputeProgress.file(context, cache, "title") + ".logged");
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"8092 8092 0"); Files.writeString(logged.toPath(), stamp+"0 2796 0");
        assert ComputeProgress.forBuild(context, "title", null).measures() && ComputeProgress.forBuild(context, "title", null).total == 10888;
        AdvancedSettings.parts = "1"; Files.writeString(new File(ComputeProgress.file(context, cache, "title") + ".parts").toPath(), stamp+"50 50 0");
        assert ComputeProgress.forBuild(context, "title", null).measures() && !ComputeProgress.allBuilt(context, cache, "title") && ComputeProgress.forBuild(context, "title", null).done == 8142;
        Files.writeString(logged.toPath(), stamp+"2796 2796 0"); assert ComputeProgress.allBuilt(context, cache, "title");
        Files.writeString(logged.toPath(), stamp+"0 0 0"); assert ComputeProgress.allBuilt(context, cache, "title");   // nothing recorded
        assert ComputeProgress.builtOnce(context, cache, "title"); Files.writeString(logged.toPath(), stamp+"0 2796 0");
        assert ComputeProgress.builtOnce(context, cache, "title") && ComputeProgress.partsBuilt(context, "title", null);   // Play during it: no question
        Files.delete(logged.toPath()); Files.delete(new File(ComputeProgress.file(context, cache, "title") + ".parts.whole").toPath()); AdvancedSettings.parts = null;
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"100 8092 0");
        Files.writeString(new File(ComputeProgress.file(context, cache, "title") + ".parts").toPath(), stamp+"10 50 0");
        // With no choice of the player's the driver decides, and a start leaves the recorded list out only once every part is made
        RendererEnv.on = true; assert ComputeProgress.forBuild(context, "title", null).total == 8142 && !ComputeProgress.partsBuilt(context, "title", null);
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"8092 8092 0"); assert !ComputeProgress.partsBuilt(context, "title", null);
        Files.writeString(new File(ComputeProgress.file(context, cache, "title") + ".parts").toPath(), stamp+"50 50 7");   // the storage was full: seven were not made
        assert !ComputeProgress.partsBuilt(context, "title", null) && ComputeProgress.forBuild(context, "title", null).done == 8142;
        ComputeProgress partial = ComputeProgress.forBuild(context, "title", null);
        assert partial.skipped == 7 && !ComputeProgress.allBuilt(context, cache, "title") : partial.skipped + " skipped, " + partial.detail();
        assert partial.detail().equals("[8,135, 7, 0]") && ComputeProgress.builtOnce(context, cache, "title");
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"8092 8092 2");
        Files.writeString(logged.toPath(), stamp+"8 10 3");
        partial = ComputeProgress.forBuild(context, "title", null);
        assert partial.skipped == 12 && partial.detail().equals("[8,138, 12, 2]") : partial.detail();
        Files.delete(new File(ComputeProgress.file(context, cache, "title") + ".parts").toPath());
        assert ComputeProgress.forBuild(context, "title", null).skipped == 5;   // even while parts are uncounted
        Files.delete(logged.toPath());
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"8092 8092 0");
        Files.writeString(new File(ComputeProgress.file(context, cache, "title") + ".parts").toPath(), stamp+"50 50 0"); assert ComputeProgress.partsBuilt(context, "title", null);
        AdvancedSettings.parts = "0"; assert !ComputeProgress.partsBuilt(context, "title", null) && ComputeProgress.forBuild(context, "title", null).total == 8092;
        AdvancedSettings.parts = null; RendererEnv.on = false; assert !ComputeProgress.partsBuilt(context, "title", null);
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"100 8092 0");
        Files.writeString(new File(ComputeProgress.file(context, cache, "title") + ".parts").toPath(), stamp+"10 50 0");
        // Whether Play may start without a question: the whole set of shaders and every pass
        assert !ComputeProgress.allBuilt(context, cache, "title");   // 100 of 8,092 pipelines
        Files.writeString(ComputeProgress.file(context, cache, "title").toPath(), stamp+"8092 8092 0");
        assert ComputeProgress.allBuilt(context, cache, "title");
        AdvancedSettings.parts = "1"; assert !ComputeProgress.allBuilt(context, cache, "title");   // 10 of 50 shader parts
        AdvancedSettings.parts = null; Pack.problem = "no library"; assert !ComputeProgress.allBuilt(context, cache, "title");   // built while playing
        Pack.older = cache; assert ComputeProgress.allBuilt(context, cache, "title");   // a whole set of an older version
        Files.delete(ComputeProgress.file(context, cache, "title").toPath()); assert !ComputeProgress.allBuilt(context, cache, "title");   // no pass ran for this driver
        assert !ComputeProgress.builtOnce(context, cache, "title");
        // Play during a renewal: an update makes the shader parts again, over a game that was built completely
        Pack.problem = null; Pack.older = null; AdvancedSettings.parts = "1";
        File record = ComputeProgress.file(context, cache, "title"), parts = new File(record + ".parts");
        Files.writeString(record.toPath(), stamp+"8092 8092 0"); Files.writeString(parts.toPath(), stamp+"10 50 0");
        Files.deleteIfExists(new File(record + ".parts.whole").toPath());
        assert !ComputeProgress.builtOnce(context, cache, "title") && !ComputeProgress.partsBuilt(context, "title", null);   // the parts were never complete
        Files.writeString(parts.toPath(), stamp+"50 50 0"); assert ComputeProgress.builtOnce(context, cache, "title");   // complete: noted
        Files.writeString(parts.toPath(), stamp+"0 50 0");
        assert !ComputeProgress.allBuilt(context, cache, "title") && ComputeProgress.builtOnce(context, cache, "title") && ComputeProgress.partsBuilt(context, "title", null);
        Files.writeString(record.toPath(), stamp+"0 8092 0"); assert ComputeProgress.builtOnce(context, cache, "title");   // new steps for the same library and driver
        Pack.problem = "no library"; assert !ComputeProgress.builtOnce(context, cache, "title"); Pack.problem = null;
        Files.writeString(record.toPath(), "1 fedcba0987654321 0 8092 0"); assert !ComputeProgress.builtOnce(context, cache, "title");   // another library, driver or build switches: nothing old fits
        Files.writeString(record.toPath(), "1 fedcba0987654321 8092 8092 0"); assert !ComputeProgress.builtOnce(context, cache, "title");
        Files.writeString(parts.toPath(), stamp+"50 50 0"); assert ComputeProgress.builtOnce(context, cache, "title");
        Files.writeString(parts.toPath(), stamp+"0 50 0"); assert ComputeProgress.builtOnce(context, cache, "title");   // the note follows the new one
        Files.delete(parts.toPath()); AdvancedSettings.parts = null; assert ComputeProgress.builtOnce(context, cache, "title");
        AdvancedSettings.parts = "1"; Files.delete(new File(record + ".parts.whole").toPath());
        assert !ComputeProgress.builtOnce(context, cache, "title");   // whole without the parts is no note for a game that now wants them
        Pack.profile = new Profile(); Files.delete(record.toPath()); assert !ComputeProgress.builtOnce(context, cache, "title");
        Pack.profile.noShaders = true; assert ComputeProgress.builtOnce(context, cache, "title");   // a game that brings its own shaders has nothing to build: Play never asks
        Pack.profile.noShaders = false; Pack.profile.asksAll = true; Pack.problem = "no library"; assert ComputeProgress.builtOnce(context, cache, "title");   // nor one whose search found no shader
    }
}
''')
            subprocess.run(['javac', '-d', d, str(src), str(src.parent / 'Words.java'), str(SERVICE.parent / 'PrepareProgress.java'),
                            str(src.parent / 'PrepareFacts.java'), str(src.parent / 'ReportLog.java'), str(src.parent / 'LogWindow.java'),
                            str(src.parent / 'LogDigest.java'), str(src.parent / 'ExitNotice.java'),
                            str(root / 'Context.java'), str(root / 'Log.java'), str(root / 'ProgressTest.java')], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.ProgressTest', d], check=True)

    def test_shader_reader_version(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            for name in ('libpython3.14', 'libnxpack', 'libcra', 'libzbicdec', 'libnxaes'):
                (root / (name + '.so')).write_bytes(b'first')
            with ZipFile(root / 'python.zip', 'w') as z: z.writestr('module.py', 'first')
            def reader(year, readme, archive='first'):
                with ZipFile(root / 'tools.zip', 'w') as z:
                    for path, data in [('prepare/shaders/shader_split.py', 'same'), ('prepare/formats/nup.py', archive), ('titles/example/README.md', readme)]:
                        z.writestr(ZipInfo(path, (year, 1, 1, 0, 0, 0)), data)
                return subprocess.check_output([sys.executable, REPO / 'prepare/formats/split_reader.py', root, root], text=True).strip()
            version = reader(2025, 'old')
            self.assertRegex(version, '^[0-9a-f]{16}$')
            self.assertEqual(version, reader(2026, 'new'))
            self.assertNotEqual(version, reader(2026, 'new', 'second'))
            (root / 'libcra.so').write_bytes(b'second')
            self.assertNotEqual(version, reader(2025, 'old'))

    def test_reader_update_retries_only_unfinished_work(self):
        service = (SERVICE.parent / 'PackService.java').read_text()
        panel = (SERVICE.parent / 'Ondevice.java').read_text()
        engine = (SERVICE.parent / 'PackNative.java').read_text()
        stamp = engine[engine.index('    static String reader(Context c)'):engine.index('    static void packInterrupt()')]
        old, = [line for line in (launcher_src.APP / 'main/java/dev/nxnative/android/Profile.java').read_text().splitlines() if 'boolean searchOld(' in line]
        home = panel[panel.index('\n    }', panel.index('static boolean pairsOld(')) + 6:panel.index('        Job adopt(DumpCheck.Result r, File pack)')]
        missing = service.index('                if (p == null || p.shaderInputs.isEmpty())')
        retry = service[service.index('                if (', service.index('\n                }', missing)):service.index('            }\n            if (j.needsPublishedGpuPass(this))')]
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'Reader.java'
            src.write_text("""import java.io.*;
import java.nio.charset.StandardCharsets;
class BuildConfig { static String NX_COMMIT = "new", NX_SEARCH_VERSION = "2"; }
class Profile {
    boolean generated = true, asksAll; int unreadable, shaderTotal; String reader = "", search = "";
""" + old + """
}
class Context {
    String stamp = "1234567890abcdef";
    Context getAssets() { return this; }
    InputStream open(String file) throws IOException {
        if (stamp == null || !file.equals("pack/reader.txt")) throw new IOException();
        return new ByteArrayInputStream(stamp.getBytes(StandardCharsets.UTF_8));
    }
}
class PackNative {
""" + stamp + """
}
class Pack {
    static Profile profile;
    File dir; String titleId;
    static Profile profileFor(File dir, String id) { return profile; }
}
class DumpLayout { static class Split { static Split from(File f) { return null; } } }
class PackCheck { static Boolean code(Context c, Pack p, File dump) { return true; } }
class Ondevice {
    static boolean ownPack(File d, File p, String id) { return true; }
    static boolean failedOld(Context c, File d, File p, String id) { return false; }
    static boolean pairsOld(Context c, File d, File p, String id) { return false; }
""" + home + """
    }
}
class Job {
    static final int SHADERS = 3;
    int next; boolean code; String pending = "";
    int next() { return next; } boolean codeOnly() { return code; }
    void stepState(String step, String state) { pending += step + " " + state + " "; }
}
public class Reader extends Context {
    static void stepLog(Job j, String text) {}
    void check(int next, int unreadable, String reader, boolean code, boolean expect) {
        Profile p = new Profile(); p.unreadable = unreadable; p.reader = reader;
        p.asksAll = reader.startsWith("empty-");
        Job j = new Job(); j.next = next; j.code = code;
""" + retry + """
        String want = expect ? "split pending shaders pending pack pending " : "";
        if (!j.pending.equals(want)) throw new AssertionError(j.pending);
    }
    public static void main(String[] args) { new Reader().run(); }
    void run() {
        Profile p = Pack.profile = new Profile(); p.unreadable = 1; p.asksAll = true;
        p.reader = "empty-1234567890abcdef";
        if (Ondevice.refresh(this, null, new Pack()).needed()) throw new AssertionError("same reader searched again");
        if (!new Ondevice.Refresh(this, null, null, "", false, true).shaders) throw new AssertionError("explicit search");
        if (!new Ondevice.Refresh(this, null, null, "", true, false).needed()) throw new AssertionError("code update");
        stamp = null;
        if (!Ondevice.refresh(this, null, new Pack()).shaders) throw new AssertionError("missing reader version");
        stamp = "1234567890abcdef";
        p.asksAll = false;
        if (!Ondevice.refresh(this, null, new Pack()).shaders) throw new AssertionError("partial result");
        p.asksAll = true;
        p.reader = "empty-aaaaaaaaaaaaaaaa";
        if (!Ondevice.refresh(this, null, new Pack()).shaders) throw new AssertionError("changed reader");
        p.reader = "old";
        if (!Ondevice.refresh(this, null, new Pack()).shaders) throw new AssertionError("legacy scan");
        p.asksAll = false; p.unreadable = 0; p.shaderTotal = 3;   // searched to the end
        p.search = "1";
        if (!Ondevice.refresh(this, null, new Pack()).shaders) throw new AssertionError("older search");
        p.search = "2";
        if (Ondevice.refresh(this, null, new Pack()).needed()) throw new AssertionError("searched twice by the same search");
        Pack.profile = null;
        if (Ondevice.refresh(this, null, new Pack()).needed()) throw new AssertionError("no profile");
        check(-1, 0, "old", false, false);
        check(-1, 1, "old", false, false);
        check(3, 0, "old", false, false);
        check(3, 1, "new", false, false);
        check(3, 1, "old", true, false);
        check(3, 1, "old", false, true);
        check(4, 1, "old", false, true);
        check(3, 1, "empty-1234567890abcdef", false, false);
        check(3, 1, "empty-aaaaaaaaaaaaaaaa", false, true);
    }
}
""")
            subprocess.run(['javac', '-d', d, str(src)], check=True)
            subprocess.run(['java', '-cp', d, 'Reader'], check=True)

    def test_a_lost_pack_is_not_ready(self):
        """A finished job whose pack.tsv a sudden restart left as zeros, cut short or took away said "Ready to play." with no Play, and nothing repaired it (Burnout, Dev 795)"""
        android = launcher_src.APP
        job = (android / 'ondevice/java/dev/nxnative/android/Job.java').read_text()
        lost = job[job.index('    boolean lostPack() {'):job.index('    synchronized String gpuStepText() {')]
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'Lost.java'
            src.write_text("""import java.io.*;
class Pack { String half; String unfinishedModule() { return half; }
    static Pack read(File f) throws IOException { if (f.getName().equals("bad")) throw new IOException("zeros"); Pack p = new Pack(); p.half = f.getName().equals("half") ? "main" : null; return p; }
    static String libraryProblem(File f, String id) { return f.getName().equals("good") ? null : "none"; }
    static File playableLibrary(File f, String id) { return f.getName().equals("older") ? f : null; } }
public class Lost { String state, name; boolean code; boolean codeOnly() { return code; } String titleId() { return "x"; } String state() { return state; } File pack() { return new File(name); }
""" + lost + """    static boolean of(String s, String n) { Lost l = new Lost(); l.state = s; l.name = n; return l.lostPack(); }
    public static void main(String[] a) { System.out.print(of("done", "bad") + " " + of("done", "half") + " " + of("done", "good") + " " + of("running", "bad")
        + " " + of("done", "nolib") + " " + of("done", "older")); Lost l = new Lost(); l.state = "done"; l.name = "nolib"; l.code = true; System.out.print(" " + l.lostPack()); } }
""")
            subprocess.run(['javac', '-d', d, str(src)], check=True)
            out = subprocess.run(['java', '-cp', d, 'Lost'], check=True, capture_output=True, text=True).stdout
        self.assertEqual(out, 'true true false false true false false', 'no library: lost, unless an older one plays or the shaders were left out')
        screen = (android / 'ondevice/java/dev/nxnative/android/Ondevice.java').read_text()
        self.assertIn('!alive && j.lostPack() && listed(j)', screen, "the game's own card shows, which says what it needs")
        checked = screen[screen.index('        void checked('):screen.index('        void askPrepare(')]
        for line in checked.splitlines():   # an automatic look still never starts a whole Prepare, but for a pack that is lost
            if 'if (card &&' in line and ('f.pack == null' in line or 'CODE_AND_SHADERS' in line):
                self.assertIn('!repair', line)
        repair = screen[screen.index('static boolean autoRepair('):]
        repair = repair[:repair.index('\n    }')]
        self.assertIn('ExitWatch.gameRunning(a) || !autoTried.add("repair:"', repair, 'not beside a game, and once')
        main = (android / 'main/java/dev/nxnative/android/GameChecks.java').read_text()
        self.assertIn('Ondevice.autoRepair(', main)
        problem = main[main.index('String lost = Pack.libraryProblem('):main.index('s.off = GameSettings.layerOff(')]
        self.assertIn('if (lost != null && (!dump || nx || started) && Pack.shadersOnDemand(', problem, 'a game file without its library is not "Ready" (EVERSPACE, Dev 810)')
        self.assertRegex(problem, r's\.lost = dump && !nx && !s\.playable && !started && stoppedJob\(gd, g\.titleId\) == null && Ondevice\.appMade\(')
        self.assertIn('boolean onLayer = !repair && ', checked, 'the repair makes the shaders too')

    def test_play_starts_during_a_renewal(self):
        """Play asks by what was built once, and the note is taken before the pass opens the record (Mario Kart World on Dev 758 asked for the 57 s of a renewal)"""
        main = (launcher_src.APP / 'main/java/dev/nxnative/android/StartGame.java').read_text()
        ask = main[main.index('static boolean buildsFirst('):]
        self.assertIn('ComputeProgress.builtOnce(c, pack, g.titleId)) return false;', ask[:ask.index('\n    }')])
        service = (launcher_src.APP / 'ondevice/java/dev/nxnative/android/PackService.java').read_text()
        keep = service[service.index('private void keepOlder('):]
        self.assertLess(keep.index('ComputeProgress.builtOnce('), keep.index('return;'))
        finish = service[service.index('private boolean finishGpu('):]
        self.assertLess(finish.index('keepOlder(j);'), finish.index('GpuPrepareService.run('))

    def test_cross_process_game_priority(self):
        src = launcher_src.APP / 'main/java/dev/nxnative/android'
        probe = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/GpuCacheLeaseJvmTest.java'
        with tempfile.TemporaryDirectory() as d, ExitStack() as processes:
            subprocess.run(['javac', '-d', d, str(src / 'SaveStore.java'), str(src / 'GpuCacheLease.java'), str(probe)], check=True)
            def receive(proc):
                self.assertTrue(select.select([proc.stdout], [], [], 5)[0], 'timed out waiting for lease holder')
                return proc.stdout.readline().strip()

            def start(build):
                proc = processes.enter_context(subprocess.Popen(
                    ['java', '-cp', d, 'dev.nxnative.android.GpuCacheLeaseJvmTest', d, build],
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True))
                processes.callback(proc.kill)
                self.assertEqual(receive(proc), 'ready')
                return proc

            def ask(proc, command):
                proc.stdin.write(command + '\n')
                proc.stdin.flush()
                return receive(proc)

            worker, player, next_worker, other = [start(k) for k in ('a', 'a', 'a', 'b')]
            self.assertEqual(ask(worker, 'compile'), 'acquired')
            self.assertEqual(ask(player, 'play'), 'waiting')
            self.assertEqual(ask(worker, 'priority'), 'play')
            self.assertEqual(ask(next_worker, 'compile'), 'waiting')
            self.assertEqual(ask(other, 'compile'), 'acquired', 'a separate build must remain independent')
            packaged_worker, packaged_player = start(''), start('')
            self.assertEqual(ask(packaged_worker, 'compile'), 'acquired')
            self.assertEqual(ask(packaged_player, 'play'), 'waiting')
            packaged_worker.kill()
            packaged_worker.wait(timeout=5)
            self.assertEqual(ask(packaged_player, 'play'), 'acquired')
            worker.kill()
            worker.wait(timeout=5)
            self.assertEqual(ask(next_worker, 'compile'), 'waiting', 'compiler jumped ahead of the waiting game')
            self.assertEqual(ask(player, 'play'), 'acquired')
            self.assertEqual(ask(next_worker, 'compile'), 'waiting')
            player.kill()
            player.wait(timeout=5)
            self.assertEqual(ask(next_worker, 'priority'), 'none', 'game death left a stale reservation')
            self.assertEqual(ask(next_worker, 'compile'), 'acquired', 'import did not regain the cache')
            waiting = start('a')
            self.assertEqual(ask(waiting, 'play'), 'waiting')
            waiting.kill()
            waiting.wait(timeout=5)
            self.assertEqual(ask(next_worker, 'priority'), 'none', 'abandoning Play must clear the preemption request')


if __name__ == '__main__':
    unittest.main()
