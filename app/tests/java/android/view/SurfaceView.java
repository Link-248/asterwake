package android.view;

public class SurfaceView extends View {
    public SurfaceView(android.content.Context c) { super(c); }
    public boolean shown = true;
    public final Surface surface = new Surface();
    public int draws;
    public boolean isShown() { return shown; }
    public SurfaceHolder getHolder() { return () -> surface; }
    public void invalidate() { draws++; }
}
