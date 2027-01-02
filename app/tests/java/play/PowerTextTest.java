package dev.nxnative.android.play;

/** The overlay's power line on the JVM, driven by app/tests/test_launcher.py. Prints "ok" or the failed checks. */
public final class PowerTextTest {
    private static int fails;
    private static void check(String got, String want) {
        if (!java.util.Objects.equals(got, want)) { fails++; System.out.println("FAIL " + got + ", not " + want); }
    }

    public static void main(String[] args) {
        check(PowerText.watts(-1_500_000, 4000), "6.0 W");   // microamperes, negative while it discharges
        check(PowerText.watts(1_575_000, 4000), "6.3 W");    // the other sign
        check(PowerText.watts(-1500, 4000), "6.0 W");        // milliamperes
        check(PowerText.watts(0, 4000), null);
        check(PowerText.watts(Integer.MIN_VALUE, 4000), null);   // not supported
        check(PowerText.watts(-1_500_000, 0), null);
        System.out.println(fails == 0 ? "ok" : fails + " failed");
        System.exit(fails == 0 ? 0 : 1);
    }
}
