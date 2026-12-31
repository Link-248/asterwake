package dev.nxnative.android;

import dev.nxnative.android.library.GameHost;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.net.Credentials;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.os.RemoteException;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;

import java.io.File;
import java.io.FileDescriptor;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** One start by foreground :pack, one owner, one native process. */
public final class OodleService extends Service {
    private static final int HELLO = 1, RUN = 2, READY = 3, RETIRING = 4;
    private static Messenger owner;   // claimed once per process, including across Service instances
    private final IBinder.DeathRecipient ownerDied = this::stopSelf;
    private boolean started;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Messenger endpoint = new Messenger(new Handler(Looper.getMainLooper(), msg -> {
        if (!started && msg.what == RUN && msg.sendingUid == Process.myUid() && owner.equals(msg.replyTo)) {
            started = true;
            Bundle request = msg.getData();   // Handler recycles the Message after this callback
            Messenger reply = msg.replyTo;
            new Thread(() -> serve(request, reply), "nxoodle-accept").start();
        }
        return true;
    }));

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        Messenger client = intent.getParcelableExtra("owner");
        if (owner != null) {
            if (owner.equals(client)) return START_NOT_STICKY;   // retry and explicit start for the same owner
            // Queue the death-observable Binder in the new owner's process before Android
            // acknowledges this start. This process can exit immediately after the return.
            try { replyTo(client, RETIRING); } catch (RemoteException ignored) { }
            stopSelf();
            return START_NOT_STICKY;
        }
        owner = client;
        handler.post(() -> {
            try {
                owner.getBinder().linkToDeath(ownerDied, 0);
                replyTo(client, HELLO);
            } catch (RemoteException e) { stopSelf(); }
        });
        return START_NOT_STICKY;
    }

    private void replyTo(Messenger client, int what) throws RemoteException {
        Message msg = Message.obtain(null, what);
        msg.replyTo = endpoint;
        msg.arg1 = Process.myPid();
        client.send(msg);
    }

    @Override public void onDestroy() {
        super.onDestroy();
        Process.killProcess(Process.myPid());
    }

    private static native int serveNative();

    private static void serve(Bundle r, Messenger reply) {
        ParcelFileDescriptor log = r.getParcelable("log");
        try {
            try (ParcelFileDescriptor diagnostics = log) {
                Os.dup2(diagnostics.getFileDescriptor(), 2);
            }
            try (LocalServerSocket listener = new LocalServerSocket(r.getString("socket"))) {
                reply.send(Message.obtain(null, READY));   // Python can connect immediately
                for (;;) {
                    try (LocalSocket peer = listener.accept()) {
                        Credentials cred = peer.getPeerCredentials();
                        if (cred.getUid() != Process.myUid() || cred.getPid() != r.getInt("client")) continue;
                        Os.dup2(peer.getFileDescriptor(), 0);
                        Os.dup2(peer.getFileDescriptor(), 1);
                        break;
                    }
                }
            }
            String dir = r.getString("directory"), title = r.getString("title"), modules = r.getString("modules");
            // A native decode needs only the stream. The module list belongs to the game decoder.
            if (modules.isEmpty()) {
                String lib = r.getString("library");
                String stats = r.getString("stats");
                if (stats != null && !stats.isEmpty()) Os.setenv("DM_OODLE_STATS", stats, true);
                if (lib.equals("libunoodle.so")) System.loadLibrary("unoodle");
                else System.load(lib);
                if (serveNative() != 0) throw new IOException("native archive decoder stopped");
                Process.killProcess(Process.myPid());
                return;
            }
            Os.setenv("DM_OODLE_SERVE", "1", true);
            Os.setenv("DM_OODLE_MODULES", dir, true);
            if (r.getString("dmLog") != null) Os.setenv("DM_LOG", r.getString("dmLog"), true);
            GameHost.load(title);
            GameHost.configure(title, modules, r.getString("build"), r.getString("profile") == null ? null : new File(r.getString("profile")));
            if (Native.startDecoder(new String[] {"nxhost", dir}) != 0) throw new IOException("cannot start the host thread");
        } catch (Exception | LinkageError e) {
            String reason = "[RED] archive decoder service: " + e;
            Log.e("nxpack", reason);
            byte[] line = (reason + "\n").getBytes(StandardCharsets.UTF_8);
            try { Os.write(FileDescriptor.err, line, 0, line.length); }
            catch (ErrnoException | InterruptedIOException ignored) { /* also in logcat */ }
            Process.killProcess(Process.myPid());
        }
    }

    /** Puts Android's own account of a decoder's end into the step's log. The record arrives shortly after the process is gone. */
    private static void logEnd(Context c, Handler main, int pid) {
        main.postDelayed(() -> {
            try {
                for (ApplicationExitInfo e : c.getSystemService(ActivityManager.class).getHistoricalProcessExitReasons(c.getPackageName(), pid, 1))
                    PackService.note("archive decoder ended: reason=" + e.getReason() + " status=" + e.getStatus() + " importance=" + e.getImportance()
                            + " rssMiB=" + (e.getRss() >> 10) + " description=" + e.getDescription());
            } catch (RuntimeException e) { Log.w("nxpack", "read the decoder's exit", e); }   // history is optional
        }, 1000);
    }

    /** Owned by one serial split in :pack. Binder messages run on the main looper. */
    static final class Session {
        private final Context context;
        private final Intent intent;
        private final Bundle request = new Bundle();
        private final CountDownLatch ready = new CountDownLatch(1), exited = new CountDownLatch(1);
        private final Messenger reply = new Messenger(new Handler(Looper.getMainLooper(), this::receive));
        // Android stops counting a started service after 30 minutes and may then freeze or kill its process in the middle
        // of a long scan. This binding gives it the priority of :pack. It never starts the service or keeps it alive.
        private final ServiceConnection priority = new ServiceConnection() {
            @Override public void onServiceConnected(ComponentName name, IBinder service) { }
            @Override public void onServiceDisconnected(ComponentName name) { }
        };
        private boolean requested, closed, bound;
        private int pid;   // the process behind remote
        private IBinder remote, retiring;
        private int logFd;
        private String failure, refused;   // refused: what Android said when it last refused a start
        private final Handler again = new Handler(Looper.getMainLooper());

        Session(Context context, String title, File directory, File profile, String socket) {
            this.context = context;
            intent = new Intent(context, OodleService.class).putExtra("owner", reply);
            request.putString("socket", socket);
            request.putInt("client", Process.myPid());
            request.putString("title", title);
            request.putString("directory", directory.getAbsolutePath());
            if (profile != null) request.putString("profile", new File(profile, "game.tsv").getAbsolutePath());
        }

        String open(String modules, String build, int fd) {
            synchronized (this) {
                if (closed || requested) return failure != null ? failure : "decoder session has ended";
                logFd = fd;   // borrowed from Python until open returns
                request.putString("modules", modules);
                if (modules.isEmpty()) {
                    request.putString("library", build);
                    request.putString("stats", Os.getenv("DM_OODLE_STATS"));
                } else request.putString("build", build);
                request.putString("dmLog", Os.getenv("DM_LOG"));
                start();
            }
            try {
                boolean opened = ready.await(30, TimeUnit.SECONDS);
                if (!opened && refused() != null) opened = ready.await(150, TimeUnit.SECONDS);   // start() goes on asking
                if (!opened) stop(refused() != null ? refused() : "decoder service did not open its socket within 30 seconds");
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                stop("interrupted while starting the decoder service");
            }
            synchronized (this) { return failure; }
        }

        private synchronized String refused() { return refused; }

        /** Android and some makers' power managers refuse a process for a while after its last one was killed ("process is bad") */
        private synchronized void start() {
            if (closed) return;
            try {
                if (context.startService(intent) != null) { requested = true; return; }
                refused = "Android refused to start the decoder service";
            } catch (IllegalStateException | SecurityException e) { refused = "cannot start the decoder service: " + e; }
            Log.w("nxpack", refused);
            again.postDelayed(this::start, 3000);
        }

        private synchronized boolean receive(Message msg) {
            if (msg.sendingUid != Process.myUid()) return true;
            if (msg.what == READY) {
                ready.countDown();
                return true;
            }
            IBinder binder = msg.replyTo.getBinder();
            if (msg.what == RETIRING) {
                if (binder.equals(retiring) || remote != null) return true;
                pid = msg.arg1;
                retiring = remote = binder;   // keep the death recipient reachable until the fence opens
                // The previous split was cancelled before its first callback. This
                // process accepts no work. Start ours only after its Binder dies.
                Runnable afterExit = () -> {
                    synchronized (this) {
                        if (!binder.equals(remote)) return;   // fresh HELLO already arrived
                        remote = null;
                        if (!closed) start();
                        else exited.countDown();
                    }
                };
                try { binder.linkToDeath(afterExit::run, 0); }
                catch (RemoteException dead) { afterExit.run(); }
                return true;
            }
            if (msg.what != HELLO || binder.equals(retiring) || remote != null && !remote.equals(retiring)) return true;
            pid = msg.arg1;
            remote = binder;
            try { binder.linkToDeath(this::died, 0); }
            catch (RemoteException dead) { died(); return true; }
            if (closed) return true;
            bound = true;   // also after a refusal: Android wants the unbind either way
            if (!context.bindService(intent, priority, 0)) Log.w("nxpack", "the archive decoder runs without the priority of Prepare");
            try (ParcelFileDescriptor diagnostics = ParcelFileDescriptor.fromFd(logFd)) {
                request.putParcelable("log", diagnostics);
                Message run = Message.obtain(null, RUN);
                run.setData(request);
                run.replyTo = reply;
                msg.replyTo.send(run);
            } catch (IOException | RemoteException e) { stop("cannot hand off to the decoder: " + e); }
            return true;
        }

        private synchronized void died() {
            exited.countDown();
            logEnd(context, again, pid);
            if (ready.getCount() != 0) stop("decoder exited before opening its socket");
        }

        synchronized void stop(String reason) {
            if (closed) return;
            closed = true;
            failure = reason;
            if (bound) context.unbindService(priority);
            if (requested) context.stopService(intent);   // cancels even an undelivered start
            ready.countDown();
        }

        /** False when the process is still there. Its replies are checked before this, so only a new decoder has to care. */
        boolean finish() throws IOException {
            int stuck;
            synchronized (this) {
                stop("split ended");
                if (remote == null) return true;   // any late HELLO is refused; RETIRING fences the next start
                stuck = pid;
            }
            try {
                if (exited.await(10, TimeUnit.SECONDS)) return true;
                Log.w("nxpack", "the archive decoder did not stop by itself");   // hung or frozen: it cannot run its own onDestroy
                Process.killProcess(stuck);
                return exited.await(10, TimeUnit.SECONDS);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                throw new IOException("interrupted waiting for the archive decoder to exit", e);
            }
        }
    }
}
