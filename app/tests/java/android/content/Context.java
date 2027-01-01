package android.content;

import java.io.File;
import java.util.HashMap;
import java.util.Map;

public class Context {
    private final Map<String,SharedPreferences> files = new HashMap<>();
    public File getExternalFilesDir(String type) { return new File("external"); }
    public File getNoBackupFilesDir() { return getFilesDir(); }
    public Object getSystemService(String name) { throw new AssertionError(name); }
    public String getPackageName() { return "test"; }
    public <T> T getSystemService(Class<T> type) { throw new AssertionError(type); }
    public boolean bindService(Intent i, ServiceConnection connection, int flags) { throw new AssertionError(); }
    public void unbindService(ServiceConnection connection) { throw new AssertionError(); }
    public File getFilesDir() { return new File(".").getAbsoluteFile(); }
    public SharedPreferences getSharedPreferences(String name, int mode) {
        return files.computeIfAbsent(name, key -> new Preferences());
    }
    public void afterCommit(String name, Runnable listener) {
        ((Preferences) getSharedPreferences(name, 0)).afterCommit = listener;
    }
    public ComponentName startService(Intent i) { throw new AssertionError(); }
    public boolean stopService(Intent i) { throw new AssertionError(); }
}
