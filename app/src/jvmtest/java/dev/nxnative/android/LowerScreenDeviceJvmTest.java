package dev.nxnative.android;

/** LowerScreenDevice: which devices have a built-in lower screen and which display it is; prints "ok" */
public final class LowerScreenDeviceJvmTest {
    static void check(boolean c, String what) { if (!c) { System.err.println("FAIL: " + what); System.exit(1); } }

    public static void main(String[] a) {
        // The Thor: its lower screen is the display named Screen-2, never the default one
        check(LowerScreenDevice.supported("AYN Thor", "thor"), "Thor supported");
        check(LowerScreenDevice.lowerScreen("AYN Thor", "thor", 4, "Screen-2", "Screen-1"), "Thor lower screen");
        check(!LowerScreenDevice.lowerScreen("AYN Thor", "thor", 0, "Screen-2", "Screen-1"), "Thor default display");
        check(!LowerScreenDevice.lowerScreen("AYN Thor", "thor", 5, "HDMI Screen", "Screen-1"), "Thor external display");
        check(!LowerScreenDevice.lowerScreen("AYN Thor", "thor", 4, null, "Screen-1"), "Thor display without a name");

        // The Pocket DS: both panels are presentation displays with the same (translated) name; the lower one is the one that is not the default
        check(LowerScreenDevice.supported("Pocket DS", "PocketDS"), "Pocket DS supported");
        check(LowerScreenDevice.lowerScreen("Pocket DS", "PocketDS", 2, "Tela integrada", "Tela integrada"), "Pocket DS lower screen (pt-BR name)");
        check(LowerScreenDevice.lowerScreen("Pocket DS", "PocketDS", 2, "Built-in Screen", "Built-in Screen"), "Pocket DS lower screen (English name)");
        check(!LowerScreenDevice.lowerScreen("Pocket DS", "PocketDS", 0, "Tela integrada", "Tela integrada"), "Pocket DS default display");
        check(!LowerScreenDevice.lowerScreen("Pocket DS", "PocketDS", 5, "HDMI Screen", "Tela integrada"), "Pocket DS external display");
        check(!LowerScreenDevice.lowerScreen("Pocket DS", "PocketDS", 6, "Wireless Display", "Tela integrada"), "Pocket DS cast display");
        check(!LowerScreenDevice.lowerScreen("Pocket DS", "PocketDS", 2, "Tela integrada", null), "Pocket DS without the top screen's name");
        check(!LowerScreenDevice.lowerScreen("Pocket DS", "PocketDS", 2, null, "Tela integrada"), "Pocket DS display without a name");

        // Any other device has no lower screen, whatever its displays are called
        check(!LowerScreenDevice.supported("Pixel 8", "husky"), "other device not supported");
        check(!LowerScreenDevice.supported(null, null), "no model or device");
        check(!LowerScreenDevice.lowerScreen("Pixel 8", "husky", 2, "Screen-2", "Screen-2"), "other device, Thor's name");
        check(!LowerScreenDevice.lowerScreen("Pixel 8", "husky", 2, "Built-in Screen", "Built-in Screen"), "other device, same names");
        check(!LowerScreenDevice.lowerScreen("Pocket DS", "husky", 2, "Tela integrada", "Tela integrada"), "model alone does not make a Pocket DS");
        System.out.println("ok");
    }
}
