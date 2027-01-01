package android.content;

import java.util.*;

public interface SharedPreferences {
    Map<String,?> getAll();
    boolean contains(String key);
    String getString(String key, String fallback);
    int getInt(String key, int fallback);
    float getFloat(String key, float fallback);
    boolean getBoolean(String key, boolean fallback);
    Editor edit();
    interface Editor {
        Editor putString(String key, String value);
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

    public Map<String,?> getAll() { return Map.copyOf(values); }
    public boolean contains(String key) { return values.containsKey(key); }
    public String getString(String key, String fallback) { return (String) values.getOrDefault(key, fallback); }
    public int getInt(String key, int fallback) { return (int) values.getOrDefault(key, fallback); }
    public float getFloat(String key, float fallback) { return (float) values.getOrDefault(key, fallback); }
    public boolean getBoolean(String key, boolean fallback) { return (boolean) values.getOrDefault(key, fallback); }

    public Editor edit() {
        return new Editor() {
            final Map<String,Object> pending = new HashMap<>();
            public Editor putString(String k, String v) { pending.put(k, v); return this; }
            public Editor putInt(String k, int v) { pending.put(k, v); return this; }
            public Editor putFloat(String k, float v) { pending.put(k, v); return this; }
            public Editor putBoolean(String k, boolean v) { pending.put(k, v); return this; }
            public Editor remove(String k) { pending.put(k, null); return this; }
            public void apply() {
                pending.forEach((k, v) -> { if (v == null) values.remove(k); else values.put(k, v); });
                pending.clear();
                afterCommit.run();
            }
            public boolean commit() { apply(); return true; }
        };
    }

    Runnable afterCommit = () -> {};
}
