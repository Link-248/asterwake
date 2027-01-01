package android.util;

public class TypedValue {
    public static float applyDimension(int unit, float value, DisplayMetrics dm) { return value * dm.density; }
}
