package dev.nxnative.android.play;

import java.util.Locale;

/** The power the device draws from its battery, as the in-game overlay shows it. No Android classes: PowerTextTest runs it on the JVM. */
final class PowerText {
    private PowerText() {}

    /** Android names microamperes for BATTERY_PROPERTY_CURRENT_NOW, some makers give milliamperes. A device that plays a game draws more than 20 mA and less than 20 A */
    private static final long MILLI_BELOW = 20_000;

    /** "6.3 W", or null when the device does not say. The sign of the current differs between makers, so it is not read: the caller leaves the line out while charging */
    static String watts(long current, int millivolts) {
        if (current == 0 || current == Integer.MIN_VALUE || current == Long.MIN_VALUE || millivolts <= 0) return null;
        double amperes = Math.abs((double) current) / (Math.abs(current) < MILLI_BELOW ? 1e3 : 1e6);
        return String.format(Locale.ROOT, "%.1f W", amperes * millivolts / 1e3);
    }
}
