package org.json;

import dev.nxnative.android.base.Json;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.stream.Collectors;

/** The subset used by Job. Use the launcher's desktop JSON reader. */
public class JSONObject {
    private final Map<String,Object> fields = new LinkedHashMap<>();
    public JSONObject() {}
    public JSONObject(String text) throws JSONException {
        try {
            if (!(Json.parse(text) instanceof Map<?,?> map)) throw new JSONException("expected an object");
            map.forEach((key, value) -> fields.put((String) key, value));
        } catch (IllegalArgumentException e) { throw new JSONException(e.getMessage()); }
    }
    public boolean optBoolean(String key) { return Boolean.TRUE.equals(fields.get(key)); }
    public JSONObject optJSONObject(String key) {
        if (!(fields.get(key) instanceof Map<?,?> map)) return null;
        JSONObject child = new JSONObject();
        map.forEach((k, v) -> child.fields.put((String) k, v));
        return child;
    }
    public boolean has(String key) { return fields.containsKey(key); }
    public String optString(String key) { return optString(key, ""); }
    public String optString(String key, String fallback) {
        Object v = fields.get(key);
        return v == null ? fallback : v.toString();
    }
    public long optLong(String key) { return optLong(key, 0); }
    public long optLong(String key, long fallback) {
        return fields.get(key) instanceof Number n ? n.longValue() : fallback;
    }
    public int optInt(String key) { return (int) optLong(key); }
    public JSONObject put(String key, int value) { fields.put(key, value); return this; }
    public JSONObject put(String key, long value) { fields.put(key, value); return this; }
    public Object remove(String key) { return fields.remove(key); }
    private static String encode(Object v) {
        if (v instanceof String s) return "\"" + s.replace("\\", "\\\\").replace("\"", "\\\"").replace("\n", "\\n") + "\"";
        if (v instanceof Number || v instanceof Boolean) return v.toString();
        throw new AssertionError("unsupported fixture value " + v);
    }
    public String toString(int indent) { return toString(); }
    public String toString() {
        return fields.entrySet().stream().map(e -> encode(e.getKey()) + ":" + encode(e.getValue())).collect(Collectors.joining(",", "{", "}"));
    }
}
