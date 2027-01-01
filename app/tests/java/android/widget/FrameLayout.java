package android.widget;

public class FrameLayout extends android.view.ViewGroup {
    public FrameLayout(android.content.Context c) { super(c); }
    public void setOrientation(int orientation) {}
    public void setGravity(int gravity) {}
    public static class LayoutParams extends android.view.ViewGroup.LayoutParams {
        public int topMargin;
        public LayoutParams(int w, int h) { super(w, h); }
        public void setMargins(int l, int t, int r, int b) {}
    }
}
