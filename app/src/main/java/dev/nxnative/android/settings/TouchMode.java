package dev.nxnative.android.settings;

/** The values of the on-screen controls setting (Setting.TOUCH_CONTROLS): Auto hides them while a gamepad is connected */
public final class TouchMode {
    private TouchMode() {}

    public static final int MODE_AUTO = 0, MODE_ON = 1, MODE_OFF = 2;

    public static final String[] MODE_NAMES = {"Auto", "On", "Off"};   // for the log
}
