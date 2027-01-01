package dev.nxnative.android;

/** JNI calls made by the panel. */
public final class Native {
    public static String status = "-1 0 0";
    public static int live = -1;
    public static String fpsCapStatus() { return status; }
    public static void fpsLimitSet(int rate) { live = rate; }
}
