package dev.nxnative.android;

/** JNI calls made by the panel and audio controller. */
public final class Native {
    public static int changes;
    public static boolean interrupted;
    public static void audioInterrupt(boolean on) { interrupted = on; }
    public static void audioRouteChanged() { changes++; }
    public static void note(String line) {}
    public static String status = "-1 0 0";
    public static int live = -1;
    public static String fpsCapStatus() { return status; }
    public static void fpsLimitSet(int rate) { live = rate; }
}
