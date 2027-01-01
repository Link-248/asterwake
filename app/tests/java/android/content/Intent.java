package android.content;

import android.os.Parcelable;
import java.util.HashMap;

public class Intent {
    private final HashMap<String,Parcelable> extras = new HashMap<>();
    public Intent(Context c, Class<?> cls) {}
    public Intent putExtra(String key, Parcelable value) { extras.put(key, value); return this; }
    public Parcelable getParcelableExtra(String key) { return extras.get(key); }
}
