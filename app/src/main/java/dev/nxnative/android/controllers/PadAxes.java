package dev.nxnative.android.controllers;

/**
 * The axes of a gamepad's own motion sensors (PadMotion; pure Java, so PadAxesJvmTest checks it on the JVM). Android passes on what the Linux driver of the pad reports, axis by axis
 * (SensorInputMapper changes only the units, the key layouts name the axes X, Y, Z), and the drivers do not agree:
 * <ul>
 * <li>PlayStation pads (hid-playstation): x right, y out of the face, z toward the player. Lying flat, gravity is on y. SDL takes every pad that is not Nintendo's this way.</li>
 * <li>Nintendo pads (hid-nintendo, which says so in its source): x to the triggers, y left, z out of the face. A single Joy-Con is played sideways, its rail away from the player.</li>
 * </ul>
 * The host wants x right, y forward (to the triggers), z out of the face (runtime/input/pad_motion.h). Every map is a rotation, so it serves acceleration and rotation rate alike.
 * Handed on unturned, a DualSense lying flat stood on its end for the game, and turning it sideways to aim was a roll.
 */
final class PadAxes {
    private static final int NINTENDO = 0x057e, JOYCON_LEFT = 0x2006, JOYCON_RIGHT = 0x2007;

    private PadAxes() {}

    /** upright: one of two Joy-Con played together (JoyCons), held with its triggers away from the player as a Pro Controller */
    static float[] toHost(int vendor, int product, boolean upright, float[] v) {
        if (vendor != NINTENDO) return new float[] {v[0], -v[2], v[1]};
        switch (upright ? 0 : product) {
            case JOYCON_LEFT: return new float[] {-v[0], -v[1], v[2]};
            case JOYCON_RIGHT: return new float[] {v[0], v[1], v[2]};
            default: return new float[] {-v[1], v[0], v[2]};
        }
    }
}
