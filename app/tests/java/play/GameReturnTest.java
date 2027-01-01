package dev.nxnative.android.play;

import android.content.*;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.library.Game;

/** Direct launch, replacement screen and the wait for the game to finish. */
public class GameReturnTest extends ProgramLaunch {
    static final String key = "return_to_frontend";
    boolean showedHome;

    @Override void home() { showedHome = true; finish(); }

    static void check(String alias, Object extra, boolean stop, boolean home, boolean... replacement) {
        GameReturnTest screen = new GameReturnTest();
        String pkg = screen.getPackageName();
        Intent input = new Intent().setComponent(new ComponentName(pkg, pkg + "." + alias));
        if (extra instanceof String s) input.putExtra(key, s);
        if (extra instanceof Boolean b) input.putExtra(key, b.booleanValue());
        if (extra instanceof Integer i) input.putExtra(key, i.intValue());
        screen.setIntent(input);
        Intent play = GameReturn.fromFrontend(screen, new Game("id", "Name", "game", "pack"));
        assert play.target == GameActivity.class && play.getStringExtra("title_id").equals("id");
        if (replacement.length > 0) {
            Intent next = new Intent().putExtra(key, replacement[0]);
            GameReturn.inherit(next, play);
            play = next;
        }
        screen.setIntent(play);
        Intent wait = GameReturn.afterGame(screen, stop);
        assert wait.target == ProgramLaunch.class && wait.getBooleanExtra("game_end", false);
        screen.setIntent(wait);
        screen.getSharedPreferences("prepare_queue", 0).edit().putString("active", "job").commit();
        screen.ended();
        assert home ? screen.service == null : screen.service.getAction().equals("dev.nxnative.android.pack.RESUME_QUEUE");
        assert screen.finished && screen.showedHome == home : alias + " " + extra;
    }

    public static void main(String[] args) {
        dev.nxnative.android.base.App.context = new android.app.Application();
        for (Object extra : new Object[] {null, 1, "false", false, true, "true"}) {
            for (String alias : new String[] {"RecentGame", "Open", "FrontendLaunch"}) check(alias, extra, true, true);
            check("Launch", extra, false, true);
            boolean home = !("true".equals(extra) || Boolean.TRUE.equals(extra));
            check("Launch", extra, true, home);
            check("Launch", extra, true, home, true);
            check("Launch", extra, true, home, false);
        }
    }
}
