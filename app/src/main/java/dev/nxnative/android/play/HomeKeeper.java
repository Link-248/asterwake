package dev.nxnative.android.play;

import dev.nxnative.android.Native;

import android.content.ComponentName;
import android.content.ContentProviderClient;
import android.content.ContentResolver;
import android.content.Context;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.content.res.Resources;
import android.os.SystemClock;
import android.provider.Settings;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/**
 * Keeps the apps alive that the system itself holds while a game runs: Recents (the stock home screen), the keyboard and Google Play services. They rank just after the game
 * (oom_score_adj 100 to 200), so a phone short of memory ends them, and the system starts them again the moment they end. On a 12 GB device the home screen came back two to
 * three times a second, each start about 100 MB, which kept the memory short and in the end cost the game. On a 16 GB one the keyboard and Play services came back 13 times
 * each in 17 minutes, and each time took every core for up to half a second (docs/reference/memory.md). A held provider of an app ranks it with the game instead.
 */
public final class HomeKeeper {
    private static final long CHECK_MS = 2000;

    public static void start(Context c) {
        Context app = c.getApplicationContext();
        Thread t = new Thread(() -> {   // off the UI thread: taking a provider waits for its process to start
            ContentResolver r = app.getContentResolver();
            List<String> keep = new ArrayList<>();
            for (String pkg : packages(r)) {
                String authority = authority(app.getPackageManager(), pkg);
                Native.note("kept beside the game: " + pkg + (authority == null ? ": no provider to hold" : " held by " + authority));
                if (authority != null) keep.add(authority);
            }
            ContentProviderClient[] held = new ContentProviderClient[keep.size()];
            while (held.length > 0) {
                for (int i = 0; i < held.length; i++) held[i] = hold(r, keep.get(i), held[i]);
                SystemClock.sleep(CHECK_MS);
            }
        }, "home-keeper");
        t.setDaemon(true);
        t.start();
    }
    /** Takes the provider again before letting go of the last one: the same one while its process lives, a new one after it ended. Unstable: the game does not end with it */
    private static ContentProviderClient hold(ContentResolver r, String authority, ContentProviderClient last) {
        ContentProviderClient next = null;
        try { next = r.acquireUnstableContentProviderClient(authority); }
        catch (RuntimeException e) { android.util.Log.w("home-keeper", authority, e); }
        if (last != null) last.close();
        return next;
    }
    /** The Recents app, the keyboard in use, Play services */
    private static Set<String> packages(ContentResolver r) {
        Set<String> all = new LinkedHashSet<>();
        int id = Resources.getSystem().getIdentifier("config_recentsComponentName", "string", "android");
        for (String name : new String[] {id == 0 ? null : Resources.getSystem().getString(id), Settings.Secure.getString(r, Settings.Secure.DEFAULT_INPUT_METHOD)}) {
            ComponentName n = name == null ? null : ComponentName.unflattenFromString(name);
            if (n != null) all.add(n.getPackageName());
        }
        all.add("com.google.android.gms");
        return all;
    }
    /** The first provider that any app may use in the app's main process (one of another process would start that as well), or null */
    private static String authority(PackageManager pm, String pkg) {
        try {
            ProviderInfo[] all = pm.getPackageInfo(pkg, PackageManager.GET_PROVIDERS).providers;
            if (all != null) for (ProviderInfo p : all)
                if (p.exported && p.enabled && p.readPermission == null && p.authority != null && p.applicationInfo.processName.equals(p.processName)) return p.authority.split(";")[0];
        } catch (PackageManager.NameNotFoundException | RuntimeException e) { android.util.Log.w("home-keeper", pkg, e); }
        return null;
    }
}
