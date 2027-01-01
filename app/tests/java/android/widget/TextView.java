package android.widget;

public class TextView extends android.view.View {
    public TextView(android.content.Context c) { super(c); }
    public CharSequence label;
    public void setText(CharSequence text) { label = text; }
    public void setGravity(int mask) {}
    public void setTextSize(float size) {}
    public void setTextColor(int color) {}
    public void setTypeface(android.graphics.Typeface type) {}
}
