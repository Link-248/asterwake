package android.graphics;

public class RectF {
    public float left, right, top, bottom;
    public RectF() {}
    public RectF(float l, float t, float r, float b) { set(l, t, r, b); }
    public void set(float l, float t, float r, float b) { left = l; top = t; right = r; bottom = b; }
    public void set(RectF r) { set(r.left, r.top, r.right, r.bottom); }
    public void inset(float x, float y) { left += x; top += y; right -= x; bottom -= y; }
    public float centerX() { return (left + right) / 2; }
    public float centerY() { return (top + bottom) / 2; }
    public boolean contains(float x, float y) { return x >= left && x < right && y >= top && y < bottom; }
}
