package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.base.App;
import dev.nxnative.android.base.RunGuard;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.Playable;
import dev.nxnative.android.library.PrepareLine;
import dev.nxnative.android.updates.ExitWatch;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.Intent;
import android.graphics.Color;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.Gravity;
import android.widget.FrameLayout;
import android.widget.ProgressBar;

import java.io.File;

/**
 * After a game (END) and between two programs of a game (Programs.ask): waits until the game's process has ended. Between two programs it then starts the program
 * the game asked for in a new one. A program that cannot start yet (no pack, an update to make) goes to Home, which prepares it. In the launcher's process, which outlives the game's.
 * <p>
 * After a game it goes to Home once the game's process has ended and its memory is free: Home shown while the game still held its 8 to 10 GB made Android close
 * other apps, the Thor's lower-screen home app among them. LowerEnd covers the lower screen for as long.
 */
public class ProgramLaunch extends Activity {
    private static final long POLL_MS = 50, KILL_AFTER_MS = 8000, GIVE_UP_MS = 12000;   // GameActivity.endProcess takes up to about 5.3 s (the lower screen's cover, the pipeline cache)
    private static final long MEMORY_POLL_MS = 200, MEMORY_MS = 2000;
    /** The game may still finish a save, up to 15 s (GameActivity.finishThenEnd), before its process goes */
    public static final String FINISHING = "game_finishing";
    private static final long FINISH_MS = 15000;
    /** The game ended without asking to start another program */
    public static final String END = "game_end";
    /** The package that started the game from outside the app, to go back to after Stop (GameReturn); none: Home */
    static final String STARTER = "starter";
    private final Handler ui = new Handler(Looper.getMainLooper());
    private long since;
    boolean mayKill = true;
    private boolean visible;
    private long goneAt, freeBefore = -1;

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        root.addView(new ProgressBar(this), new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        setContentView(root);
        since = SystemClock.uptimeMillis();
        waitForEnd();
    }

    private void waitForEnd() {
        int pid = getIntent().getIntExtra(Programs.OLD_PID, 0);
        long waited = SystemClock.uptimeMillis() - since - (getIntent().getBooleanExtra(FINISHING, false) ? FINISH_MS : 0);
        if (pid <= 0 || !ExitWatch.alive(this, pid)) {
            if (pid > 0 && !memoryBack()) { ui.postDelayed(this::waitForEnd, MEMORY_POLL_MS); return; }
            ended();
            return;
        }
        if (waited > GIVE_UP_MS) { Log.e("nxnative", "the game's process " + pid + " does not end"); home(); return; }
        if (waited > KILL_AFTER_MS && mayKill) {
            mayKill = false;
            Log.w("nxnative", "the game's process " + pid + " did not end by itself");
            android.os.Process.killProcess(pid);
        }
        ui.postDelayed(this::waitForEnd, POLL_MS);
    }

    private boolean memoryBack() {
        long now = SystemClock.uptimeMillis();
        if (goneAt == 0) goneAt = now;
        ActivityManager.MemoryInfo m = new ActivityManager.MemoryInfo();
        getSystemService(ActivityManager.class).getMemoryInfo(m);
        boolean back = RunGuard.memoryBack(freeBefore, m.availMem, now - goneAt, MEMORY_MS);
        freeBefore = m.availMem;
        return back;
    }

    /** The game's process is gone, and its memory free */
    void ended() {
        if (!getIntent().getBooleanExtra(END, false)) new Thread(this::resolve, "nx-program").start();
        else if (getIntent().getStringExtra(STARTER) != null) toStarter(getIntent().getStringExtra(STARTER));
        else home();
    }

    private void toStarter(String from) {
        LowerEnd.close();
        PrepareLine.carryOn(this);
        Intent to = visible && !GameReturn.gameNext(this) ? GameReturn.starter(this, from) : null;
        try { if (to != null) startActivity(to); }
        catch (RuntimeException e) { Log.w("nxnative", "back to " + from + ": " + e); }   // gone or not allowed: the task below shows
        finish();
    }

    /** The program's pack, checked as a frontend's start is (reads files: off the main thread) */
    private void resolve() {
        String id = getIntent().getStringExtra("title_id");
        File game = game();
        Game card = null;
        for (Game g : Game.load(this)) if (GameList.samePath(g.gameDir, game.getPath())) { card = g; break; }
        int program = getIntent().getIntExtra(Programs.PROGRAM, 0);
        File pack = card != null && card.titleId.equalsIgnoreCase(id) ? new File(card.packDir) : program > 0 ? AppStorage.programPack(this, game, id) : Folders.packFor(this, game, id);
        boolean ready = pack != null && Profile.missing(id, "") == null && Playable.pack(this, game, id, pack) != null;
        String shown = getIntent().getStringExtra("name"), name = card == null ? shown : program == 1 && id.equals(Edition.program1(game)) ? Edition.name(card) : card.name;
        ui.post(() -> {
            if (isFinishing() || isDestroyed()) return;
            if (ready) play(id, name, game, pack);
            else home();
        });
    }

    private File game() { return new File(String.valueOf(getIntent().getStringExtra("game"))); }

    private void play(String id, String name, File game, File pack) {
        Intent to = new Intent(this, GameActivity.class).putExtras(getIntent()).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                .putExtra("title_id", id).putExtra("name", name).putExtra("pack", pack.getPath());
        to.removeExtra(Programs.OLD_PID);
        to.removeExtra(FINISHING);
        LowerEnd.close();
        startActivity(to);
        GameReturn.remember(this, id, name, game.getPath(), pack.getPath());   // the app's icon goes back to this program while it runs
        finish();
    }

    void home() {
        LowerEnd.close();   // before Home starts: the lower screen's task going last could take the keys with it
        boolean end = getIntent().getBooleanExtra(END, false);
        int program = getIntent().getIntExtra(Programs.PROGRAM, 0);
        Intent to = App.home(this).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        if (!end && RunGuard.homeGoesOn(getIntent().getBooleanExtra(Programs.MISSING, false), program)) to.putExtra("frontend_game", game().getPath()).putExtra(Programs.PROGRAM, program);
        // the player went elsewhere meanwhile: Home does not come over it. A game started just now covers this screen before onStop says so
        if (!end || visible && !GameReturn.gameNext(this)) startActivity(to);
        else if (!GameReturn.gameNext(this)) PrepareLine.carryOn(this);
        finish();
    }

    @Override protected void onStart() { super.onStart(); visible = true; }

    @Override protected void onStop() { visible = false; super.onStop(); }

    /** Back, pressed again while the game ends, does not close the wait: Home would not come */
    @Override public void onBackPressed() { }

    @Override protected void onDestroy() {
        ui.removeCallbacksAndMessages(null);
        super.onDestroy();
    }
}
