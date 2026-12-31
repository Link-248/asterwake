package dev.nxnative.android.base;

import dev.nxnative.android.BuildConfig;

import android.app.Application;
import android.content.Context;
import android.content.Intent;

/** The app itself, for the parts that know nothing of its screens */
public final class App {
    private App() {}

    /** Set first in every process (NxApp); null on the JVM */
    public static Application context;

    /** The launcher's screen, by name: icons on players' home screens hold it, so it never changes */
    public static final String HOME = "dev.nxnative.android.MainActivity";

    /** The start of one game: pinned shortcuts hold this name, so it never changes */
    public static final String FRONTEND = "dev.nxnative.android.FrontendLaunch";

    /** The test app, whose switches adb may write */
    public static boolean testApp() { return !BuildConfig.NX_PLAY; }

    public static Intent home(Context c) { return new Intent().setClassName(c, HOME); }
}
