package android.app;

import android.content.*;
import android.os.Bundle;
import android.view.*;
import java.util.concurrent.*;

public class Activity extends Context {
    public boolean finished, destroyed;
    public Intent started;
    private Intent intent = new Intent();
    public Intent getIntent() { return intent; }
    public void setIntent(Intent i) { intent = i; }
    public int request;
    public android.net.Uri referrer;
    public android.net.Uri getReferrer() { return referrer; }
    public Display display = displays.top;
    public int launchDisplay = -1, flagsAtFinish;
    public View content;
    public final ViewGroup page = new ViewGroup(this);
    private final Window window = new Window(this);
    public Display getDisplay() { return display; }
    public Window getWindow() { return window; }
    public int getTaskId() { return 1; }
    public void finishAndRemoveTask() { flagsAtFinish = window.flags; finish(); }
    public void startActivity(Intent i, Bundle options) { started = i; launchDisplay = options.getInt("display"); }
    public void setContentView(View v) { content = v; }
    public void addContentView(View v, ViewGroup.LayoutParams p) { page.addView(v); }
    public View findViewById(int id) { return page; }
    protected void onCreate(Bundle state) {}
    protected void onStart() {}
    protected void onStop() {}
    protected void onResume() {}
    protected void onPause() {}
    protected void onDestroy() { destroyed = true; }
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
