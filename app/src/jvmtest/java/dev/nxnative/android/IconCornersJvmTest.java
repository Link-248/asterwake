package dev.nxnative.android;

/** IconCorners on made pictures: round corners drawn on black are found and filled, everything else is left alone */
public final class IconCornersJvmTest {
    private static final int SIDE = 256;
    private static int checks;

    private static void check(boolean ok, String what) { checks++; if (!ok) throw new AssertionError(what); }

    /** A bright picture with corners of radius r on black, and its outermost pixel dark */
    private static int[] rounded(int r, int ink) {
        int[] p = new int[SIDE * SIDE];
        for (int y = 0; y < SIDE; y++) for (int x = 0; x < SIDE; x++) {
            int cx = Math.max(r, Math.min(SIDE - 1 - r, x)), cy = Math.max(r, Math.min(SIDE - 1 - r, y));
            p[y * SIDE + x] = Math.hypot(x - cx, y - cy) < r - 1 ? ink : 0xff000000;
        }
        return p;
    }

    public static void main(String[] a) {
        for (int r : new int[] {26, 41, 56}) {
            int[] p = rounded(r, 0xff3080f0);
            int found = IconCorners.radius(p, SIDE);
            check(Math.abs(found - r) <= 6, "radius " + r + " found as " + found);
            for (int c : IconCorners.fill(p, SIDE)) check(c == 0xff3080f0, "black left at radius " + r);
        }
        int[] plain = new int[SIDE * SIDE], black = new int[SIDE * SIDE], one;
        java.util.Arrays.fill(plain, 0xff3080f0);
        java.util.Arrays.fill(black, 0xff000000);
        check(IconCorners.fill(plain, SIDE) == plain, "a square picture is changed");
        check(IconCorners.fill(black, SIDE) == black, "a black picture is changed");
        one = rounded(41, 0xff3080f0);
        for (int y = 0; y < 41; y++) for (int x = 0; x < 41; x++) one[y * SIDE + x] = 0xff3080f0;   // three black corners are part of the picture
        check(IconCorners.fill(one, SIDE) == one, "three dark corners are changed");
        System.out.println("ok " + checks);
    }
}
