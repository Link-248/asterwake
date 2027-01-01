package android.content.res;

import dev.nxnative.android.R;

public class Resources {
    private final android.util.DisplayMetrics dm = new android.util.DisplayMetrics();
    public android.util.DisplayMetrics getDisplayMetrics() { return dm; }
    public static Resources getSystem() { return new Resources(); }
    public Configuration getConfiguration() { return new Configuration(); }
    public String[] getStringArray(int id) { return R.array(id); }
    public String getQuantityString(int id, int n, Object... args) { return getString(id, args); }
    public String getString(int id) { return R.text(id); }
    public String getString(int id, Object... args) { return String.format(getString(id), args); }
}
