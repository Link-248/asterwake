package android.content.res;

import dev.nxnative.android.R;

public class Resources {
    public String getString(int id) { return R.text(id); }
    public String getString(int id, Object... args) { return String.format(getString(id), args); }
}
