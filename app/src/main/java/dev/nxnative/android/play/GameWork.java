package dev.nxnative.android.play;

import java.util.concurrent.Callable;
import java.util.concurrent.Executor;
import java.util.concurrent.Executors;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;

/** The game process owns one host, save and GPU lease, even when Android replaces its screen.
 * Finish the old screen's file work and cleanup before the new one's. Only the live screen
 * can consume the result, register views or start the game. */
public final class GameWork {
    private static final Executor files = Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "nx-game-files");
        t.setDaemon(true);
        return t;
    });
    private final Executor ui;
    private final BooleanSupplier active;
    private final Consumer<String> fail;

    public GameWork(Executor ui, BooleanSupplier active, Consumer<String> fail) {
        this.ui = ui;
        this.active = active;
        this.fail = fail;
    }

    public static void execute(Runnable action) { files.execute(action); }

    public <T> void load(Callable<T> read, Consumer<T> ready) {
        execute(() -> {
            try {
                T result = read.call();
                ui.execute(() -> { if (active.getAsBoolean()) ready.accept(result); });
            } catch (Exception e) {
                ui.execute(() -> { if (active.getAsBoolean()) fail.accept(String.valueOf(e.getMessage())); });
            }
        });
    }
}
