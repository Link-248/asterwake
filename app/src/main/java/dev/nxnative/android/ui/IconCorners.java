package dev.nxnative.android.ui;

/**
 * Many Switch 2 games ship their icon with round corners already drawn on black. In a frame with corners of its own that black shows. Such corners are recognised in the
 * picture (all four of them black, equally round, with a picture that begins right inside) and the picture is carried on into them; every other icon stays as it is.
 * Pure Java: checked on the JVM (IconCornersJvmTest)
 */
final class IconCorners {
    private IconCorners() {}

    private static final int DARK = 40;   // the brightest channel of a pixel that still counts as black: a JPEG is not exact
    private static final float LEAST = .06f, MOST = .3f, SOFT = .02f, BLACK = .95f;
    private static final float DIAGONAL = 1 - (float) Math.sqrt(.5);   // of the radius: what a round corner leaves empty from the corner inwards

    /** The radius of the drawn corners in pixels, 0 for an ordinary picture. p: a square picture's ARGB pixels, row by row */
    static int radius(int[] p, int side) {
        int least = side;
        for (int corner = 0; corner < 4; corner++) {
            int n = 0;
            while (n < least && dark(p[at(corner, n, n, side)])) n++;
            least = n;   // the shortest: a dark picture beside a corner only makes one longer
        }
        int r = Math.round(least / DIAGONAL);
        if (r < side * LEAST || r > side * MOST) return 0;
        int soft = soft(side), in = least + 2 * soft, bright = 0;
        for (int corner = 0; corner < 4; corner++) {
            int out = 0, black = 0;
            for (int y = 0; y < r; y++) for (int x = 0; x < r; x++) {
                if (Math.hypot(r - x, r - y) < r + soft) continue;
                out++;
                if (dark(p[at(corner, x, y, side)])) black++;
            }
            if (black < out * BLACK) return 0;
            if (!dark(p[at(corner, in, in, side)])) bright++;
        }
        return bright >= 2 ? r : 0;
    }

    /** The pixels with the picture carried on into its corners and over its soft edge, or p itself when it has no drawn corners */
    static int[] fill(int[] p, int side) {
        int r = radius(p, side);
        if (r == 0) return p;
        int[] out = new int[p.length];
        int far = side - 1 - r;
        float keep = r - soft(side);
        for (int y = 0; y < side; y++) for (int x = 0; x < side; x++) {   // each pixel from the nearest one inside
            float cx = Math.max(r, Math.min(far, x)), cy = Math.max(r, Math.min(far, y)), dx = x - cx, dy = y - cy, d = (float) Math.hypot(dx, dy);
            out[y * side + x] = d <= keep ? p[y * side + x] : p[Math.round(cy + dy * keep / d) * side + Math.round(cx + dx * keep / d)];
        }
        return out;
    }

    private static int soft(int side) { return Math.max(1, Math.round(side * SOFT)); }

    private static boolean dark(int c) { return Math.max(c >> 16 & 255, Math.max(c >> 8 & 255, c & 255)) <= DARK; }

    /** The place of a pixel counted from a corner: 0 top left, 1 top right, 2 bottom left, 3 bottom right */
    private static int at(int corner, int x, int y, int side) {
        return ((corner & 2) == 0 ? y : side - 1 - y) * side + ((corner & 1) == 0 ? x : side - 1 - x);
    }
}
