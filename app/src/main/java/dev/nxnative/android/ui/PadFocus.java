package dev.nxnative.android.ui;

import dev.nxnative.android.R;

import android.app.AlertDialog;
import android.content.Context;
import android.content.DialogInterface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.view.KeyEvent;
import android.view.View;
import android.view.Window;
import android.widget.EditText;
import android.widget.ListView;

import java.util.ArrayList;

/**
 * A controller in the launcher, in the style of the in-game panel (SidePanel): the D-pad moves the View focus (Android's own focus search, so the tile grid moves in
 * two dimensions), A presses what has the focus (Android's confirm), B goes back one level (a dialog cancels, a page returns to the list: MainActivity.dispatchKeyEvent,
 * the dialogs through {@link Builder}), L1 / R1 switch a game page's tabs. The focus is drawn as a frame in the app's accent colour (not touch mode, where nothing has the
 * focus): {@link #watch} for a window, the list of a choice dialog through {@link Builder}. Touch is unchanged.
 */
public final class PadFocus {
    private PadFocus() {}

    /** The focus frame: a two-tone ring (white outside, dark inside) over a faint accent fill, rounded. Two tones so it shows on anything, the yellow primary buttons
     *  and the dark and cream pages alike: a single accent ring vanished on a button of the same yellow. The same look in a row, a tile, a tab, a button and a dialog's list */
    static Drawable frame(Context c) {
        GradientDrawable outer = new GradientDrawable();
        outer.setColor((c.getColor(R.color.bn_accent) & 0x00FFFFFF) | 0x26000000);
        outer.setStroke(Ui.dp(c, 3), 0xFFFFFFFF);
        outer.setCornerRadius(Ui.dp(c, 14));
        GradientDrawable inner = new GradientDrawable();
        inner.setStroke(Ui.dp(c, 2), 0xFF1B1208);
        inner.setCornerRadius(Ui.dp(c, 12));
        android.graphics.drawable.LayerDrawable d = new android.graphics.drawable.LayerDrawable(new Drawable[] {outer, inner});
        d.setLayerInset(1, Ui.dp(c, 3), Ui.dp(c, 3), Ui.dp(c, 3), Ui.dp(c, 3));
        return d;
    }

    /** Whether a key is the controller's back button */
    public static boolean isBack(int keyCode) { return keyCode == KeyEvent.KEYCODE_BUTTON_B; }

    /** The step of a tab switch for a shoulder button: -1 (L1), +1 (R1), else 0 */
    public static int tabStep(int keyCode) { return keyCode == KeyEvent.KEYCODE_BUTTON_L1 ? -1 : keyCode == KeyEvent.KEYCODE_BUTTON_R1 ? 1 : 0; }

    /** A view that draws its own focus ring, in its own shape */
    public interface OwnRing { }

    /** Puts the frame on whatever has the focus in this window, and takes it off the one that lost it */
    public static void watch(Window w) {
        final View[] lit = new View[1];
        final Drawable[] old = new Drawable[1];
        w.getDecorView().getViewTreeObserver().addOnGlobalFocusChangeListener((was, now) -> {
            if (lit[0] != null) { lit[0].setForeground(old[0]); lit[0] = null; old[0] = null; }
            if (now == null || now.isInTouchMode() || now instanceof EditText || now instanceof ListView || now instanceof OwnRing || now.getBackground() instanceof OwnRing) return;
            lit[0] = now;
            old[0] = now.getForeground();
            now.setForeground(frame(now.getContext()));
        });
    }

    /** Every focusable view under root, in focus order; in touch mode too (getFocusables then lists only the views focusable by touch, none here) */
    public static ArrayList<View> focusables(View root) {
        ArrayList<View> l = new ArrayList<>();
        root.addFocusables(l, View.FOCUS_FORWARD, View.FOCUSABLES_ALL);
        return l;
    }

    /** The view a page opens its focus on: the selected one (a tab), else the first */
    public static View first(ArrayList<View> l) {
        for (View v : l) if (v.isSelected()) return v;
        return l.isEmpty() ? null : l.get(0);
    }

    /** An AlertDialog builder whose dialogs work with a controller: B cancels, the focus frame shows, a choice list shows its selection */
    public static class Builder extends AlertDialog.Builder {
        private final Context screen;
        private final boolean groups;
        private boolean cancelable = true;

        public Builder(Context c) { this(c, GroupsDialog.theme(c)); }
        public Builder(Context c, int theme) {
            super(c, theme);
            screen = c;
            groups = theme == R.style.Theme_Asterwake_GroupsDialog;
        }

        @Override public Builder setCancelable(boolean is) {
            super.setCancelable(is);
            cancelable = is;
            return this;
        }

        private DialogInterface.OnClickListener feedback(DialogInterface.OnClickListener listener) {
            return listener == null ? null : (d, which) -> {
                Ui.feedback(((AlertDialog)d).getButton(which), android.view.HapticFeedbackConstants.VIRTUAL_KEY);
                UiSound.select(screen);
                listener.onClick(d, which);
            };
        }

        @Override public Builder setPositiveButton(CharSequence text, DialogInterface.OnClickListener listener) {
            super.setPositiveButton(text, feedback(listener));
            return this;
        }

        @Override public Builder setPositiveButton(int text, DialogInterface.OnClickListener listener) {
            super.setPositiveButton(text, feedback(listener));
            return this;
        }

        @Override public Builder setNeutralButton(CharSequence text, DialogInterface.OnClickListener listener) {
            super.setNeutralButton(text, feedback(listener));
            return this;
        }

        @Override public Builder setNeutralButton(int text, DialogInterface.OnClickListener listener) {
            super.setNeutralButton(text, feedback(listener));
            return this;
        }

        private DialogInterface.OnClickListener leaving(DialogInterface.OnClickListener listener) {
            return (d, which) -> {
                UiSound.back(screen);
                if (listener != null) listener.onClick(d, which);
            };
        }

        @Override public Builder setNegativeButton(CharSequence text, DialogInterface.OnClickListener listener) {
            super.setNegativeButton(text, leaving(listener));
            return this;
        }

        @Override public Builder setNegativeButton(int text, DialogInterface.OnClickListener listener) {
            super.setNegativeButton(text, leaving(listener));
            return this;
        }

        @Override public AlertDialog create() {
            AlertDialog d = super.create();
            d.setOnKeyListener((di, k, e) -> {
                if (e.getAction() == KeyEvent.ACTION_DOWN && k >= KeyEvent.KEYCODE_DPAD_UP && k <= KeyEvent.KEYCODE_DPAD_RIGHT) UiSound.tick(screen);
                if (!isBack(k)) return false;
                if (cancelable && e.getAction() == KeyEvent.ACTION_UP) { UiSound.back(screen); di.cancel(); }
                return true;
            });
            if (groups) GroupsDialog.prepare(screen, d);
            return d;
        }

        @Override public AlertDialog show() {
            AlertDialog d = super.show();
            Window w = d.getWindow();
            if (w != null) watch(w);
            Ui.hideNavigation(w);
            ListView l = d.getListView();
            if (l != null) {
                if (!groups) l.setSelector(frame(d.getContext()));
                android.widget.AdapterView.OnItemClickListener click = l.getOnItemClickListener();
                if (click != null) l.setOnItemClickListener((parent, row, pos, id) -> {
                    Ui.feedback(row != null ? row : parent, android.view.HapticFeedbackConstants.CLOCK_TICK);
                    UiSound.select(screen);
                    click.onItemClick(parent, row, pos, id);
                });
            }
            View f = d.getCurrentFocus();
            if (f != null && !f.isInTouchMode() && w != null) f.requestFocus();   // the frame shows on what the dialog focused first
            return d;
        }
    }
}
