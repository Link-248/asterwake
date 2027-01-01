package android.widget;

import android.content.Context;

public class Toast {
    public static CharSequence last;
    public static Toast makeText(Context context, CharSequence text, int duration) { last = text; return new Toast(); }
    public void show() {}
}
