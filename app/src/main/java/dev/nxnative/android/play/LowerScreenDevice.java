package dev.nxnative.android.play;

/**
 * The devices with a built-in lower screen the launcher can put a page on (stats, cover, companion), and which of their displays that is. No Android classes, so the
 * JVM tests reach it; ThorLowerScreen passes the values Android reports
 */
final class LowerScreenDevice {
    /** Display.DEFAULT_DISPLAY: the top screen on both devices */
    static final int DEFAULT_DISPLAY = 0;
    // The Thor names its lower built-in screen
    private static final String THOR_MODEL = "AYN Thor", THOR_LOWER = "Screen-2";
    // The Pocket DS flags both panels as presentation displays and calls both by the same name, which Android translates to the system language ("Built-in Screen").
    // Build.DEVICE is "PocketDS" (Build.MODEL "Pocket DS")
    private static final String POCKET_DS_DEVICE = "PocketDS";

    private LowerScreenDevice() {}

    static boolean supported(String model, String device) {
        return THOR_MODEL.equals(model) || POCKET_DS_DEVICE.equals(device);
    }

    /**
     * The device's own lower built-in screen: not the top one, and not an external, cast or virtual display (or any display on another device).
     * On the Thor that is the display named "Screen-2". On the Pocket DS it is the display that carries the top screen's name: an external or cast display has its own
     *
     * @param topName the name of the default display, null when Android has none
     */
    static boolean lowerScreen(String model, String device, int displayId, String name, String topName) {
        if (displayId == DEFAULT_DISPLAY || name == null) return false;
        if (THOR_MODEL.equals(model)) return THOR_LOWER.equals(name);
        return POCKET_DS_DEVICE.equals(device) && name.equals(topName);
    }
}
