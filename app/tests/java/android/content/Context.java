package android.content;

import java.io.File;
import java.util.HashMap;
import java.util.Map;

public class Context {
    public android.content.res.Resources getResources() { return android.content.res.Resources.getSystem(); }
    public Intent service;
    public final android.hardware.display.DisplayManager displays = new android.hardware.display.DisplayManager();
    public void startActivity(Intent i, android.os.Bundle options) { throw new AssertionError(); }
    public ComponentName startForegroundService(Intent i) { service = i; return i.getComponent(); }
    public ContentResolver resolver = new ContentResolver();
    public ContentResolver getContentResolver() { return resolver; }
    public android.content.res.AssetManager getAssets() { return new android.content.res.AssetManager(); }
    private static final Map<File,SharedPreferences> files = new HashMap<>();
    public final android.os.PowerManager power = new android.os.PowerManager();
    public final android.app.ActivityManager processes = new android.app.ActivityManager();
    public android.content.pm.PackageManager getPackageManager() { return new android.content.pm.PackageManager(); }
    public Context getApplicationContext() { return this; }
    public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, int flags) { return null; }
    public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter) { return null; }
    public void unregisterReceiver(BroadcastReceiver receiver) {}
    public File getExternalFilesDir(String type) { return new File("external"); }
    public File getCacheDir() { return new File("cache").getAbsoluteFile(); }
    public File getNoBackupFilesDir() { return getFilesDir(); }
    public Object getSystemService(String name) { if ("activity".equals(name)) return processes; throw new AssertionError(name); }
    public String getPackageName() { return "test"; }
    public <T> T getSystemService(Class<T> type) {
        if (type == android.hardware.display.DisplayManager.class) return type.cast(displays);
        if (type == android.os.PowerManager.class) return type.cast(power);
        if (type == android.app.NotificationManager.class) return type.cast(new android.app.NotificationManager());
        if (type == android.app.ActivityManager.class) return type.cast(processes);
        throw new AssertionError(type); }
    public boolean bindService(Intent i, ServiceConnection connection, int flags) { throw new AssertionError(); }
    public void unbindService(ServiceConnection connection) { throw new AssertionError(); }
    public File getFilesDir() { return new File(".").getAbsoluteFile(); }
    public SharedPreferences getSharedPreferences(String name, int mode) {
        return files.computeIfAbsent(new File(getFilesDir(), "prefs/" + name), Preferences::new);
    }
    public void failCommits(String name) { ((Preferences) getSharedPreferences(name, 0)).fail = true; }
    public void afterCommit(String name, Runnable listener) {
        ((Preferences) getSharedPreferences(name, 0)).afterCommit = listener;
    }
    public ComponentName startService(Intent i) { throw new AssertionError(); }
    public boolean stopService(Intent i) { throw new AssertionError(); }
}
