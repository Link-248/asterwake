package dev.nxnative.android;

import android.app.Service;
import android.content.*;
import android.os.*;
import android.os.Process;
import android.system.Os;
import java.io.*;
import java.util.concurrent.*;

/** Drive the decoder service up to its first file descriptor operation. */
public class OodleServiceTest extends Context {
    static final BlockingQueue<Runnable> callbacks = new LinkedBlockingQueue<>();
    final BlockingQueue<Intent> starts = new LinkedBlockingQueue<>();
    int binds, stops, refusals;
    Messenger helper;
    OodleServiceTest() {
        Messenger.sent = m -> {
            if (m.what == 1 || m.what == 4) helper = m.replyTo; // HELLO or RETIRING
        };
    }
    public ComponentName startService(Intent i) {
        if (refusals-- > 0) return null;
        starts.add(i);
        return new ComponentName(this, OodleService.class);
    }
    public boolean stopService(Intent i) { stops++; return true; }
    public boolean bindService(Intent i, ServiceConnection c, int flags) {
        assert flags == 0;
        binds++;
        return true;
    }
    public void unbindService(ServiceConnection c) { binds--; }

    static OodleService process() throws Exception {
        // A new Android process has no owner, even if the previous one died before HELLO.
        var owner = OodleService.class.getDeclaredField("owner");
        owner.setAccessible(true);
        owner.set(null, null);
        return new OodleService();
    }

    OodleService.Session session() { return new OodleService.Session(this, "title", new File("."), null, "test"); }
    FutureTask<String> open(OodleService.Session s) {
        FutureTask<String> task = new FutureTask<>(() -> s.open("main", "", 1));
        Thread t = new Thread(task);
        t.setDaemon(true);
        t.start();
        return task;
    }
    static void drain() {
        for (Runnable r; (r = callbacks.poll()) != null;) r.run();
    }
    static <T> T next(BlockingQueue<T> q) throws Exception {
        T event = q.poll(2, TimeUnit.SECONDS);
        if (event == null) throw new AssertionError("missing service event");
        return event;
    }
    static Messenger.Endpoint endpoint(Messenger m) { return (Messenger.Endpoint) m.getBinder(); }

    void refused() throws Exception {
        OodleService service = process();
        refusals = 2;
        var s = session();
        open(s);
        next(Handler.delayed).run();
        next(Handler.delayed).run();
        service.onStartCommand(next(starts), 0, 1);
        drain();
        next(Os.decoders);
        endpoint(helper).die();
        assert s.finish() && stops == 1;
        Handler.delayed.clear(); // exit history
        refusals = 1;
        s = session();
        var opening = open(s);
        Runnable retry = next(Handler.delayed);
        s.stop("pause");
        retry.run();
        assert opening.get(2, TimeUnit.SECONDS).equals("pause") && s.finish() && starts.isEmpty();
    }

    void lifecycle(boolean retryFirst) throws Exception {
        OodleService old = process();
        var a = session();
        open(a);
        assert old.onStartCommand(next(starts), 0, 1) == Service.START_NOT_STICKY;
        a.stop("pause before HELLO");
        assert a.finish() && stops == 1;
        next(callbacks); // HELLO was never handled
        var b = session();
        var opening = open(b);
        Intent request = next(starts);
        assert old.onStartCommand(request, 0, 2) == Service.START_NOT_STICKY;
        // Only the message queued in the client survives the old process.
        Messenger retired = helper;
        endpoint(retired).die();
        drain();
        assert old.stopped && Os.decoders.isEmpty();
        assert starts.remove() == request && starts.isEmpty();
        OodleService fresh = process();
        Messenger owner = (Messenger) request.getParcelableExtra("owner");
        Intent retry = new Intent(this, OodleService.class).putExtra("owner", new Messenger(owner.getBinder()));
        assert fresh.onStartCommand(retryFirst ? retry : request, retryFirst ? 2 : 0, 3) == Service.START_NOT_STICKY;
        if (!retryFirst) drain();
        assert fresh.onStartCommand(retryFirst ? request : retry, retryFirst ? 0 : 2, 4) == Service.START_NOT_STICKY;
        drain();
        next(Os.decoders);
        assert !fresh.stopped;
        Messenger current = helper;
        for (int what : new int[]{4, 1, 3}) {
            Message message = Message.obtain(null, what);
            message.replyTo = what == 4 ? retired : current;
            owner.send(message);
        }
        drain();
        assert opening.get(2, TimeUnit.SECONDS) == null && starts.isEmpty() && binds == 1;
        if (retryFirst) endpoint(current).die();
        else Process.kill = pid -> { assert pid == Process.myPid(); endpoint(current).die(); };
        assert b.finish() && !current.getBinder().isBinderAlive() && binds == 0 && starts.isEmpty();

        OodleService orphan = process();
        open(session());
        Intent lost = next(starts);
        orphan.onStartCommand(lost, 0, 4);
        endpoint((Messenger) lost.getParcelableExtra("owner")).die();
        drain();
        assert orphan.stopped && Os.decoders.isEmpty() && starts.isEmpty();
    }

    public static void main(String[] args) throws Exception {
        Looper.main = callbacks::add;
        // A worker launched by a simulated Android process must not keep the desktop JVM alive.
        FutureTask<Void> main = new FutureTask<>(() -> {
            new OodleServiceTest().refused();
            new OodleServiceTest().lifecycle(true);
            new OodleServiceTest().lifecycle(false);
            return null;
        });
        Thread t = new Thread(main);
        t.setDaemon(true);
        t.start();
        main.get(20, TimeUnit.SECONDS);
    }
}
