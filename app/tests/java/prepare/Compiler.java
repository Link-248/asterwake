package dev.nxnative.android.prepare;

import android.app.ActivityManager;
import android.content.*;
import android.os.*;
import dev.nxnative.android.library.Job;
import java.io.File;
import java.util.concurrent.*;

class Compiler extends Context {
    final Job job = Job.of(new File("job/job.json"), "{\"pack\":\"pack\",\"title_id\":\"test\"}");
    final CountDownLatch requested = new CountDownLatch(1), unbound = new CountDownLatch(1), stop = new CountDownLatch(1);
    final ActivityManager manager = new ActivityManager();
    String mode = "connected";
    final BlockingQueue<ServiceConnection> delayed = new LinkedBlockingQueue<>();
    Messenger reply;
    final Messenger.Endpoint binder = new Messenger.Endpoint() {
        public void send(Message m) {
            if (m.what == GpuPrepareService.STOP) stop.countDown();
            else { reply = m.replyTo; requested.countDown(); }
        }
    };

    Compiler() {
        manager.process.processName = getPackageName() + ":gpu_prepare";
        manager.process.pid = 123;
        manager.process.uid = android.os.Process.myUid();
    }

    public <T> T getSystemService(Class<T> type) { return type.cast(manager); }
    public boolean bindService(Intent i, ServiceConnection c, int flags) {
        if (mode.equals("refused")) return false;
        if (mode.equals("delayed")) delayed.add(c);
        else if (mode.equals("null")) c.onNullBinding(null);
        else c.onServiceConnected(null, binder);
        return true;
    }
    public void unbindService(ServiceConnection c) {
        unbound.countDown();
        if (mode.equals("refused")) throw new IllegalArgumentException("never bound");
    }
    void finish(String outcome) throws RemoteException {
        Bundle data = new Bundle();
        data.putString("result", "compiled");
        data.putString("outcome", outcome);
        if (outcome.equals("failed") || outcome.equals("storage")) data.putInt("nativeError", -28);
        Message m = Message.obtain(null, 1);
        m.setData(data);
        reply.send(m);
    }
    static void await(CountDownLatch l) throws Exception {
        if (!l.await(3, TimeUnit.SECONDS)) throw new AssertionError("callback did not arrive");
    }
}
