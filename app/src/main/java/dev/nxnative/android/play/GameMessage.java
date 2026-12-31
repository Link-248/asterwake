package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.App;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.ui.PadFocus;

import android.app.AlertDialog;
import android.os.Handler;
import android.os.Looper;
import android.widget.Toast;

import java.nio.charset.StandardCharsets;

/**
 * Messages over the game (the host's nxhost_message_callback, through nxlaunch.c). A game's own error (nn::err) is a dialog with its code and text, and the game waits until it is
 * closed, as on the console. A save that was not written is a notice the game does not wait for.
 * {@link #show} runs on a host thread; a dialog comes back on a screen created again, and a screen closed for good closes it, so the host never waits for one nobody can see.
 */
public final class GameMessage {
    private GameMessage() {}

    // input_android.h, NXHOST_MESSAGE_*
    private static final int ERROR = 0, SAVE_FULL = 1, TOUCH_ON = 3, TOUCH_SMALLER = 4;
    private static final Handler UI = new Handler(Looper.getMainLooper());

    private static final class Request {
        final String title, text; boolean done; AlertDialog dialog;
        Request(String title, String text) { this.title = title; this.text = text; }
    }

    private static GameActivity screen;   // UI thread
    private static Toast notice;          // UI thread
    private static Request pending;        // guarded by the class; the host shows one error at a time

    static void show(int kind, byte[] title, byte[] text) {
        if (kind != ERROR) {
            UI.post(() -> {
                if (notice != null) notice.cancel();   // a game that saves often does not queue them up
                notice = Toast.makeText(App.context, notice(kind), Toast.LENGTH_LONG);
                notice.show();
            });
            return;
        }
        Request r = new Request(new String(title, StandardCharsets.UTF_8), new String(text, StandardCharsets.UTF_8));
        synchronized (GameMessage.class) { pending = r; }
        UI.post(GameMessage::open);
        synchronized (r) {
            while (!r.done) {
                try { r.wait(); } catch (InterruptedException e) { Thread.currentThread().interrupt(); break; }
            }
        }
    }

    private static String notice(int kind) {
        if (kind == TOUCH_ON) return Tx.s(R.string.game_touch_on, Tx.s(R.string.game_console_mode), Profile.modeName(0));
        if (kind == TOUCH_SMALLER) return Tx.s(R.string.game_touch_smaller, Tx.s(R.string.game_console_mode), Profile.modeName(1));
        return Tx.s(kind == SAVE_FULL ? R.string.game_save_storage_full : R.string.game_save_not_written);
    }

    private static void finish(Request r) {   // UI thread
        r.dialog = null;
        synchronized (GameMessage.class) { if (pending == r) pending = null; }
        synchronized (r) { r.done = true; r.notifyAll(); }
    }

    public static void screen(GameActivity a) { screen = a; open(); }

    public static void gone(GameActivity a) {
        if (screen != a) return;
        screen = null;
        Request r;
        synchronized (GameMessage.class) { r = pending; }
        if (r == null) return;
        if (r.dialog != null) { r.dialog.setOnDismissListener(null); r.dialog.dismiss(); r.dialog = null; }
        if (a.isFinishing()) finish(r);
    }

    private static void open() {   // UI thread
        Request r;
        synchronized (GameMessage.class) { r = pending; }
        GameActivity a = screen;
        if (r == null || r.dialog != null || a == null || a.isFinishing() || a.isDestroyed()) return;
        AlertDialog d = new PadFocus.Builder(a).setTitle(r.title.isEmpty() ? Tx.s(R.string.game_error) : Tx.s(R.string.game_error_code, r.title))
                .setMessage(r.text.isEmpty() ? Tx.s(R.string.game_error_reported) : r.text).setPositiveButton(android.R.string.ok, null).create();
        d.setCanceledOnTouchOutside(false);
        d.setOnDismissListener(x -> finish(r));   // OK or Back
        r.dialog = d;
        d.show();
    }
}
