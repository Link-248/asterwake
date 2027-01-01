package dev.nxnative.android.play;

import android.content.*;
import android.net.Uri;
import android.os.*;
import dev.nxnative.android.GameActivity;
import dev.nxnative.android.devices.NpuSetup;
import dev.nxnative.android.formats.PickedPath;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.settings.Prefs;
import java.io.*;
import java.util.concurrent.*;

public class GameStartupTest {
    final GameActivity screen = new GameActivity();
    final BlockingQueue<Runnable> ui = new LinkedBlockingQueue<>();
    final GameWork work = new GameWork(ui::add, () -> !screen.destroyed, message -> failed = message);
    final GameStartup startup = new GameStartup(work);
    String failed;
    int starts, waits;

    void next() throws Exception {
        Runnable run = ui.poll(5, TimeUnit.SECONDS);
        assert run != null;
        run.run();
    }

    void host() {
        if (!startup.defer(true)) {
            assert startup.resumed() && startup.prepared() && !startup.loading();
            starts++;
        }
    }

    void checkLayer(boolean early, int mode) throws Exception {
        assert !startup.resume();
        assert !startup.defer(false);
        startup.open(() -> false, () -> waits++, this::host);
        next();
        assert waits == 1 && !startup.cacheReady() && !startup.loading();
        startup.open(() -> true, () -> waits++, () -> {});
        next();
        assert waits == 1 && startup.cacheReady();
        startup.pause();
        if (mode != 5) startup.beforeStartStop(mode == 3, () -> mode == 4);
        screen.getIntent().putExtra("no_pause", mode == 2);
        if (early) assert startup.defer(true);
        assert startup.resume() == early;
        assert !startup.defer(true);
        assert starts == 0;
        startup.prepare(() -> null, this::host);
        next();
        assert starts == 1 && startup.shouldPause(false, () -> mode != 1, screen.getIntent()) == (mode == 0);
        assert !startup.shouldPause(true, () -> true, screen.getIntent());
        startup.returned();
        startup.pause();
        assert !startup.resume() && !startup.stopped();
    }

    void helper(boolean early) {
        screen.getIntent().putExtra("title_id", "0100000000001000");
        GpuSetup gpu = new GpuSetup(screen, new Handler(), null);
        gpu.loading(true, false);
        gpu.result(0);
        if (early) {
            gpu.result(NpuSetup.REQUEST);
            Bundle out = new Bundle();
            gpu.save(out);
            assert out.getBoolean("npuReturned") && out.getBoolean("npuPreparing") && !out.getBoolean("npuHelper");
            assert screen.starts == 0;
        }
        gpu.loaded();
        assert screen.starts == (early ? 1 : 0);
        gpu.result(7843);
        assert screen.starts == 1;
    }

    void provider(int outcome) throws Exception {
        CountDownLatch entered = new CountDownLatch(1), release = new CountDownLatch(1);
        Thread main = Thread.currentThread();
        screen.resolver = new ContentResolver() {
            @Override public ParcelFileDescriptor openFileDescriptor(Uri uri, String mode) {
                assert Thread.currentThread() != main;
                entered.countDown();
                try { assert release.await(5, TimeUnit.SECONDS); }
                catch (InterruptedException e) { throw new AssertionError(e); }
                return new ParcelFileDescriptor();
            }
        };
        String key = "0123456789abcdef";
        File game = PickedPath.standIn(AppStorage.root(screen), key, "title.nup");
        Prefs.open(screen, "picked").edit().putString(key, "content://test/game").commit();
        screen.setIntent(new Intent().putExtra("title_id", "0100000000001000")
                .putExtra("pack", "pack").putExtra("game", game.getPath()));
        GameStart files = new GameStart(screen, null, null, null);
        int before = ParcelFileDescriptor.adopted;
        startup.resume();
        startup.prepare(() -> {
            String path = files.openInputs(game.getAbsolutePath() + ":base/romfs");
            assert path.startsWith("fd:61/");
            if (outcome == 2) throw new IOException("locked");
            return null;
        }, this::host);
        assert startup.loading() && entered.await(5, TimeUnit.SECONDS);
        startup.pause();
        startup.beforeStartStop(false, () -> false);
        if (outcome == 1) { screen.destroyed = true; files.discard(); }
        release.countDown();
        next();
        assert starts == 0;
        if (outcome == 2) {
            assert "locked".equals(failed);
            files.discard();
        }
        if (outcome == 0) {
            assert startup.resume() && startup.stopped();
            host();
            assert starts == 1;
        } else assert !startup.resume();
        CountDownLatch drained = new CountDownLatch(1);
        GameWork.execute(drained::countDown);
        assert drained.await(5, TimeUnit.SECONDS);
        assert ParcelFileDescriptor.adopted == before + (outcome == 0 ? 0 : 1);
    }

    public static void main(String[] args) throws Exception {
        dev.nxnative.android.base.App.context = new android.app.Application();
        for (boolean early : new boolean[]{true, false}) {
            for (int mode = 0; mode < 6; ++mode) new GameStartupTest().checkLayer(early, mode);
            new GameStartupTest().helper(early);
        }
        for (int i = 0; i < 3; i++) new GameStartupTest().provider(i);
    }
}
