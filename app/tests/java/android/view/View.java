package android.view;

import android.content.Context;
import android.content.res.Resources;

public class View {
    private final Context context;
    private int width, height;
    public int visibility;
    public boolean enabled = true;
    public interface OnClickListener { void onClick(View view); }
    private OnClickListener click;
    public interface OnLongClickListener { boolean onLongClick(View v); }
    private OnLongClickListener hold;
    ViewGroup parent;
    public ViewParent getParent() { return parent; }
    public void setOnLongClickListener(OnLongClickListener listener) { hold = listener; }
    public void longClick() { assert hold.onLongClick(this); }
    public void setSystemUiVisibility(int flags) {}

    public View(Context c) { context = c; }
    public Context getContext() { return context; }
    public Resources getResources() { return context.getResources(); }
    public int getWidth() { return width; }
    public int getHeight() { return height; }
    public void size(int w, int h) {
        int ow = width, oh = height;
        width = w;
        height = h;
        onSizeChanged(w, h, ow, oh);
    }
    protected void onSizeChanged(int w, int h, int ow, int oh) {}
    public void invalidate() {}
    public void setHapticFeedbackEnabled(boolean on) {}
    public boolean performHapticFeedback(int feedback) { return true; }
    public void setClickable(boolean value) {}
    public void setFocusable(boolean value) {}
    public void setPadding(int l, int t, int r, int b) {}
    public void setBackgroundColor(int color) {}
    public void setBackground(android.graphics.drawable.Drawable d) {}
    public void setLayoutParams(ViewGroup.LayoutParams params) {}
    public void setOnClickListener(OnClickListener listener) { click = listener; }
    public void click() { assert visibility == 0 && enabled; click.onClick(this); }
    public void setEnabled(boolean value) { enabled = value; }
    public void setAlpha(float alpha) {}
    public void setVisibility(int v) { visibility = v; }
}
