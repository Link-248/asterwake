package android.view;

public class Window {
    public int flags;
    private final View decor;
    public Window(android.content.Context c) { decor = new View(c); }
    public void addFlags(int flags) { this.flags |= flags; }
    public void clearFlags(int flags) { this.flags &= ~flags; }
    public View getDecorView() { return decor; }
}
