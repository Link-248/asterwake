package android.app;

import java.util.List;

public class ActivityManager {
    public static class MemoryInfo { public long totalMem; }
    public long totalMem;
    public void getMemoryInfo(MemoryInfo info) { info.totalMem = totalMem; }
    public boolean allowed = true;
    public boolean isActivityStartAllowedOnDisplay(android.content.Context c, int display, android.content.Intent i) { return allowed; }
    public static class RecentTaskInfo { public int taskId = 1; public android.content.ComponentName topActivity; }
    public static class AppTask {
        public int moves;
        public RecentTaskInfo getTaskInfo() { return new RecentTaskInfo(); }
        public void moveToFront() { moves++; }
    }
    public final AppTask task = new AppTask();
    public List<AppTask> getAppTasks() { return List.of(task); }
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
