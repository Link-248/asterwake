package dev.nxnative.android.ui;

import android.app.*;
import android.content.Context;
import android.view.View;
import android.widget.*;

public class Ui {
    public static boolean groups() { return false; }
    public static TextView body(Context c, CharSequence s) { return new TextView(c); }
    public static ProgressBar progress(Context c) { return new ProgressBar(c); }
    public static View add(LinearLayout box, View child, int gap) { box.addView(child); return child; }
    public static AlertDialog.Builder sheet(Activity a, CharSequence title, View content) {
        return new AlertDialog.Builder(a).setTitle(title);
    }
    public static class Setting {
        public CharSequence progress, value;
        public Setting value(CharSequence text) { value = text; return this; }
        public Setting status(CharSequence text) { progress = text; return this; }
    }
    public static AlertDialog.Builder explain(Activity a, CharSequence title, CharSequence message, CharSequence detail) {
        return new AlertDialog.Builder(a).setTitle(title).setMessage(message);
    }
    public static AlertDialog confirmDanger(Activity a, String title, CharSequence message, String yes, Runnable r) {
        return new AlertDialog.Builder(a).setTitle(title).setMessage(message).setPositiveButton(yes, (d,i) -> r.run()).show();
    }
}
