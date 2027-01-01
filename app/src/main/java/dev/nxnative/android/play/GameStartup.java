package dev.nxnative.android.play;

import java.util.concurrent.Callable;

/** The UI thread owns the startup steps. A provider read can finish while the screen is away. */
public final class GameStartup {
    private final GameWork work;
    private boolean pending, loading, cacheReady, prepared, resumed, stopped;

    public GameStartup(GameWork work) { this.work = work; }

    public boolean resumed() { return resumed; }
    public boolean stopped() { return stopped; }
    public boolean loading() { return loading; }
    public boolean cacheReady() { return cacheReady; }
    public boolean prepared() { return prepared; }

    public boolean resume() {
        resumed = true;
        boolean retry = pending;
        pending = false;
        return retry;
    }

    public void pause() { resumed = false; }
    public void stop() { stopped = true; }

    public void beforeStartStop(boolean changing, java.util.function.BooleanSupplier helper) {
        if (!changing && !helper.getAsBoolean()) stop();
    }

    public boolean shouldPause(boolean paused, java.util.function.BooleanSupplier enabled, android.content.Intent intent) {
        return stopped && !paused && enabled.getAsBoolean() && !intent.getBooleanExtra("no_pause", false);
    }

    public void returned() { stopped = false; }

    /** Shader work may run in the background. Taking the save and entering the host must wait. */
    public boolean defer(boolean layerReady) {
        if (!layerReady || resumed) return false;
        pending = true;
        return true;
    }

    public void open(Callable<Boolean> task, Runnable waitForCache, Runnable next) {
        loading = true;
        work.load(task, taken -> {
            loading = false;
            if (!taken) { waitForCache.run(); return; }
            cacheReady = true;
            next.run();
        });
    }

    public void prepare(Callable<Void> task, Runnable next) {
        loading = true;
        work.load(task, unused -> {
            loading = false;
            prepared = true;
            next.run();
        });
    }
}
