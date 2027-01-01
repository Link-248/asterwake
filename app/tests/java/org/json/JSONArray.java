package org.json;

import dev.nxnative.android.base.Json;
import java.util.*;
import java.util.stream.Collectors;

public class JSONArray {
    private final List<Object> values = new ArrayList<>();
    public JSONArray() {}
    public JSONArray(Collection<?> list) { list.forEach(v -> values.add(JSONObject.wrap(v))); }
    public JSONArray(String text) throws JSONException {
        try {
            if (!(Json.parse(text) instanceof List<?> list)) throw new JSONException("expected array");
            list.forEach(v -> values.add(JSONObject.wrap(v)));
        } catch (IllegalArgumentException e) { throw new JSONException(e.getMessage()); }
    }
    public JSONArray put(Object value) { values.add(value); return this; }
    public JSONObject getJSONObject(int i) { return (JSONObject)get(i); }
    public Object get(int i) { return values.get(i); }
    public int length() { return values.size(); }
    public String optString(int i) { return i < values.size() ? String.valueOf(values.get(i)) : ""; }
    public String getString(int i) { return (String) values.get(i); }
    public String toString() { return values.stream().map(JSONObject::encode).collect(Collectors.joining(",", "[", "]")); }
}
