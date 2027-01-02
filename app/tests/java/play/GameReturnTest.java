package dev.nxnative.android.play;

import android.content.*;
import android.net.Uri;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.library.Game;

/** Where a game started from outside the app goes back to: through a replacement screen and the wait for its process to end. */
public class GameReturnTest extends ProgramLaunch {
    boolean showedHome;

    @Override void home() { showedHome = true; finish(); }

    /** The screen that waits after a game which this app started, with the command's return_to_frontend (null: none) */
    static GameReturnTest end(String starter, Object extra, boolean stop, boolean recreated) {
        GameReturnTest screen = new GameReturnTest();
        screen.referrer = starter == null ? null : Uri.parse("android-app://" + starter);
        Intent input = new Intent();
        if (extra instanceof String s) input.putExtra("return_to_frontend", s);
        if (extra instanceof Boolean b) input.putExtra("return_to_frontend", b.booleanValue());
        screen.setIntent(input);
        Intent play = GameReturn.fromFrontend(screen, new Game("id", "Name", "game", "pack"));
        assert play.target == GameActivity.class && play.getStringExtra("title_id").equals("id");
        if (recreated) {
            Intent next = new Intent();
            GameReturn.inherit(next, play);
            play = next;
        }
        return end(play, stop);
    }

    static GameReturnTest end(Intent play, boolean stop) {
        GameReturnTest screen = new GameReturnTest();
        screen.setIntent(play);
        Intent wait = GameReturn.afterGame(screen, stop);
        assert wait.target == ProgramLaunch.class && wait.getBooleanExtra("game_end", false);
        screen.setIntent(wait);
        screen.getSharedPreferences("prepare_queue", 0).edit().putString("active", "job").commit();
        screen.onStart();
        screen.ended();
        assert screen.finished;
        assert screen.showedHome ? screen.service == null : screen.service.getAction().equals("dev.nxnative.android.pack.RESUME_QUEUE");
        return screen;
    }

    public static void main(String[] args) {
        dev.nxnative.android.base.App.context = new android.app.Application();
        for (boolean recreated : new boolean[] {false, true}) {
            for (Object extra : new Object[] {null, "true", true}) {
                GameReturnTest e = end("org.esde.frontend", extra, true, recreated);
                assert !e.showedHome && e.started.pkg.equals("org.esde.frontend");
            }
            // A shortcut comes in the app's own name; a frontend can be the home screen itself
            for (String from : new String[] {"test", "home.screen"}) {
                GameReturnTest e = end(from, null, true, recreated);
                assert !e.showedHome && Intent.CATEGORY_HOME.equals(e.started.category) : from;
            }
            // Nothing to open: the task below shows
            for (String from : new String[] {null, "com.noicon.shell"}) {
                GameReturnTest e = end(from, null, true, recreated);
                assert !e.showedHome && e.started == null : from;
            }
            for (Object extra : new Object[] {"false", false}) assert end("org.esde.frontend", extra, true, recreated).showedHome;
            assert end("org.esde.frontend", null, false, recreated).showedHome;   // a failed start
        }
        assert end(new Intent().putExtra("title_id", "id"), true).showedHome;   // started from Home
    }
}
