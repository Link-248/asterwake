package android.view;

import java.util.ArrayList;
import java.util.List;

public class ViewGroup extends View {
    public static class LayoutParams {
        public LayoutParams(int w, int h) {}
    }
    public final List<View> children = new ArrayList<>();
    public ViewGroup(android.content.Context c) { super(c); }
    public void addView(View v) { children.add(v); }
    public void addView(View v, LayoutParams p) { addView(v); }
    public void addView(View v, int i, LayoutParams p) { children.add(i, v); }
    public int getChildCount() { return children.size(); }
    public View getChildAt(int i) { return children.get(i); }
    public int indexOfChild(View v) { return children.indexOf(v); }
    public void removeAllViews() { children.clear(); }
}
