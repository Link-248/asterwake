package dev.nxnative.android;

import java.util.Arrays;

/** PadAxes on the JVM (app/tests/test_android_padaxes.py): the same three poses and turns in each driver's axes give the same values for the host. Prints "ok" or throws */
public final class PadAxesJvmTest {
    private static final int SONY = 0x054c, NINTENDO = 0x057e, PRO = 0x2009, LEFT = 0x2006, RIGHT = 0x2007;
    private static int checks;

    private static void same(int vendor, int product, float x, float y, float z, float right, float forward, float up, String what) {
        float[] out = PadAxes.toHost(vendor, product, false, new float[] {x, y, z}), want = {right, forward, up};
        for (int i = 0; i < 3; i++) if (Math.abs(out[i] - want[i]) > 1e-6f) throw new AssertionError(what + ": " + Arrays.toString(out) + ", not " + Arrays.toString(want));
        checks++;
    }

    public static void main(String[] args) {
        final float g = 9.80665f;
        // Linux's PlayStation driver: x right, y out of the face, z toward the player
        same(SONY, 0x0ce6, 0, g, 0, 0, 0, g, "DualSense flat on a table");
        same(SONY, 0x0ce6, 0, 0, -g, 0, g, 0, "DualSense with its triggers up");
        same(SONY, 0x09cc, g, 0, 0, g, 0, 0, "DualShock 4 on its left side");
        same(SONY, 0x0ce6, 0, 2, 0, 0, 0, 2, "DualSense turned left on the table is a turn about the axis out of its face");
        same(0x2dc8, 0x6012, 0, g, 0, 0, 0, g, "another maker's pad flat: as a PlayStation pad");
        // Linux's Nintendo driver: x to the triggers, y left, z out of the face
        same(NINTENDO, PRO, 0, 0, g, 0, 0, g, "Pro Controller flat");
        same(NINTENDO, PRO, g, 0, 0, 0, g, 0, "Pro Controller with its triggers up");
        same(NINTENDO, PRO, 0, -g, 0, g, 0, 0, "Pro Controller on its left side");
        // One Joy-Con is a pad held sideways, its rail away from the player: the left one's triggers point left, the right one's point right
        same(NINTENDO, LEFT, 0, 0, g, 0, 0, g, "left Joy-Con flat");
        same(NINTENDO, LEFT, g, 0, 0, -g, 0, 0, "left Joy-Con with its triggers up");
        same(NINTENDO, RIGHT, g, 0, 0, g, 0, 0, "right Joy-Con with its triggers up");
        // Two together are held upright: both as a Pro Controller, triggers away from the player
        for (int joy : new int[] {LEFT, RIGHT}) {
            if (!Arrays.equals(PadAxes.toHost(NINTENDO, joy, true, new float[] {1, 2, 3}), PadAxes.toHost(NINTENDO, PRO, false, new float[] {1, 2, 3}))) throw new AssertionError("upright " + joy);
        }
        // every map is a turn, not a mirror: x cross y stays z
        for (int[] d : new int[][] {{SONY, 0x0ce6}, {NINTENDO, PRO}, {NINTENDO, LEFT}, {NINTENDO, RIGHT}}) {
            float[] a = PadAxes.toHost(d[0], d[1], false, new float[] {1, 0, 0}), b = PadAxes.toHost(d[0], d[1], false, new float[] {0, 1, 0}), c = PadAxes.toHost(d[0], d[1], false, new float[] {0, 0, 1});
            float det = a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[1] - b[1] * c[0]);
            if (det != 1) throw new AssertionError("a mirror: " + Integer.toHexString(d[1]));
        }
        if (checks != 11) throw new AssertionError("checks: " + checks);
        System.out.println("ok");
    }
}
