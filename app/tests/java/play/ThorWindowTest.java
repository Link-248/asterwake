package dev.nxnative.android.play;

import android.app.Activity;
import android.content.Intent;
import android.os.*;
import android.system.Os;
import android.view.SurfaceView;
import dev.nxnative.android.*;
import dev.nxnative.android.base.App;
import java.util.Locale;
import static android.os.HandlerThread.started;
import static android.os.SystemClock.advance;
import static android.view.WindowManager.LayoutParams.*;

public class ThorWindowTest {
    final GameActivity game = new GameActivity();
    final ThorWindow window = new ThorWindow(game, new Handler());

    void sample(long delay, long ticket) {
        advance(delay);
        Native.frame = ticket;
        window.refresh();
    }

    void redraw() {
        game.resumed = true;
        sample(0, 0);
        SurfaceView v = new SurfaceView(game);
        window.attach(v);
        sample(0, 0);
        sample(500, 1);
        assert v.draws == 0;
        sample(500, 1);
        sample(500, 15);
        assert v.draws == 1;
        sample(500, 15);
        sample(3000, 15);
        assert v.draws == 2;
        int ticket = 16;
        for (int i = 0; i < 5; i++) {
            game.paused = i == 0;
            game.resumed = i != 1;
            game.stopped = i == 2;
            v.shown = i != 3;
            v.surface.valid = i != 4;
            sample(1000, ticket++);
            game.paused = game.stopped = false;
            game.resumed = v.shown = v.surface.valid = true;
            sample(1000, ticket++);
            assert v.draws == 2;
        }
        sample(1000, ticket);
        assert v.draws == 3;
    }

    void move() {
        Activity a = new Activity();
        a.setIntent(new Intent("play").putExtra("game", "test").setFlags(3 | 64));
        assert !ThorLowerScreen.moveToTop(a);
        a.display = a.displays.bottom;
        a.processes.allowed = false;
        assert !ThorLowerScreen.moveToTop(a) && !a.finished;
        a.processes.allowed = true;
        assert ThorLowerScreen.moveToTop(a) && a.finished && a.launchDisplay == 0;
        assert a.started.getAction().equals("play") && a.started.getStringExtra("game").equals("test");
        assert a.started.getFlags() == (Intent.FLAG_ACTIVITY_NEW_TASK | 3);
        a.setIntent(a.started);
        assert !ThorLowerScreen.moveToTop(a);
    }

    ThorLowerScreen cover() {
        ThorLowerScreen screen = new ThorLowerScreen();
        screen.display = screen.displays.bottom;
        screen.onCreate(null);
        int flags = FLAG_NOT_FOCUSABLE | FLAG_ALT_FOCUSABLE_IM;
        assert (screen.getWindow().flags & (flags | FLAG_NOT_TOUCHABLE)) == flags;
        screen.onResume();
        return screen;
    }

    void worker() {
        game.getIntent().putExtra("title_id", "0100000000001000");
        ThorLowerScreen.showFor(game);
        assert game.launchDisplay == 1;
        ThorLowerScreen screen = cover();
        for (int i = 0; i < 8; i++) { screen.onPause(); screen.onResume(); }
        assert started.size() == 1;
        started.get(0).run();
        assert started.size() == 2;
        screen.onPause();
        screen.onDestroy();
        screen = cover();
        assert started.size() == 2;
        screen.onPause();
        started.get(1).run();
        assert started.size() == 2;
        screen.onResume();
        assert started.size() == 3;
        LowerStats stats = (LowerStats)screen.content;
        HandlerThread worker = started.get(2);
        assert stats.status == R.string.lower_screen_waiting;
        advance(0);
        assert Native.polls == 1 && stats.clears == 1;
        Native.fresh = true;
        advance(999);
        assert Native.polls == 1;
        advance(1);
        assert stats.updates == 1;
        screen.page.longClick();
        worker.complete();
        assert stats.reads == 0;
        advance(250);
        ((LowerApps)screen.page.getChildAt(0)).close.run();
        Native.age = 1000;
        advance(750);
        assert Native.polls == 3 && stats.updates == 1;
        Native.fresh = false;
        Native.age = 0;
        advance(1000);
        assert stats.status == R.string.lower_screen_stale && stats.clears == 2;
        Native.fresh = true;
        advance(1000);
        worker.complete();
        assert Native.polls == 5 && stats.updates == 2 && stats.reads == 1;
        game.paused = true;
        advance(1000);
        assert Native.polls == 5 && stats.updates == 2;
        game.paused = false;
        advance(1000);
        worker.complete();
        assert Native.polls == 6 && stats.updates == 3 && stats.reads == 2;

        window.topChanged(false);
        advance(499);
        assert game.processes.task.moves == 0;
        advance(1);
        assert game.processes.task.moves == 1;
        window.topChanged(false);
        window.topChanged(true);
        advance(500);
        game.resumed = false;
        window.topChanged(false);
        advance(500);
        assert game.processes.task.moves == 1;
        game.resumed = true;
        screen.page.longClick();
        screen.onPause();
        assert screen.page.getChildCount() == 0;
        window.topChanged(false);
        advance(500);
        assert game.processes.task.moves == 1;
        ThorLowerScreen.release(game);
        assert screen.finished && (screen.flagsAtFinish & FLAG_ALT_FOCUSABLE_IM) == 0;
        assert !ThorLowerScreen.coverGone();
        screen.onDestroy();
        assert ThorLowerScreen.coverGone();
        worker.run();
        assert started.size() == 3;
    }

    public static void main(String[] args) {
        App.context = new android.app.Application();
        Build.MODEL = "AYN Thor";
        LocaleList.phone = new Locale[]{Locale.US};
        Os.buildTag = "test";
        SystemClock.freeze();
        ThorWindowTest test = new ThorWindowTest();
        test.move();
        test.redraw();
        test.worker();
    }
}
