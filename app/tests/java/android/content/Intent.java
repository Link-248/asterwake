package android.content;

import android.os.Parcelable;
import android.net.Uri;
import java.util.HashMap;

public class Intent implements Parcelable {
    public static final int FLAG_ACTIVITY_NEW_TASK = 0x10000000;
    public static final String EXTRA_INTENT = "android.intent.extra.INTENT";
    public int describeContents() { return 0; }
    public void writeToParcel(android.os.Parcel out, int flags) { throw new AssertionError(); }
    public String pkg;
    public Intent setPackage(String pkg) { this.pkg = pkg; return this; }
    public Intent(String action, Uri data) { this.action = action; this.data = data; }
    private final HashMap<String,Object> extras = new HashMap<>();
    public Class<?> target;
    private ComponentName component;
    public Intent setComponent(ComponentName c) { component = c; return this; }
    public ComponentName getComponent() { return component; }
    public android.os.Bundle getExtras() { return extras.isEmpty() ? null : new android.os.Bundle(extras); }
    private String action, identifier;
    private int flags;
    private Uri data;
    public String type;
    public Uri getData() { return data; }
    public Intent setData(Uri uri) { data = uri; return this; }
    public Intent setType(String mime) { type = mime; return this; }
    public static final String ACTION_MAIN = "android.intent.action.MAIN", CATEGORY_HOME = "android.intent.category.HOME";
    public String category;
    public Intent addCategory(String category) { this.category = category; return this; }
    public Intent() {}
    public Intent(Intent from) {
        extras.putAll(from.extras);
        target = from.target;
        data = from.data;
        action = from.action;
        component = from.component;
        flags = from.flags;
        type = from.type;
        pkg = from.pkg;
        identifier = from.identifier;
    }
    public Intent setFlags(int bits) { flags = bits; return this; }
    public Intent(String action) { this.action = action; }
    public Intent(Context c, Class<?> cls) { target = cls; }
    public Intent setAction(String s) { action = s; return this; }
    public String getAction() { return action; }
    public Intent setIdentifier(String s) { identifier = s; return this; }
    public String getIdentifier() { return identifier; }
    public Intent addFlags(int bits) { flags |= bits; return this; }
    public int getFlags() { return flags; }
    public boolean hasExtra(String k) { return extras.containsKey(k); }
    public Intent putExtra(String k, Parcelable v) { extras.put(k, v); return this; }
    public Intent putExtra(String k, String v) { extras.put(k, v); return this; }
    public Intent putExtra(String k, boolean v) { extras.put(k, v); return this; }
    public Intent putExtra(String k, int v) { extras.put(k, v); return this; }
    public Intent putExtra(String k, long v) { extras.put(k, v); return this; }
    public String getStringExtra(String k) { return (String) extras.get(k); }
    public int getIntExtra(String k, int d) { return (int) extras.getOrDefault(k, d); }
    public boolean getBooleanExtra(String k, boolean d) { return (boolean) extras.getOrDefault(k, d); }
    public long getLongExtra(String k, long d) { return (long) extras.getOrDefault(k, d); }
    public Parcelable getParcelableExtra(String k) { return (Parcelable) extras.get(k); }
    public <T> T getParcelableExtra(String k, Class<T> type) { return type.cast(extras.get(k)); }
}
