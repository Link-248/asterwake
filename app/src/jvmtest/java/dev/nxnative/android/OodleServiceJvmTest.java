package dev.nxnative.android;

import java.io.*;
import java.util.*;
import java.util.concurrent.*;

// test_android_oodle_service inserts the production lifecycle below. Only the Android
// callbacks and the native payload are simulated. The test controls their delivery order.
public class OodleServiceJvmTest {
    static class Looper { static Looper getMainLooper() { return new Looper(); } }
    static final Queue<Runnable> pending = new ConcurrentLinkedQueue<>();
    static class Handler {
        interface Callback { boolean handle(Message m); }
        Callback callback;
        Handler(Looper l) {}
        Handler(Looper l, Callback c) { callback = c; }
        // Process-local posts vanish on exit. A Messenger delivery already queued in :pack survives.
        void postDelayed(Runnable r, long ms) { new Thread(r).start(); }
        void post(Runnable r) { pending.add(() -> { if (!Process.helperDead) r.run(); }); }
    }
    static class IBinder {
        interface DeathRecipient { void binderDied(); }
        DeathRecipient death;
        boolean dead;
        void linkToDeath(DeathRecipient d, int flags) throws RemoteException {
            if (dead) throw new RemoteException();
            death = d;
        }
        void die() { dead = true; if (death != null) death.binderDied(); }
    }
    static class Messenger {
        final Handler handler;
        final IBinder binder;
        Messenger(Handler h) { handler = h; binder = new IBinder(); }
        Messenger(Messenger other) { handler = other.handler; binder = other.binder; }
        @Override public boolean equals(Object other) { return other instanceof Messenger && ((Messenger) other).binder == binder; }
        @Override public int hashCode() { return binder.hashCode(); }
        IBinder getBinder() { return binder; }
        void send(Message m) throws RemoteException { pending.add(() -> handler.callback.handle(m)); }
    }
    static class ComponentName {}
    interface ServiceConnection { void onServiceConnected(ComponentName n, IBinder b); void onServiceDisconnected(ComponentName n); }
    static class Log { static void w(String tag, String text) {} }
    static class RemoteException extends Exception {}
    static class Intent {
        Messenger owner;
        Intent(Context c, Class<?> type) {}
        Intent putExtra(String key, Messenger m) { owner = m; return this; }
        Messenger getParcelableExtra(String key) { return owner; }
    }
    static class Context {
        final BlockingQueue<Intent> starts = new LinkedBlockingQueue<>();
        int stops, refusals;
        Object startService(Intent intent) {
            if (refusals-- > 0) throw new SecurityException("process is bad");
            starts.add(intent);
            return this;
        }
        int binds;
        void stopService(Intent intent) { check(binds == 0); stops++; }
        boolean bindService(Intent intent, ServiceConnection c, int flags) { check(flags == 0); binds++; return true; }
        void unbindService(ServiceConnection c) { binds--; }
    }
    static class Service extends Context {
        static final int START_NOT_STICKY = 2;
        boolean stopped;
        void stopSelf() { stopped = true; }
        public IBinder onBind(Intent i) { return null; }
        public int onStartCommand(Intent i, int f, int id) { return 0; }
        public void onDestroy() {}
    }
    static class Os { static String getenv(String k) { return null; } }
    static class Process {
        static boolean helperDead;
        static int myUid() { return 0; }
        static int myPid() { return 1; }
        static Runnable onKill = () -> {};
        static void killProcess(int pid) { check(pid == myPid()); onKill.run(); }
    }
    static class Message {
        int what, arg1, sendingUid;
        Messenger replyTo;
        Bundle data;
        static Message obtain(Object h, int w) { Message m = new Message(); m.what = w; return m; }
        Bundle getData() { return data; }
        void setData(Bundle b) { data = b; }
    }
    static class Bundle {
        void putString(String k, String v) {}
        void putInt(String k, int v) {}
        void putParcelable(String k, Object v) {}
    }
    static class ParcelFileDescriptor implements AutoCloseable {
        static ParcelFileDescriptor fromFd(int fd) throws IOException { return new ParcelFileDescriptor(); }
        public void close() {}
    }

    // INSERT OodleService

    static void drain() { for (Runnable r; (r = pending.poll()) != null;) r.run(); }
    static void check(boolean b) { if (!b) throw new AssertionError(); }
    static OodleService.Session session(Context c) { return new OodleService.Session(c, "title", new File("."), null, "nxoodle.test"); }
    static Intent start(Context c, OodleService.Session s) throws Exception {
        Thread t = new Thread(() -> s.open("main", "", 1));
        t.setDaemon(true);
        t.start();
        return Objects.requireNonNull(c.starts.poll(2, TimeUnit.SECONDS));
    }
    public static void main(String[] args) throws Exception {
        refusedStart();
        lifecycle(true);
        lifecycle(false);
    }
    /** Android refuses the process twice after it killed the last one; the same request then goes through */
    static void refusedStart() throws Exception {
        OodleService.owner = null;
        Context pack = new Context();
        pack.refusals = 2;
        OodleService.Session s = session(pack);
        OodleService helper = new OodleService();
        helper.onStartCommand(start(pack, s), 0, 1);
        drain();
        check(helper.started && s.failure == null && pack.refusals < 0);
        helper.endpoint.getBinder().die();
        check(s.finish() && pack.stops == 1);
        pack.refusals = Integer.MAX_VALUE;   // refused for good, and the player pauses
        OodleService.Session stopped = session(pack);
        Thread open = new Thread(() -> stopped.open("main", "", 1));
        open.start();
        while (stopped.refused() == null) Thread.sleep(1);
        stopped.stop("pause");
        open.join(2000);
        check(!open.isAlive() && stopped.finish());
    }
    static void lifecycle(boolean retryFirst) throws Exception {
        OodleService.owner = null;
        Context pack = new Context();
        OodleService old = new OodleService();
        OodleService.Session a = session(pack);
        Intent first = start(pack, a);
        check(old.onStartCommand(first, 0, 1) == Service.START_NOT_STICKY);
        a.stop("pause before HELLO");
        a.finish();
        check(pack.stops == 1);
        OodleService.Session b = session(pack);
        Intent next = start(pack, b);
        check(old.onStartCommand(next, 0, 2) == Service.START_NOT_STICKY);
        Process.helperDead = true;   // its queued reply survives even if Android retries its start
        old.endpoint.getBinder().die();
        drain();
        check(!old.started && old.stopped);
        check(pack.starts.remove() == next && pack.starts.isEmpty());
        Process.helperDead = false;
        OodleService.owner = null;   // Android created a new OS process
        OodleService fresh = new OodleService();
        // Redelivery of the unacknowledged start races the owner's death-recipient start.
        Intent retry = new Intent(pack, OodleService.class).putExtra("owner", new Messenger(next.owner));
        check(fresh.onStartCommand(retryFirst ? retry : next, retryFirst ? 2 : 0, 3) == Service.START_NOT_STICKY);
        if (!retryFirst) drain();
        check(fresh.onStartCommand(retryFirst ? next : retry, retryFirst ? 0 : 2, 4) == Service.START_NOT_STICKY);
        drain();
        check(fresh.started && !fresh.stopped);
        old.replyTo(next.owner, OodleService.RETIRING);   // a duplicate already queued in :pack
        fresh.replyTo(next.owner, OodleService.HELLO);
        drain();
        check(pack.starts.isEmpty());
        next.owner.send(Message.obtain(null, OodleService.READY));
        drain();
        check(pack.binds == 1);   // the running decoder has the priority of :pack
        if (retryFirst) fresh.endpoint.binder.die();   // host exits while :pack is alive
        else Process.onKill = () -> { if (!fresh.endpoint.binder.dead) fresh.endpoint.binder.die(); };   // hung host: only the kill ends it
        drain();
        check(b.finish() && fresh.endpoint.binder.dead && pack.binds == 0);
        check(pack.starts.isEmpty());

        OodleService.owner = null;
        OodleService orphan = new OodleService();
        Intent lost = start(pack, session(pack));
        orphan.onStartCommand(lost, 0, 4);
        lost.owner.binder.die();   // :pack died before the first callback
        drain();
        check(orphan.stopped && !orphan.started && pack.starts.isEmpty());
    }
}
