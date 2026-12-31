package dev.nxnative.android.base;

import java.util.concurrent.CompletableFuture;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.BiConsumer;

/**
 * One game per :game process, and no :game process without its screen (platform/android/README.md, "The game's task"; docs/reference/threads.md, "Two game instances").
 * The decisions GameActivity takes, without Android, for app/src/jvmtest's RunGuardJvmTest.
 * <p>
 * The host starts once per process and cannot be unloaded (Native.load refuses a second title), so a screen created in a process whose host runs another game
 * must show that game and say "stop it first", never load or attach to it as the game it was asked for. And a game screen that goes for good (finished, not
 * recreated for a configuration change) ends its process as Stop does: a host left running without a screen would hold the save's lock, its memory, and the
 * process the next Play lands in.
 */
public final class RunGuard {
    private RunGuard() {}

    /**
     * Finish only after the deliberate exit is recorded. Give the pipeline cache its existing three seconds,
     * leaving the main looper free to close the window. An unfinished snapshot never replaces the last one.
     */
    public static void saveBeforeEnd(CompletableFuture<Void> recorded, Runnable save, Runnable end, BiConsumer<Runnable, Long> later) {
        recorded.thenRun(() -> {
            if (save == null) { end.run(); return; }
            AtomicBoolean ended = new AtomicBoolean();
            Runnable finish = () -> { if (ended.compareAndSet(false, true)) end.run(); };
            later.accept(finish, 3000L);
            new Thread(() -> {
                try { save.run(); }
                finally { finish.run(); }
            }, "end-save").start();
        });
    }

    /** A new game screen asked for want while this process's host runs running (null: no host runs): true when it is another game */
    public static boolean otherRunning(boolean hostRunning, String running, String want) {
        return hostRunning && running != null && !running.equals(want);
    }

    /** A restored screen can still start a game if Android interrupted accelerator setup. */
    public static boolean startsGame(boolean hostRunning, boolean restored, boolean awaitingHelper, boolean preparing) {
        return !hostRunning && (!restored || awaitingHelper || preparing);
    }

    /** GameActivity.onDestroy: whether the screen goes for good, so the game's process ends with it (not for a screen Android recreates) */
    public static boolean endsProcess(boolean finishing, boolean changingConfigurations) {
        return finishing && !changingConfigurations;
    }

    /** What the host asks for instead of a program's index (hle_oe.c PROGRAM_RESTART, PROGRAM_ENDED) */
    static final int RESTART = -1, ENDED = -2;

    /**
     * The program that starts when program {@code running} asks for {@code asked}, or -1 for none. A program that ended itself gives way to program 0 (the menu
     * that a collection's games come from) only when another program started it ({@code started}): the player's own start of it just ends
     */
    public static int nextProgram(int asked, int running, boolean started) {
        if (asked == RESTART) return running;
        if (asked == ENDED) return started && running != 0 ? 0 : -1;
        return asked;
    }

    /**
     * Whether a game that asks for a program its file lacks may start again: once for each start by the player (did: it has), also when one of its programs started another
     * in between. A game that asks each time would restart for ever; it ends then
     */
    public static boolean startsAgain(boolean did) { return !did; }

    /** Whether Home goes on with a start that found no pack: not with the restart after a missing program (did), or Home's own start of the game would begin it all again. A program other than the game itself is only offered to be prepared */
    public static boolean homeGoesOn(boolean did, int program) { return !did || program > 0; }

    /** A task of the app with this screen on top belongs to a game started after the one that ended. own: the task of the wait that asks */
    public static boolean nextGame(String top, boolean own) {
        return !own && (top.equals("dev.nxnative.android.GameActivity") || top.equals("dev.nxnative.android.play.ProgramLaunch"));
    }

    /** Free memory that grows by less than this between two looks (ProgramLaunch.MEMORY_POLL_MS apart) has come back */
    private static final long STILL_FREEING = 32L << 20;

    /**
     * Whether the memory of a game's process that is gone is free again: Android takes about half a second to free 9 GB, and a screen shown meanwhile, or the
     * device's home app, was closed for want of memory (the Thor). before: the free bytes at the last look, or -1 at the first; waited: ms since the process went
     */
    public static boolean memoryBack(long before, long now, long waited, long limit) {
        return waited >= limit || (before >= 0 && now - before < STILL_FREEING);
    }
}
