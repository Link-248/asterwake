package android.widget;

public class HorizontalScrollView extends android.view.ViewGroup {
    public HorizontalScrollView(android.content.Context c) { super(c); }
    public boolean fill;
    public void setFillViewport(boolean on) { fill = on; }
}
