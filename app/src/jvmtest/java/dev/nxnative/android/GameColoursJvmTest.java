package dev.nxnative.android;

/** The colour rule: the page has the mood of the whole cover, the buttons what stands out from it, and all of it can be read whatever the cover is */
final class GameColoursJvmTest {
    public static void main(String[] args) {
        int[] misty = GameColours.of(cover(0x5f8c8c, 0xe0a020, 12), 64), vivid = GameColours.of(cover(0x00a0a0, 0xe0a020, 12), 64), black = GameColours.of(cover(0x000000, 0xf0f0f0, 25), 64),
                wood = GameColours.of(cover(0x4080d0, 0xa06030, 45), 64);
        check(near(misty[0], 195) && near(misty[1], 195), "a small gold title must not colour a teal cover's page", misty);
        check(near(misty[2], 75), "the gold title is what stands out", misty);
        check(lch(misty[1])[1] < lch(vivid[1])[1] * .8, "a calm cover stays calm", misty);
        check(lch(black[0])[1] < .01 && lch(black[1])[1] < .01 && lch(black[2])[1] < .01, "black and white stays without colour", black);
        check(near(wood[1], 255), "wood and skin give way to a sky", wood);
        for (int r = 0; r < 256; r += 51) for (int g = 0; g < 256; g += 51) for (int b = 0; b < 256; b += 51) {
            int[] c = GameColours.of(new int[] {0xff000000 | r << 16 | g << 8 | b}, 1);
            if (GameColours.contrast(c[0], -1) < 4.5 || GameColours.contrast(c[1], -1) < 4.5 || GameColours.contrast(c[2], c[0]) < 4.5 || GameColours.contrast(c[3], c[0]) < 4.5)
                throw new AssertionError("not readable: " + hex(c));
        }
        System.out.println("GameColoursJvmTest ok");
    }

    /** A cover of one colour, with so many percent of another across the top */
    private static int[] cover(int most, int part, int percent) {
        int[] px = new int[64 * 64];
        for (int i = 0; i < px.length; i++) px[i] = 0xff000000 | (i * 100 < px.length * percent ? part : most);
        return px;
    }

    private static double[] lch(int c) {
        double[] out = new double[3];
        GameColours.toLch(c, out);
        return out;
    }

    private static boolean near(int c, double hue) { return Math.abs((lch(c)[2] - hue + 540) % 360 - 180) < 25; }

    private static void check(boolean ok, String what, int[] c) { if (!ok) throw new AssertionError(what + ": " + hex(c)); }

    private static String hex(int[] c) {
        StringBuilder out = new StringBuilder();
        for (int v : c) out.append(Integer.toHexString(v)).append(' ');
        return out.toString();
    }
}
