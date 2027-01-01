package android.app;

import android.content.Context;
import android.content.res.Resources;

public class Application extends Context {
    private final Resources resources = new Resources();
    public Resources getResources() { return resources; }
}
