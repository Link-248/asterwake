package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.base.App;
import dev.nxnative.android.base.ExitNotice;
import dev.nxnative.android.base.Logs;
import dev.nxnative.android.base.RunGuard;
import dev.nxnative.android.updates.ExitWatch;

import dev.nxnative.android.library.Game;
import android.os.Bundle;
import android.app.Activity;
import android.app.ActivityManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.net.Uri;
import android.util.Log;

/**
 * The game's task and Home's (platform/android/README.md, "The game's task"; docs/reference/threads.md, "Two game instances").
 * <p>
 * The game's screen (GameActivity, process :game) has a task affinity of its own (<application ID>.game, singleTask): whoever starts it (Home's Play, a
 * frontend through FrontendLaunch, this class) it is always the one root of its own task, never stacked on Home's task. So the launcher's icon, which brings
 * Home's task forward, no longer closes the game's screen; it only sends the game to the background (suspended, as any trip there). Here the last game started
 * is remembered, and a plain launcher start while the run's exit record (ExitWatch, last-exit.txt) says that very game runs, in a :game process that is alive,
 * brings its screen (its task) forward again: the game shows its Paused screen as after any return. Only the launcher's own intent does this (MAIN + LAUNCHER,
 * no extras): a shortcut, a frontend or an adb start that names what it wants is left alone.
 * <p>
 * While the game's screen shows, Home's task is left out of Recents ({@link #homeInRecents}), so Recents has one Banana Native card for the game, not two; Home
 * puts its card back each time it shows. The game's task leaves Recents when its screen finishes (autoRemoveFromRecents; GameActivity ends its process then).
 */
public final class GameReturn {
    private static final String TAG = "nxnative", PREFS = "game_return";
    private static final String[] KEYS = {"title_id", "name", "game", "pack"};

    private GameReturn() {}

    /**
     * The game's start for an app or a shortcut that asked for it (FrontendLaunch): Stop goes back there, unless the command says return_to_frontend=false. The app's
     * own package stands for a shortcut, which Android starts in this app's name; "" for a caller Android does not name
     */
    public static Intent fromFrontend(Activity screen, Game g) {
        Intent play = new Intent(screen, GameActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                .putExtra("title_id", g.titleId).putExtra("name", g.name).putExtra("game", g.gameDir).putExtra("pack", g.packDir);
        Bundle extras = screen.getIntent().getExtras();
        // Frontends send either a string or a boolean. A typed getter warns on the other form.
        @SuppressWarnings("deprecation")
        Object request = extras == null ? null : extras.get("return_to_frontend");
        if ("false".equals(request) || Boolean.FALSE.equals(request)) return play;
        Uri from = screen.getReferrer();
        return play.putExtra(ProgramLaunch.STARTER, from == null || from.getHost() == null ? "" : from.getHost());
    }

    public static void inherit(Intent screen, Intent run) {
        screen.putExtra(ProgramLaunch.STARTER, run.getStringExtra(ProgramLaunch.STARTER));
    }

    public static Intent afterGame(Activity screen, boolean stopping) {
        Intent wait = new Intent(screen, ProgramLaunch.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION)
                .putExtra(ProgramLaunch.END, true).putExtra(Programs.OLD_PID, android.os.Process.myPid());
        // Only Stop goes back to the starter. Back on a failed start still leads to Home.
        return stopping ? wait.putExtra(ProgramLaunch.STARTER, screen.getIntent().getStringExtra(ProgramLaunch.STARTER)) : wait;
    }

    /**
     * Brings the app that started the game forward as its icon does, the device's home screen for a shortcut or a frontend that is the home screen. By name, as the
     * task below the game's is not always the starter's (GameActivity.backToHome). Null: nothing to open (adb, an app without an icon), the task below shows
     */
    static Intent starter(Context c, String from) {
        if (from.isEmpty()) return null;
        PackageManager pm = c.getPackageManager();
        Intent home = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        ResolveInfo screen = pm.resolveActivity(home, PackageManager.MATCH_DEFAULT_ONLY);
        if (from.equals(c.getPackageName()) || screen != null && from.equals(screen.activityInfo.packageName)) return home;
        return pm.getLaunchIntentForPackage(from);
    }

    /** A game's screen is being started with these extras (Home's Play, a frontend): kept for {@link #back} */
    public static void remember(Context c, String titleId, String name, String game, String pack) {
        if (titleId == null || game == null || pack == null) return;
        c.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                .putString("title_id", titleId).putString("name", name == null ? "" : name).putString("game", game).putString("pack", pack).apply();
    }

    /** True when launch is the launcher's plain start and the game started last runs: its screen was started again, and Home has nothing more to do with this intent */
    public static boolean back(Activity home, Intent launch) {
        if (launch == null || !Intent.ACTION_MAIN.equals(launch.getAction()) || !launch.hasCategory(Intent.CATEGORY_LAUNCHER)) return false;
        if (launch.getExtras() != null && !launch.getExtras().isEmpty()) return false;
        SharedPreferences p = home.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        int pid = ExitNotice.runningPid(ExitWatch.read(home), p.getString("title_id", null));   // the run's own record names the game and its process
        if (pid <= 0 || !ExitWatch.alive(home, pid)) return false;
        Intent i = new Intent(home, GameActivity.class);
        for (String k : KEYS) {
            String v = p.getString(k, null);
            if (v == null) return false;
            i.putExtra(k, v);
        }
        try {
            home.startActivity(i);
            Logs.i(TAG, "opened from the launcher while " + p.getString("name", "a game") + " runs: back to the game");
            return true;
        } catch (RuntimeException e) {
            Log.w(TAG, "could not go back to the running game: " + e);
            return false;
        }
    }

    /** Another game was started while the wait after the last one (ProgramLaunch) still shows: its own screen, or a wait of its own */
    static boolean gameNext(ProgramLaunch wait) {
        int pid = wait.getIntent().getIntExtra(Programs.OLD_PID, 0);
        if (pid > 0 && ExitWatch.alive(wait, pid)) return false;   // that game's process does not end: a game screen may be its own
        ActivityManager am = wait.getSystemService(ActivityManager.class);
        try {
            for (ActivityManager.AppTask t : am.getAppTasks()) {
                ActivityManager.RecentTaskInfo info = t.getTaskInfo();
                if (info == null || info.topActivity == null) continue;   // null: nothing runs in it
                if (RunGuard.nextGame(info.topActivity.getClassName(), info.taskId == wait.getTaskId())) return true;
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "the app's tasks: " + e);   // unknown: Home shows, as before
        }
        return false;
    }

    /**
     * Home's task in Recents (shown) or out of it: GameActivity.onResume leaves it out, MainActivity.onResume and a game screen that ends put it back. Home's task is
     * the app's task whose root is MainActivity (getAppTasks lists the app's tasks for either process); the game's own task is never touched. Best effort: a task
     * that went meanwhile, or a system that refuses, only leaves two cards, as before
     */
    public static void homeInRecents(Context c, boolean shown) {
        ActivityManager am = c.getSystemService(ActivityManager.class);
        if (am == null) return;
        ComponentName home = new ComponentName(c, App.HOME);
        try {
            for (ActivityManager.AppTask t : am.getAppTasks()) {
                ActivityManager.RecentTaskInfo info = t.getTaskInfo();
                if (info == null) continue;
                ComponentName root = info.baseActivity != null ? info.baseActivity : info.baseIntent != null ? info.baseIntent.getComponent() : null;
                if (home.equals(root)) t.setExcludeFromRecents(!shown);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "Home's card in Recents: " + e);
        }
    }
}
