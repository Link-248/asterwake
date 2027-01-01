package android.app;

import android.os.Bundle;

public class ActivityOptions {
    private final Bundle data = new Bundle();
    public static ActivityOptions makeBasic() { return new ActivityOptions(); }
    public ActivityOptions setLaunchDisplayId(int id) { data.putInt("display", id); return this; }
    public Bundle toBundle() { return data; }
}
