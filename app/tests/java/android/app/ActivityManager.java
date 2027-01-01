package android.app;

import java.util.List;

public class ActivityManager {
    public static class RunningAppProcessInfo {
        public String processName;
        public int uid, pid, importance;
    }
    public final RunningAppProcessInfo process = new RunningAppProcessInfo();
    public boolean unavailable, denied;
    public List<RunningAppProcessInfo> getRunningAppProcesses() {
        if (denied) throw new SecurityException();
        return unavailable ? null : List.of(process);
    }
}
