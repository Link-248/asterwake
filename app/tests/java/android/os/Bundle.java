package android.os;

import java.util.HashMap;

public class Bundle {
    private final HashMap<String,Object> data = new HashMap<>();
    public Bundle() {}
    public Bundle(HashMap<String,Object> extras) { data.putAll(extras); }
    public Object get(String key) { return data.get(key); }
    public boolean isEmpty() { return data.isEmpty(); }
    public void putBoolean(String key, boolean value) { data.put(key, value); }
    public boolean getBoolean(String key) { return Boolean.TRUE.equals(data.get(key)); }
    public void putBundle(String key, Bundle value) { data.put(key, value); }
    public Bundle getBundle(String key) { return (Bundle)data.get(key); }
    public void putInt(String k, int v) { data.put(k, v); }
    public int getInt(String k) { return (int) data.getOrDefault(k, 0); }
    public void putString(String k, String v) { data.put(k, v); }
    public String getString(String k) { return (String) data.get(k); }
    public void putParcelable(String k, Parcelable v) { data.put(k, v); }
    public Parcelable getParcelable(String key) { return (Parcelable) data.get(key); }
}
