package dev.nxnative.android.controllers;

import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ConcurrentSkipListMap;

/**
 * The Joy-Con connected to Android, and which two of them are one player (pure Java, so JoyConsJvmTest checks it on the JVM). Android lists the left and the right one as a
 * gamepad each. With Settings › Two Joy-Con as one player on, a left and a right one play together as soon as both are there, the longest connected first: both send their
 * events to the host under one device id (host()), the one that was there first. Side by side they are held upright, so each keeps its own buttons, stick, motion and rumble.
 * With the setting off, each is a player.
 * Android 13 to 16 have no key layout for a single Joy-Con: X and Y arrive exchanged and the left one's D-pad without a name. So the buttons are taken by the numbers the
 * Linux driver (hid-nintendo) gives them, not by Android's names.
 * <p>
 * A driver app can also bring in each Joy-Con (a Joy-Con 2, say) as a gamepad under another maker's numbers, because Android gives motion only to pads it knows. Such a one
 * says its side in its name, as the Joy-Con themselves do: "Joy-Con 2 (L)". Its buttons are any pad's; of its axes only its own half counts in a pair ({@link #owns}), as it
 * may have those of a whole pad. The application's meta-data dev.asterwake.joycon_sides tells a driver that this app pairs them (platform/android/JOYCON-DRIVERS.md)
 */
public final class JoyCons {
    public static final int LEFT = 0, RIGHT = 1;
    public static final String NAME = "Joy-Con (L/R)";
    static final int NINTENDO = 0x057e;
    private static final int PRODUCT_LEFT = 0x2006, PRODUCT_RIGHT = 0x2007, PRODUCT_GRIP = 0x200e;

    private final boolean pairs;
    private final Map<Integer, Integer> sides = new ConcurrentSkipListMap<>();   // by device id: Android counts them up, so the first is the longest connected
    private volatile Map<Integer, Integer> leads = Map.of();   // each Joy-Con of a pair: the id of the pair (replaced whole: the sensor thread reads it)

    public JoyCons(boolean pairs) { this.pairs = pairs; }

    /**
     * Which Joy-Con a device is, -1 for any other. The charging grip lists both under its own number, so the stick decides there. Without the Linux driver a Joy-Con reports its
     * stick as a D-pad (a hat), other button numbers and no motion: such a one stays what Android makes of it
     */
    static int sideOf(int vendor, int product, boolean leftStick, boolean rightStick, boolean hat) {
        if (vendor != NINTENDO || hat) return -1;
        if (leftStick && !rightStick && (product == PRODUCT_LEFT || product == PRODUCT_GRIP)) return LEFT;
        if (rightStick && !leftStick && (product == PRODUCT_RIGHT || product == PRODUCT_GRIP)) return RIGHT;
        return -1;
    }

    /** The side a pad's name says: "Joy-Con (L)", "Joy-Con 2 (R) ..."; -1 for a pair's ("Joy-Con (L/R)") and any other name. Not for the original ones' own numbers, which sideOf knows */
    static int sideOf(int vendor, int product, String name) {
        if (byNumber(vendor, product) || name == null) return -1;
        int at = name.indexOf("Joy-Con");
        if (at < 0) return -1;
        return name.indexOf("(L)", at) >= 0 ? LEFT : name.indexOf("(R)", at) >= 0 ? RIGHT : -1;
    }

    /** One of the original Joy-Con by its own numbers, as the Linux driver brings it in */
    static boolean byNumber(int vendor, int product) { return vendor == NINTENDO && (product == PRODUCT_LEFT || product == PRODUCT_RIGHT || product == PRODUCT_GRIP); }

    /** Whether an axis (MotionEvent.AXIS_...) is the hand's own: the left stick, D-pad and left trigger, or the right stick and trigger */
    public static boolean owns(int side, int axis) {
        switch (axis) {
            case 0: case 1:      // X, Y
            case 15: case 16:    // HAT_X, HAT_Y
            case 17: case 23:    // LTRIGGER, BRAKE
                return side == LEFT;
            default: return side == RIGHT;
        }
    }

    /** The Android key a button of the Linux driver (scan) is on every other pad, face buttons by position. SL and SR do nothing in a pair, as the hands cannot reach them */
    static int keyCode(int side, int scan, int keyCode, boolean paired) {
        if (paired && (side == LEFT ? scan == 0x137 || scan == 0x139 : scan == 0x136 || scan == 0x138)) return 0;
        switch (scan) {
            case 0x130: return 96;    // B: BUTTON_A, the bottom one
            case 0x131: return 97;    // A: BUTTON_B
            case 0x133: return 100;   // X: BUTTON_Y, the top one
            case 0x134: return 99;    // Y: BUTTON_X
            case 0x136: return 102;   // L (the right one's SL): BUTTON_L1
            case 0x137: return 103;   // R (the left one's SL): BUTTON_R1
            case 0x138: return 104;   // ZL (the right one's SR): BUTTON_L2
            case 0x139: return 105;   // ZR (the left one's SR): BUTTON_R2
            case 0x13a: return 109;   // minus: BUTTON_SELECT
            case 0x13b: return 108;   // plus: BUTTON_START
            case 0x13c: return 110;   // Home: BUTTON_MODE
            case 0x13d: return 106;   // BUTTON_THUMBL
            case 0x13e: return 107;   // BUTTON_THUMBR
            case 0x220: return 19;    // DPAD_UP
            case 0x221: return 20;
            case 0x222: return 21;
            case 0x223: return 22;
            default: return keyCode;
        }
    }

    public boolean pairs() { return pairs; }

    /** One connected: the id of the pair it completes, -1 when it waits for its other half */
    public int add(int id, int side) {
        if (paired(id)) return host(id);
        sides.put(id, side);
        return match(id);
    }

    /** A partner for a Joy-Con that has none: the pair's id, -1 without one */
    public int match(int id) {
        if (!pairs || !sides.containsKey(id) || paired(id)) return -1;
        for (int other : sides.keySet()) {
            if (sides.get(other).equals(sides.get(id)) || paired(other)) continue;
            Map<Integer, Integer> m = new HashMap<>(leads);
            m.put(id, other); m.put(other, other);
            leads = m;
            return other;
        }
        return -1;
    }

    /** One went: the id of the one it played with, -1 when it was alone or is no Joy-Con */
    public int remove(int id) {
        int other = paired(id) ? half(id, side(id) == LEFT ? RIGHT : LEFT) : -1;
        if (other >= 0) {
            Map<Integer, Integer> m = new HashMap<>(leads);
            m.remove(id); m.remove(other);
            leads = m;
        }
        sides.remove(id);
        return other;
    }

    /** The id the host knows a device by: its pair's, else its own */
    public int host(int id) { return leads.getOrDefault(id, id); }
    public boolean paired(int id) { return leads.containsKey(id); }
    /** LEFT, RIGHT, -1 for a device that is no Joy-Con */
    public int side(int id) { return sides.getOrDefault(id, -1); }
    /** The left or right one of the pair a device belongs to, -1 without one */
    public int half(int id, int side) {
        for (Map.Entry<Integer, Integer> e : leads.entrySet()) if (e.getValue() == host(id) && side(e.getKey()) == side) return e.getKey();
        return -1;
    }
}
