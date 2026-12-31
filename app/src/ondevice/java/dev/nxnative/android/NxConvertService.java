package dev.nxnative.android;

import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.SaveStore;
import dev.nxnative.android.library.StorageScan;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Binder;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.ResultReceiver;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import android.widget.Toast;

import dev.nxnative.android.NxPlayback.Conversion;
import dev.nxnative.android.updates.ExitWatch;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.text.NumberFormat;
import java.util.UUID;
import java.util.function.Consumer;

/** A user-requested conversion in its own process, bound to the screen showing its progress. */
public final class NxConvertService extends Service {
    // Nonnegative ResultReceiver codes carry whole percentages.
    private static final int FAILED = -1, VERIFYING = -2, COMPLETE = 100;
    private final Handler main = new Handler(Looper.getMainLooper());
    private long token;
    private boolean cancelled, running;
    private Runnable ticker;

    @Override public synchronized IBinder onBind(Intent intent) {
        ResultReceiver receiver = intent.getParcelableExtra("result");
        if (!running && receiver != null) {
            running = true;
            cancelled = false;
            Game game = new Game(intent.getStringExtra("title"), intent.getStringExtra("name"),
                    intent.getStringExtra("game"), intent.getStringExtra("pack"));
            Conversion mode = Conversion.valueOf(intent.getStringExtra("mode"));
            String id = intent.getStringExtra("session");
            File scratch = new File(work(this), UUID.fromString(id).toString());
            new Thread(() -> run(game, receiver, mode, scratch), "nx-convert").start();
        } else if (receiver != null) {
            sendError(receiver, Tx.s(R.string.nx_checking));
        }
        return new Binder();
    }

    @Override public boolean onUnbind(Intent intent) {
        cancel();
        return false;
    }

    @Override public void onDestroy() {
        cancel();
        super.onDestroy();
    }

    private synchronized void cancel() {
        cancelled = true;
        if (token != 0) cancelToken(token);
    }

    private synchronized void startProgress(ResultReceiver result) {
        ticker = new Runnable() {
            int last;
            @Override public void run() {
                synchronized (NxConvertService.this) {
                    if (ticker != this || cancelled) return;
                    int value = percent(token);
                    if (value > last) {
                        result.send(value, null);
                        last = value;
                    }
                    main.postDelayed(this, 500);
                }
            }
        };
        main.post(ticker);
    }

    private synchronized void stopProgress() {
        main.removeCallbacks(ticker);
        ticker = null;
    }

    private static File work(Context c) {
        return new File(NxPlayback.archives(c), ".conversion-work");
    }

    // Snapshot old staging folders once, before the launcher can start a new
    // session. A killed converter can leave gigabytes behind.
    private static boolean cleaned;
    static void cleanInterrupted(Context c) {
        if (cleaned) return;
        cleaned = true;
        File[] old = work(c).listFiles();
        if (old != null && old.length > 0)
            new Thread(() -> { for (File file : old) Job.deleteTree(file); }, "nx-clean").start();
    }

    private void run(Game game, ResultReceiver result, Conversion mode, File scratch) {
        String error = null;
        Bundle ready = new Bundle();
        boolean staged = false;
        try {
            boolean restore = mode == Conversion.RESTORE;
            boolean reuse = mode.reuse();
            boolean replace = mode.replace();
            File input = new File(game.gameDir);
            if (!restore) {
                if (!NxPlayback.canConvert(this, game)) throw new IOException(Tx.s(R.string.nx_build_ids));
                NxPlayback.buildRows(Pack.read(new File(game.packDir)));
                if (replace && !NxPlayback.ownCopy(AppStorage.root(this), input))
                    throw NxPlayback.unavailable();
                if (replace) NxPlayback.standaloneChecks(this, game);
            }
            System.loadLibrary("nxconvert_jni");
            synchronized (this) {
                if (cancelled) return;
                token = createToken();
                if (token == 0) throw new IOException(Tx.s(R.string.nx_convert_failed));
            }
            Files.createDirectories(scratch.toPath());
            File archive = restore || reuse ? NxPlayback.currentArchive(this, game, mode)
                    : new File(scratch, "game.nx");
            ready.putString("archive", archive.getName());
            boolean resume = restore && input.exists();
            long usableMiB = (scratch.getUsableSpace() >> 20) - 1024;
            if (!resume && (usableMiB < 128 || restore && (usableMiB << 20) < NxPlayback.restoreBytes(this, game)))
                throw new IOException(Tx.s(R.string.nx_convert_space));
            if (replace) ready.putString("digest", SaveStore.sha256(input));
            synchronized (this) { if (cancelled) return; }
            if (!restore && !reuse) {
                try (ParcelFileDescriptor fd = NxPlayback.conversionInput(this, game)) {
                    long bytes = fd.getStatSize();
                    if (bytes <= 0) throw new IOException(Tx.s(R.string.nx_file_missing));
                    if (usableMiB < ((bytes - 1) >> 20) + 1)
                        throw new IOException(Tx.s(R.string.nx_convert_space));
                    startProgress(result);
                    try {
                        error = convert(fd.getFd(), archive.getPath(), Profile.switch2(game.titleId),
                                (int) Math.min(usableMiB, Integer.MAX_VALUE), token);
                    } finally {
                        stopProgress();
                    }
                }
            }
            if (!resume && error == null && mode != Conversion.EXTERNAL) {
                File nup = restore ? new File(scratch, "game.nup") : input;
                if (restore) startProgress(result);
                else result.send(VERIFYING, null);
                try {
                    File index = NxPlayback.index(restore ? archive : new File(scratch, "game.nx"));
                    if (mode.verifyExternal()) {
                        try (ParcelFileDescriptor fd = NxPlayback.conversionInput(this, game)) {
                            error = verify("/proc/self/fd/" + fd.getFd(), archive.getPath(), index.getPath(), false, token);
                        }
                    } else error = verify(nup.getPath(), archive.getPath(), index.getPath(), restore, token);
                } finally {
                    if (restore) stopProgress();
                }
            }
            synchronized (this) {
                if (!cancelled && error == null) {
                    result.send(COMPLETE, ready);
                    staged = true;
                }
            }
        } catch (IOException | SecurityException | LinkageError e) {
            error = e.getMessage();
            if (error == null) error = Tx.s(R.string.nx_convert_failed);
        } finally {
            if (!staged) Job.deleteTree(scratch);
            synchronized (this) {
                if (token != 0) {
                    freeToken(token);
                    token = 0;
                }
                running = false;
            }
        }
        synchronized (this) {
            if (cancelled) return;
        }
        if (error != null) sendError(result, error);
    }

    private static void sendError(ResultReceiver receiver, String error) {
        Bundle status = new Bundle();
        status.putString("error", error);
        receiver.send(FAILED, status);
    }

    private static native long createToken();
    private static native int percent(long token);
    private static native void cancelToken(long token);
    private static native void freeToken(long token);
    private static native String convert(int fd, String output, boolean switch2, int tempMiB, long token);

    private static native String verify(String nup, String archive, String index, boolean restore, long token);

    public static Session start(HomeScreen activity, Game game, Conversion mode, Consumer<Boolean> refresh) {
        if (!NxPlayback.beginCheck()) return null;
        Session session = new Session(activity, refresh, mode);
        Intent intent = new Intent(activity, NxConvertService.class)
                .putExtra("session", session.id).putExtra("mode", mode.name()).putExtra("title", game.titleId).putExtra("name", game.name)
                .putExtra("game", game.gameDir).putExtra("pack", game.packDir)
                .putExtra("result", new ResultReceiver(new Handler(Looper.getMainLooper())) {
                    @Override protected void onReceiveResult(int code, Bundle data) {
                        if (code == FAILED) session.finish(data.getString("error"));
                        else if (code == COMPLETE) session.publish(game, data);
                        else session.progress(code);
                    }
                });
        session.dialog.show();
        session.dialog.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        session.intent = intent;
        session.bound = activity.bindService(intent, session, Context.BIND_AUTO_CREATE);
        if (!session.bound) {
            session.finish(Tx.s(R.string.nx_convert_failed));
            return null;
        }
        session.play.run();
        return session;
    }

    public static final class Session implements ServiceConnection, AutoCloseable {
        final String id = UUID.randomUUID().toString();
        final File scratch;
        final HomeScreen activity;
        final AlertDialog dialog;
        final Consumer<Boolean> refresh;
        final ProgressBar bar;
        final TextView status, percent;
        final NumberFormat format = NumberFormat.getPercentInstance();
        final Conversion mode;
        boolean bound, closed, publishing;
        Intent intent;
        // The converter cannot go on from the middle: a game that starts ends it with its memory (up to 2 GB), and it begins again after the game
        final Runnable play = new Runnable() {
            @Override public void run() {
                if (closed || publishing) return;
                boolean playing = ExitWatch.gameRunning(activity);
                if (playing && bound) {
                    bound = false;
                    activity.unbindService(Session.this);
                    progress(0);
                    status.setText(R.string.prepare_wait_play);
                } else if (!playing && !bound) {
                    status.setText(R.string.nx_convert_running);
                    percent.setVisibility(android.view.View.VISIBLE);
                    bar.setIndeterminate(false);
                    bound = activity.bindService(intent, Session.this, Context.BIND_AUTO_CREATE);
                    if (!bound) { finish(Tx.s(R.string.nx_convert_failed)); return; }
                }
                bar.postDelayed(this, 500);
            }
        };
        long freed;

        Session(HomeScreen activity, Consumer<Boolean> refresh, Conversion mode) {
            this.mode = mode;
            scratch = new File(work(activity), id);
            this.activity = activity;
            this.refresh = refresh;
            LinearLayout box = new LinearLayout(activity);
            box.setOrientation(LinearLayout.VERTICAL);
            LinearLayout line = Ui.row(activity);
            status = Ui.body(activity, Tx.s(R.string.nx_convert_running));
            line.addView(status, Ui.weight());
            percent = Ui.heading(activity, format.format(0));
            percent.setPaddingRelative(Ui.dp(activity, 12), 0, 0, 0);
            line.addView(percent, Ui.wrap());
            box.addView(line, Ui.fill());
            bar = Ui.add(box, Ui.progress(activity), 12);
            bar.setMax(COMPLETE);
            dialog = Ui.sheet(activity, Tx.s(mode == Conversion.RESTORE ? R.string.nx_restore
                    : mode.reuse() ? R.string.nx_checking : R.string.nx_convert_action), box).setCancelable(false)
                    .setNegativeButton(android.R.string.cancel, (d, w) -> close()).create();
        }

        void progress(int value) {
            if (closed) return;
            if (value == VERIFYING) {
                status.setText(R.string.nx_checking);
                percent.setVisibility(android.view.View.GONE);
                bar.setIndeterminate(true);
            } else {
                percent.setText(format.format(value / 100.0));
                bar.setProgress(value);
            }
        }

        @Override public void onServiceConnected(ComponentName name, IBinder binder) {}
        @Override public void onServiceDisconnected(ComponentName name) {
            finish(Tx.s(R.string.nx_convert_failed));
        }
        @Override public void onBindingDied(ComponentName name) {
            finish(Tx.s(R.string.nx_convert_failed));
        }

        // Serialize publication with launcher operations. Cancelling while native
        // work is in flight leaves the original untouched. Once publication starts,
        // hold the gate through the final file move even if the screen closes.
        void publish(Game game, Bundle data) {
            if (closed) {
                // A completion queued just before Cancel belongs only to this session.
                new Thread(() -> Job.deleteTree(scratch), "nx-discard").start();
                return;
            }
            publishing = true;
            progress(VERIFYING);
            dialog.getButton(AlertDialog.BUTTON_NEGATIVE).setEnabled(false);
            Context app = activity.getApplicationContext();
            new Thread(() -> {
                String error = null;
                try {
                    freed = NxPlayback.publish(app, game, mode, scratch, data.getString("digest"), data.getString("archive"));
                } catch (IOException | SecurityException | LinkageError e) {
                    error = e.getMessage() == null ? Tx.s(R.string.nx_convert_failed) : e.getMessage();
                } finally {
                    Job.deleteTree(scratch);
                }
                String message = error;
                activity.runOnUiThread(() -> {
                    publishing = false;
                    if (closed) NxPlayback.endCheck();
                    else finish(message);
                });
            }, "nx-publish").start();
        }

        void finish(String error) {
            if (publishing) return;
            if (closed) return;
            close();
            if (activity.isFinishing() || activity.isDestroyed()) return;
            refresh.accept(error == null);
            if (error != null) activity.error(Tx.s(R.string.nx_read_failed, error));
            else if (mode == Conversion.VERIFY_EXTERNAL)
                Ui.explain(activity, Tx.s(R.string.nx_only), Tx.s(R.string.nx_only_move), null)
                        .setPositiveButton(android.R.string.ok, null).show();
            else {
                String message = Tx.s(mode.toOriginal() ? R.string.nx_using_original : R.string.nx_using_archive);
                if (freed > 0) message += " " + Tx.s(R.string.game_n_freed, StorageScan.bytes(freed));
                Toast.makeText(activity, message, Toast.LENGTH_LONG).show();
            }
        }

        @Override public void close() {
            if (closed) return;
            closed = true;
            if (bound) activity.unbindService(this);
            dialog.dismiss();
            if (!publishing) NxPlayback.endCheck();
        }
    }
}
