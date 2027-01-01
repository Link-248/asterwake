package android.app;

import java.util.List;

public class ActivityManager {
    public static class RunningAppProcessInfo {
        public String processName;
        public int uid, pid, importance;
    }
    public final RunningAppProcessInfo process = new RunningAppProcessInfo();
    public List<RunningAppProcessInfo> getRunningAppProcesses() { return List.of(process); }
}
