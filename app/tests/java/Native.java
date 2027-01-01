package dev.nxnative.android;

/** JNI calls made by the panel and audio controller. */
public final class Native {
    public static float[] controls;
    public static int action;
    public static String controller;
    public static byte[] ctrlState() { return controller.getBytes(java.nio.charset.StandardCharsets.UTF_8); }
    public static void ctrlButton(int a) { action = a; }
    public static void picturePlace(float x, float y) {}
    public static void touch(int action, int pointer, float x, float y) {}
    public static void touchLayout(float w, float h, float x, float y, float pw, float ph) {}
    public static int touchControlsSet(float[] layout) { controls = layout.clone(); return layout.length / 6; }
    public static void touchControlsEnable(boolean on) {}
    public static int changes;
    public static long frame;
    public static int polls, age;
    public static boolean fresh;
    public static long gamePresent() { return frame; }
    public static boolean fps(float[] out) { polls++; out[6] = age; return fresh; }
    public static boolean interrupted;
    public static void audioInterrupt(boolean on) { interrupted = on; }
    public static void audioRouteChanged() { changes++; }
    public static void note(String line) {}
    public static String status = "-1 0 0";
    public static int live = -1;
    public static String fpsCapStatus() { return status; }
    public static void fpsLimitSet(int rate) { live = rate; }
}
