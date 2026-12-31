package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.RunGuard;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.DumpLayout;

import android.content.Intent;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

/**
 * An application of several programs: a collection and the games its menu starts, a Switch game and its Switch 2 Edition. The host starts once per process, so
 * when a game starts another program (nn::oe::ExecuteProgram), restarts itself, or a program that another one started ends, {@link #ask} hands over: ProgramLaunch,
 * in the launcher's process, waits for this game process to end and starts the other program in a new one. Each program has its own title ID, code, shaders and
 * pack (DumpLayout.programId, pack_android.py --program); the save and the game's settings are the application's.
 */
public final class Programs {
    private Programs() {}

    /** ProgramLaunch's intent, and the new game screen's: what the host gets back in its environment (hle_oe.c, hle_account.c) */
    public static final String PROGRAM = "program", OLD_PID = "program_old_pid", PARAM = "program_param", PREVIOUS = "program_previous", USERS = "program_users", STARTED = "program_started";   // STARTED: another program started it, also after it restarted itself
    private static final int HAND_OVER_S = 5;
    static final String MISSING = "program_missing";   // a request for a program the file lacks has started the game again (kept from program to program: putExtras)

    private static volatile GameActivity screen;

    public static void screen(GameActivity a) { screen = a; }

    public static void gone(GameActivity a) { if (screen == a) screen = null; }

    /**
     * Called by nxlaunch.c on a thread of its own while the game's thread waits: asked is a program's index, RunGuard.RESTART or RunGuard.ENDED. True once the
     * other program is on its way, and this process then ends as at Stop; false: nothing starts, and the host ends unless the game had ended itself
     */
    static boolean ask(int asked, byte[] param, String users) {
        GameActivity a = screen;
        if (a == null) { Native.note("[RED] programs: the game's screen is closed: program " + asked + " does not start"); return false; }
        Intent now = a.getIntent();
        int running = Profile.program(a.titleId());
        int next = RunGuard.nextProgram(asked, running, now.getBooleanExtra(STARTED, false));
        if (next < 0) return false;
        File game = new File(String.valueOf(now.getStringExtra("game")));
        String id = null;
        try {
            id = next == running ? a.titleId() : next == 0 ? Pack.titleIdOf(game) : DumpLayout.programId(game, next);
        } catch (IOException e) {   // the file could not be read: that says nothing about what it holds
            Native.note("[RED] programs: program " + next + ": " + e.getMessage());
            return false;
        }
        // on the console the game ends with this call and never runs on: without the program it asks for, the game starts again, as from the home menu
        boolean missing = id == null || Profile.program(id) != next;
        if (missing) {
            Native.note("[RED] programs: " + game.getName() + " does not hold program " + next + ", which the game asks for: it starts again. Add the game again from a file that has it");
            Native.lifecycle(7);   // a save the game is in the middle of finishes first, as at Stop
            if (next == 0 || !RunGuard.startsAgain(now.getBooleanExtra(MISSING, false))) return false;
            a.runOnUiThread(() -> Toast.makeText(a, Tx.s(R.string.game_program_missing), Toast.LENGTH_LONG).show());
            next = 0;
            try { id = Pack.titleIdOf(game); } catch (IOException e) { return false; }
        }
        Intent to = new Intent(a, ProgramLaunch.class).putExtras(now).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                .putExtra("title_id", id).putExtra(PROGRAM, next).putExtra(OLD_PID, android.os.Process.myPid())
                .putExtra(PARAM, hex(param)).putExtra(PREVIOUS, running).putExtra(USERS, users)
                .putExtra(STARTED, !missing && (next != running || now.getBooleanExtra(STARTED, false)));
        if (missing) {
            to.putExtra(MISSING, true);
            for (String e : new String[] {PARAM, PREVIOUS, USERS}) to.removeExtra(e);
        }
        FutureTask<Boolean> over = new FutureTask<>(() -> a.handOver(to));
        a.runOnUiThread(over);
        boolean taken;
        try {
            taken = over.get(HAND_OVER_S, TimeUnit.SECONDS);
        } catch (TimeoutException e) {
            taken = !over.cancel(false);   // not cancelled: it ran after all
        } catch (InterruptedException | ExecutionException e) {
            taken = false;
        }
        Native.note(taken ? "programs: program " + running + " hands over to program " + next + " (" + id + ")" : "[RED] programs: program " + next + " could not be started");
        return taken;
    }

    static String hex(byte[] b) {
        StringBuilder s = new StringBuilder(b.length * 2);
        for (byte x : b) s.append(Character.forDigit(x >> 4 & 15, 16)).append(Character.forDigit(x & 15, 16));
        return s.toString();
    }
}
