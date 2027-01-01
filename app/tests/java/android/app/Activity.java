package android.app;

import android.content.*;
import java.util.concurrent.*;

public class Activity extends Context {
    public boolean finished, destroyed;
    public Intent started;
    private Intent intent = new Intent();
    public Intent getIntent() { return intent; }
    public void setIntent(Intent i) { intent = i; }
    public int request;
    public boolean isFinishing() { return finished; }
    public boolean isDestroyed() { return destroyed; }
    public void finish() { finished = true; }
    public void startActivity(Intent i) { started = i; }
    public void startActivityForResult(Intent i, int code) { started = i; request = code; }
    private final BlockingQueue<Runnable> ui = new LinkedBlockingQueue<>();
    public void runOnUiThread(Runnable r) { ui.add(r); }
    public void complete() throws InterruptedException {
        Runnable done = ui.poll(5, TimeUnit.SECONDS);
        if (done == null) throw new AssertionError("no UI callback");
        done.run();
    }
}
