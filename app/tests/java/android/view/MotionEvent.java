package android.view;

public record MotionEvent(int action, float x, float y) {
    public static final int ACTION_DOWN = 0, ACTION_UP = 1, ACTION_MOVE = 2, ACTION_CANCEL = 3;
    public int getActionMasked() { return action; }
    public int getActionIndex() { return 0; }
    public int getPointerId(int i) { return i; }
    public float getX(int i) { return x; }
    public float getY(int i) { return y; }
    public int findPointerIndex(int id) { return id == 0 ? 0 : -1; }
}
