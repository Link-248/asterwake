package dev.nxnative.android.play;

import android.app.Activity;
import android.os.Build;
import android.view.WindowManager;
import dev.nxnative.android.Native;
import java.util.function.Consumer;

/** Says in the game's log when the screen is recorded (Android 15 and later): Android's composer then draws on the GPU between the game's own work, which can matter beside a GPU fault */
public final class ScreenRecording {
    private static boolean on;
    private static final Consumer<Integer> SEEN = s -> {
        if (Build.VERSION.SDK_INT < 35) return;
        boolean now = s == WindowManager.SCREEN_RECORDING_STATE_VISIBLE;
        if (now != on) Native.note("screen recording " + (now ? "on" : "off"));
        on = now;
    };

    public static void watch(Activity a) { if (Build.VERSION.SDK_INT >= 35) SEEN.accept(a.getWindowManager().addScreenRecordingCallback(a.getMainExecutor(), SEEN)); }
    public static void unwatch(Activity a) { if (Build.VERSION.SDK_INT >= 35) a.getWindowManager().removeScreenRecordingCallback(SEEN); }
    private ScreenRecording() {}
}
