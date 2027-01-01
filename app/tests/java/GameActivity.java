package dev.nxnative.android;

import java.util.concurrent.Executor;

/** Screen state visible to GameAudio. */
public class GameActivity extends android.app.Activity {
    public boolean paused, resumed;
    public boolean paused() { return paused; }
    public boolean resumedNow() { return resumed; }
    public String readinessDriverName() { return "driver"; }
    public int starts;
    private final android.widget.FrameLayout root = new android.widget.FrameLayout(this);
    public android.widget.FrameLayout rootView() { return root; }
    public android.view.View panelView() { return null; }
    public boolean gamepadConnected() { return false; }
    public void start() { starts++; }
    public String titleId() { return getIntent().getStringExtra("title_id"); }
    public void showStartupWarning(String text) {}
    public boolean stopped;
    public boolean stopped() { return stopped; }
    public Executor getMainExecutor() { return Runnable::run; }
}
