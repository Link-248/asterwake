package dev.nxnative.android;

/** JoyCons on the JVM (app/tests/test_android_joycons.py): which two Joy-Con are one player, as they come and go, and the driver's buttons. Prints "ok" or throws */
public final class JoyConsJvmTest {
    private static final int L = JoyCons.LEFT, R = JoyCons.RIGHT, NINTENDO = 0x057e;
    private static void check(boolean c, String what) { if (!c) throw new AssertionError(what); }
    private static void key(int side, int scan, int android, boolean paired, int want) {
        int got = JoyCons.keyCode(side, scan, android, paired);
        check(got == want, "side " + side + " scan " + Integer.toHexString(scan) + ": " + got + ", not " + want);
    }

    public static void main(String[] args) {
        // Which device is one: the driver's sticks, the grip by its stick, no hat; never another maker's or a Pro Controller
        check(JoyCons.sideOf(NINTENDO, 0x2006, true, false, false) == L && JoyCons.sideOf(NINTENDO, 0x2007, false, true, false) == R, "left, right");
        check(JoyCons.sideOf(NINTENDO, 0x200e, true, false, false) == L && JoyCons.sideOf(NINTENDO, 0x200e, false, true, false) == R, "charging grip");
        check(JoyCons.sideOf(NINTENDO, 0x2006, true, true, true) == -1, "without the Linux driver");
        check(JoyCons.sideOf(NINTENDO, 0x2009, true, true, true) == -1 && JoyCons.sideOf(0x045e, 0x2006, true, false, false) == -1, "a Pro Controller, an Xbox controller");

        // A driver app's: its name says the side, whatever numbers it has; a pair's name and the original ones' numbers do not count
        check(JoyCons.sideOf(0x054c, 0x0ce6, "Joy-Con 2 (L)") == L && JoyCons.sideOf(0x054c, 0x0ce6, "Joy-Con 2 (R) Wireless Controller") == R, "a driver's left and right");
        check(JoyCons.sideOf(0x054c, 0x0ce6, "Joy-Con (L/R)") == -1 && JoyCons.sideOf(0x054c, 0x0ce6, "Gamepad (L)") == -1 && JoyCons.sideOf(0x054c, 0x0ce6, null) == -1, "no side in the name");
        check(JoyCons.sideOf(NINTENDO, 0x2006, "Joy-Con (L)") == -1, "an original one without the Linux driver stays as it is");
        for (int a : new int[] {0, 1, 15, 16, 17, 23}) check(JoyCons.owns(L, a) && !JoyCons.owns(R, a), "left axis " + a);
        for (int a : new int[] {11, 14, 12, 13, 18, 22}) check(JoyCons.owns(R, a) && !JoyCons.owns(L, a), "right axis " + a);

        // The buttons with Android's generic key layout: X / Y exchanged and a D-pad without a name
        key(R, 0x133, 99, true, 100); key(R, 0x134, 100, true, 99); key(R, 0x130, 96, true, 96); key(R, 0x131, 97, true, 97);
        key(L, 0x220, 0, true, 19); key(L, 0x221, 0, true, 20); key(L, 0x222, 0, true, 21); key(L, 0x223, 0, true, 22);
        key(L, 0x136, 102, true, 102); key(L, 0x138, 104, true, 104); key(R, 0x137, 103, true, 103); key(R, 0x139, 105, true, 105);
        // SL and SR carry the other hand's shoulder numbers: nothing in a pair, as before alone
        key(L, 0x137, 103, true, 0); key(L, 0x139, 105, true, 0); key(R, 0x136, 102, true, 0); key(R, 0x138, 104, true, 0);
        key(L, 0x137, 103, false, 103); key(R, 0x138, 104, false, 104);
        key(L, 0x135, 101, true, 101);   // Capture stays what Android calls it

        JoyCons j = new JoyCons(true);
        check(j.add(10, R) == -1 && j.host(10) == 10 && !j.paired(10), "one alone");
        check(j.add(12, L) == 10 && j.host(12) == 10 && j.host(10) == 10 && j.paired(12), "the second joins the first");
        check(j.add(12, L) == 10, "listed twice");
        check(j.half(10, L) == 12 && j.half(12, R) == 10 && j.side(12) == L && j.side(99) == -1 && j.half(99, L) == -1, "halves");
        check(j.add(13, L) == -1 && j.add(14, L) == -1 && j.add(15, R) == 13 && j.host(15) == 13, "a second pair, the longest waiting first");
        check(j.remove(12) == 10 && !j.paired(10) && j.host(10) == 10 && j.side(12) == -1, "one goes: the other is alone");
        check(j.match(10) == 14 && j.host(10) == 14 && j.half(10, R) == 10, "and joins the one that waits");
        check(j.remove(99) == -1 && j.remove(13) == 15 && j.host(15) == 15 && j.remove(15) == -1, "the first of a pair goes");

        j = new JoyCons(false);
        check(j.add(1, L) == -1 && j.add(2, R) == -1 && j.host(2) == 2 && j.side(2) == R, "setting off: each its own");
        System.out.println("ok");
    }
}
