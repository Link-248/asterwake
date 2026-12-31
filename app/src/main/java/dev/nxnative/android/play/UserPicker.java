package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.Users;
import dev.nxnative.android.saves.UsersUi;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;
import android.graphics.Bitmap;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ArrayAdapter;
import android.widget.TextView;
import android.os.Handler;
import android.os.Looper;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * The user selector (the host's nxhost_user_select_callback, through nxlaunch.c; nn::account::ShowUserSelector): a list of the users over the game, the ones the game
 * leaves out (a user that already has a save, for instance) not offered, the preselected one first marked. Picking one returns it; Cancel, Back (or B) cancels, which
 * the game takes as the console's cancelled selector. {@link #ask} runs on a host thread and blocks until then, and the box shows on the game's screen as TextInput's
 * does (again when the screen is recreated; a cancel when the game stops).
 */
public final class UserPicker {
    private UserPicker() {}

    private static final Handler UI = new Handler(Looper.getMainLooper());

    private static final class Request {
        final String[] names; final int[] offered; final int def;
        int result = -1; boolean done; AlertDialog dialog;
        Request(String[] names, int[] offered, int def) { this.names = names; this.offered = offered; this.def = def; }
    }

    private static GameActivity screen;   // UI thread
    private static Request pending;        // guarded by the class

    /** Called by nxlaunch.c on a thread of its own: the names (UTF-8, one a line), offered[i] != 0 for a user the game offers, def the preselected user. The pick, or -1 */
    static int ask(byte[] names, int[] offered, int def) {
        String[] n = new String(names == null ? new byte[0] : names, StandardCharsets.UTF_8).split("\n");
        Request r = new Request(n, offered == null ? new int[0] : offered, def);
        synchronized (UserPicker.class) { pending = r; }
        UI.post(UserPicker::show);
        synchronized (r) {
            while (!r.done) {
                try { r.wait(); } catch (InterruptedException e) { Thread.currentThread().interrupt(); break; }
            }
        }
        synchronized (UserPicker.class) { if (pending == r) pending = null; }
        return r.result;
    }

    private static void finish(Request r, int result) {   // UI thread
        if (r.dialog != null) { r.dialog.setOnDismissListener(null); r.dialog.setOnCancelListener(null); r.dialog.dismiss(); r.dialog = null; }
        synchronized (UserPicker.class) { if (pending == r) pending = null; }
        synchronized (r) { r.result = result; r.done = true; r.notifyAll(); }
    }

    public static void screen(GameActivity a) { screen = a; show(); }

    public static void gone(GameActivity a) {
        if (screen != a) return;
        screen = null;
        Request r;
        synchronized (UserPicker.class) { r = pending; }
        if (r == null) return;
        if (r.dialog != null) { r.dialog.setOnCancelListener(null); r.dialog.dismiss(); r.dialog = null; }
        if (a.isFinishing()) { Native.note("[RED] user selector: the game's screen closed while it was up: the game gets a cancel"); finish(r, -1); }
    }

    static ArrayAdapter<String> pictureRows(android.app.Activity a, List<String> labels, List<Bitmap> pictures) {
        return new ArrayAdapter<String>(a, android.R.layout.simple_list_item_1, labels) {
            @Override public View getView(int position, View convert, ViewGroup parent) {
                TextView row = (TextView) super.getView(position, convert, parent);
                Bitmap photo = pictures.get(position);
                android.graphics.drawable.Drawable icon = photo == null ? null
                        : new android.graphics.drawable.BitmapDrawable(a.getResources(), photo);
                int side = Ui.dp(a, 36);
                if (icon != null) icon.setBounds(0, 0, side, side);
                row.setCompoundDrawablePadding(Ui.dp(a, 12));
                row.setCompoundDrawablesRelative(icon, null, null, null);
                return row;
            }
        };
    }

    private static void show() {   // UI thread
        Request r;
        synchronized (UserPicker.class) { r = pending; }
        GameActivity a = screen;
        if (r == null || r.done || r.dialog != null || a == null || a.isFinishing() || a.isDestroyed()) return;
        List<Integer> idx = new ArrayList<>(); List<String> labels = new ArrayList<>();
        for (int i = 0; i < r.names.length && i < r.offered.length; i++) {
            if (r.offered[i] == 0) continue;
            idx.add(i); labels.add(r.names[i] + (i == r.def ? "  ·  current" : ""));
        }
        List<Users.User> users = Users.list(a);
        List<Bitmap> pictures = new ArrayList<>();
        for (int i : idx) {
            pictures.add(i < users.size() && r.names[i].equals(users.get(i).name)
                    ? UsersUi.photo(a, users.get(i).uid) : null);
        }
        PadFocus.Builder builder = new PadFocus.Builder(a);
        builder.setTitle(Tx.s(R.string.settings_select_a_user));
        if (pictures.stream().anyMatch(b -> b != null)) {
            for (int row = 0; row < idx.size(); row++) {
                if (idx.get(row) == r.def) labels.set(row, Tx.s(R.string.user_picker_current, r.names[r.def]));
            }
            builder.setAdapter(pictureRows(a, labels, pictures), (x, w) -> finish(r, idx.get(w)));
        } else {
            builder.setItems(labels.toArray(new String[0]), (x, w) -> finish(r, idx.get(w)));
        }
        AlertDialog d = builder
                .setNegativeButton(Tx.s(R.string.common_cancel), (x, w) -> finish(r, -1)).setCancelable(true).create();
        d.setCanceledOnTouchOutside(false);
        d.setOnCancelListener(x -> finish(r, -1));   // Back
        r.dialog = d;
        d.show();
    }
}
