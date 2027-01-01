package android.app;

import android.content.Context;

public class Service extends Context {
    public static final int START_NOT_STICKY = 2;
    public boolean stopped;
    public void stopSelf() { stopped = true; }
    public void onDestroy() {}
}
