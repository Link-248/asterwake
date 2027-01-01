package android.content;

import java.util.*;
import java.io.*;

public interface SharedPreferences {
    Map<String,?> getAll();
    boolean contains(String key);
    String getString(String key, String fallback);
    long getLong(String key, long fallback);
    int getInt(String key, int fallback);
    float getFloat(String key, float fallback);
    boolean getBoolean(String key, boolean fallback);
    Editor edit();
    interface Editor {
        Editor putString(String key, String value);
        Editor putLong(String key, long value);
        Editor putInt(String key, int value);
        Editor putFloat(String key, float value);
        Editor putBoolean(String key, boolean value);
        Editor remove(String key);
        boolean commit();
        void apply();
    }
}

class Preferences implements SharedPreferences {
    final Map<String,Object> values = new HashMap<>();

    private final File file;
    Preferences(File file) {
        this.file = file;
        if (file.exists()) try (ObjectInputStream in = new ObjectInputStream(new FileInputStream(file))) {
            ((Map<?,?>) in.readObject()).forEach((key, v) -> values.put((String) key, v));
        } catch (Exception e) { throw new AssertionError(e); }
    }
    public Map<String,?> getAll() { return Map.copyOf(values); }
    public boolean contains(String key) { return values.containsKey(key); }
    public String getString(String key, String fallback) { return (String) values.getOrDefault(key, fallback); }
    public long getLong(String key, long fallback) { return (long) values.getOrDefault(key, fallback); }
    public int getInt(String key, int fallback) { return (int) values.getOrDefault(key, fallback); }
    public float getFloat(String key, float fallback) { return (float) values.getOrDefault(key, fallback); }
    public boolean getBoolean(String key, boolean fallback) { return (boolean) values.getOrDefault(key, fallback); }

    public Editor edit() {
        return new Editor() {
            final Map<String,Object> pending = new HashMap<>();
            public Editor putString(String k, String v) { pending.put(k, v); return this; }
            public Editor putLong(String k, long v) { pending.put(k, v); return this; }
            public Editor putInt(String k, int v) { pending.put(k, v); return this; }
            public Editor putFloat(String k, float v) { pending.put(k, v); return this; }
            public Editor putBoolean(String k, boolean v) { pending.put(k, v); return this; }
            public Editor remove(String k) { pending.put(k, null); return this; }
            public void apply() {
                pending.forEach((k, v) -> { if (v == null) values.remove(k); else values.put(k, v); });
                file.getParentFile().mkdirs();
                try (ObjectOutputStream out = new ObjectOutputStream(new FileOutputStream(file))) {
                    out.writeObject(values);
                } catch (IOException e) { throw new UncheckedIOException(e); }
                pending.clear();
                afterCommit.run();
            }
            public boolean commit() { if (fail) return false; apply(); return true; }
        };
    }

    boolean fail;
    Runnable afterCommit = () -> {};
}
