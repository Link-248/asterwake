package android.content;

import java.io.File;
import java.util.HashMap;
import java.util.Map;

public class Context {
    private final Map<String,SharedPreferences> files = new HashMap<>();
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
    private static class Preferences implements SharedPreferences, SharedPreferences.Editor {
        final Map<String,String> values = new HashMap<>();
        public String getString(String key, String fallback) { return values.getOrDefault(key, fallback); }
        public Editor edit() { return this; }
        public Editor putString(String key, String value) {
            if (value == null) values.remove(key);
            else values.put(key, value);
            return this;
        }
        public boolean commit() { return true; }
    }
    public ComponentName startService(Intent i) { throw new AssertionError(); }
    public boolean stopService(Intent i) { throw new AssertionError(); }
}
