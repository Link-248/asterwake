package dev.nxnative.android.ui;

import android.app.*;

public class Ui {
    public static class Setting {}
    public static AlertDialog.Builder explain(Activity a, CharSequence title, CharSequence message, CharSequence detail) {
        return new AlertDialog.Builder(a).setTitle(title).setMessage(message);
    }
    public static AlertDialog confirmDanger(Activity a, String title, CharSequence message, String yes, Runnable r) {
        return new AlertDialog.Builder(a).setTitle(title).setMessage(message).setPositiveButton(yes, (d,i) -> r.run()).show();
    }
}
