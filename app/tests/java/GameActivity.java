package dev.nxnative.android;

import java.util.concurrent.Executor;

/** Screen state visible to GameAudio. */
public class GameActivity extends android.app.Activity {
    public int starts;
    public void start() { starts++; }
    public String titleId() { return getIntent().getStringExtra("title_id"); }
    public void showStartupWarning(String text) {}
    public boolean stopped;
    public boolean stopped() { return stopped; }
    public Executor getMainExecutor() { return Runnable::run; }
}
