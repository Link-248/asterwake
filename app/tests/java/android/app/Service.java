package android.app;

import android.content.*;
import java.util.ArrayList;
import java.util.List;

public class Service extends Context {
    public static final int START_NOT_STICKY = 2;
    public final List<Intent> starts = new ArrayList<>();
    public final List<Integer> stops = new ArrayList<>();
    public boolean stopped, foreground;
    public int start(Intent i) {
        if (starts.isEmpty()) onCreate();
        starts.add(i);
        stopped = false;
        return onStartCommand(i, 0, starts.size());
    }
    public void onCreate() {}
    public int onStartCommand(Intent i, int flags, int id) { throw new AssertionError(i); }
    public void stopSelf() { stopSelf(starts.size()); }
    public void stopSelf(int id) { stops.add(id); if (id == starts.size()) stopped = true; }
    public void startForeground(int id, Notification note) { foreground = true; }
    public void stopForeground(int flags) { foreground = false; }
    public void onDestroy() {}
}
