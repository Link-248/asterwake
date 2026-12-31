package dev.nxnative.android.ui;

/**
 * The colours a game brings along: any cover in, four readable colours out, by one rule for every game. The ground and the full colour are the mood of the whole cover (what
 * covers most of it, as strong and as bright as it is there), the two bright ones are what stands out from that. All in OKLCH, where a step in lightness looks the same in every hue.
 */
final class GameColours {
    /** Asterwake's own purple, for a cover without a picture */
    private static final int[] OWN = {0xff300d44, 0xff9240c3, 0xffd190ff, 0xfffbdf0a};
    /** The least contrast words need on these colours */
    private static final double READ = 4.6;
    private static final int BINS = 36, WHITE = 0xffffffff;
    /** Below this a pixel is a grey, black or white one */
    private static final double GREY = .035;

    private GameColours() {}

    /** Ground, full, bright and a second bright colour of a square picture's pixels */
    static int[] of(int[] argb, int side) {
        double[][] px = new double[argb.length][3];
        double[] field = new double[BINS], spot = new double[BINS];
        double light = 0, colour = 0, dark = 0, darkA = 0, darkB = 0, coloured = 0;
        for (int i = 0; i < argb.length; i++) {
            double[] p = px[i];
            toLch(argb[i], p);
            light += p[0] / argb.length;
            colour += p[1] / argb.length;
            if (p[1] >= GREY && p[0] >= .12) coloured++;
            if (p[0] < .5) { dark++; darkA += p[1] * Math.cos(Math.toRadians(p[2])); darkB += p[1] * Math.sin(Math.toRadians(p[2])); }
            if (p[1] < GREY || p[0] < .12) continue;
            int bin = (int) (p[2] / 10) % BINS;
            field[bin] += Math.min(p[1], .1) * Math.min(1, p[0] * 2);   // how much of the cover it fills
            if (p[1] < .06 || p[0] < .35) continue;
            double x = (i % side + .5) / side - .5, y = (i / side + .5) / side - .5;
            spot[bin] += p[1] * p[1] * Math.exp(-(x * x + y * y) * 4);   // how much it catches the eye
        }
        if (light < .02) return OWN.clone();
        int main = coloured < argb.length * .06 ? -1 : mood(field);
        double[] mood = main < 0 ? new double[] {light, 0, 0} : tone(px, main);
        int full = full(mood, colour);
        int ground = ground(mood, light, dark / argb.length, darkA / Math.max(1, dark), darkB / Math.max(1, dark));
        int first = best(spot, main, -1), second = best(spot, main, first);
        double all = sum(spot), strong = main < 0 ? 0 : near(spot, main);
        int one = first >= 0 && near(spot, first) > Math.max(all * .05, argb.length * .0002) ? bright(tone(px, first), ground) : 0;
        int own = bright(mood, ground);
        if (one == 0) return new int[] {ground, full, own, strong > 0 ? bright(new double[] {.9, mood[1] * .45, mood[2]}, ground) : WHITE};
        int two = second >= 0 && near(spot, second) > all * .05 ? bright(tone(px, second), ground) : own;
        return new int[] {ground, full, one, two};
    }

    /**
     * The hue of the whole cover: a wide look, since a wood or a sky has many greens or blues. Skin, wood and gold are on nearly every cover and make a brown page,
     * so they are the mood only of a cover that has little else
     */
    private static int mood(double[] field) {
        int best = -1;
        double most = 0;
        for (int i = 0; i < BINS; i++) {
            double wide = field[i] * .5;   // the middle counts a little more than what lies around it
            for (int d = -3; d <= 3; d++) wide += field[(i + d + BINS) % BINS] * (1 - Math.abs(d) * .15);
            if (i >= 4 && i < 13) wide *= .4;
            if (wide > most) { most = wide; best = i; }
        }
        return best;
    }

    /** The hue that weighs most, away from two others */
    private static int best(double[] bins, int from, int other) {
        int best = -1;
        for (int i = 0; i < BINS; i++) {
            if (bins[i] == 0 || from >= 0 && apart(i * 10 + 5, from * 10 + 5) < 45 || other >= 0 && apart(i * 10 + 5, other * 10 + 5) < 45) continue;
            if (best < 0 || near(bins, i) > near(bins, best)) best = i;
        }
        return best;
    }

    private static double apart(double a, double b) { return Math.abs((a - b + 540) % 360 - 180); }

    private static double near(double[] bins, int i) { return bins[i] + .7 * (bins[(i + 1) % BINS] + bins[(i + BINS - 1) % BINS]); }

    private static double sum(double[] bins) {
        double all = 0;
        for (double b : bins) all += b;
        return all;
    }

    /** How a hue really looks on the cover: the mean of its pixels, the colourful ones counting more */
    private static double[] tone(double[][] px, int bin) {
        double l = 0, a = 0, b = 0, c = 0, all = 0;
        for (double[] p : px) {
            if (p[1] < GREY || p[0] < .12 || apart(p[2], bin * 10 + 5) > 20) continue;
            double w = p[1] * p[1];
            l += p[0] * w;
            c += p[1] * w;
            a += w * Math.cos(Math.toRadians(p[2]));
            b += w * Math.sin(Math.toRadians(p[2]));
            all += w;
        }
        if (all == 0) return new double[] {.6, 0, 0};
        return new double[] {l / all, c / all, (Math.toDegrees(Math.atan2(b, a)) + 360) % 360};
    }

    /** The mood as a full colour under white words: a calm cover stays calm */
    private static int full(double[] mood, double colour) {
        double strength = Math.min(.19, mood[1] * Math.min(1.1, .6 + colour * 6)), light = Math.min(.6, Math.max(.36, mood[0] * .9));
        int c = toRgb(light, strength, warm(mood[2]));
        while (contrast(c, WHITE) < READ) c = toRgb(light -= .01, strength, warm(mood[2]));
        return c;
    }

    /** The dark ground: the cover's own shadows where it has them, else the mood, and lighter for a bright cover */
    private static int ground(double[] mood, double light, double dark, double a, double b) {
        double part = Math.min(1, dark * 1.6), ma = mood[1] * Math.cos(Math.toRadians(mood[2])), mb = mood[1] * Math.sin(Math.toRadians(mood[2]));
        a = a * part + ma * (1 - part);
        b = b * part + mb * (1 - part);
        return toRgb(.15 + .16 * light, Math.min(.09, Math.hypot(a, b) * .9), warm((Math.toDegrees(Math.atan2(b, a)) + 360) % 360));
    }

    /** Dark yellow looks like mud: amber instead */
    private static double warm(double hue) { return hue > 70 && hue < 115 ? 70 : hue; }

    /** A colour of the cover, light enough to be read on the ground */
    private static int bright(double[] tone, int ground) {
        boolean yellow = tone[2] > 55 && tone[2] < 125;   // a darker one is brown or olive
        double light = Math.min(.92, Math.max(yellow ? .8 : .7, tone[0])), strength = Math.min(.19, tone[1] * 1.15);
        int c = toRgb(light, strength, tone[2]);
        while (contrast(c, ground) < READ + 1) c = toRgb(light += .01, strength, tone[2]);
        return c;
    }

    static double contrast(int a, int b) {
        double x = light(a), y = light(b);
        return (Math.max(x, y) + .05) / (Math.min(x, y) + .05);
    }

    private static double light(int c) { return .2126 * linear(c >> 16 & 255) + .7152 * linear(c >> 8 & 255) + .0722 * linear(c & 255); }

    private static final double[] LINEAR = new double[256];
    static {
        for (int v = 0; v < 256; v++) LINEAR[v] = v / 255. <= .04045 ? v / 255. / 12.92 : Math.pow((v / 255. + .055) / 1.055, 2.4);
    }

    private static double linear(int v) { return LINEAR[v]; }

    static void toLch(int c, double[] out) {
        double r = linear(c >> 16 & 255), g = linear(c >> 8 & 255), b = linear(c & 255);
        double l = Math.cbrt(.4122214708 * r + .5363325363 * g + .0514459929 * b), m = Math.cbrt(.2119034982 * r + .6806995451 * g + .1073969566 * b), s = Math.cbrt(.0883024619 * r + .2817188376 * g + .6299787005 * b);
        double x = 1.9779984951 * l - 2.428592205 * m + .4505937099 * s, y = .0259040371 * l + .7827717662 * m - .808675766 * s;
        out[0] = .2104542553 * l + .793617785 * m - .0040720468 * s;
        out[1] = Math.sqrt(x * x + y * y);
        out[2] = (Math.toDegrees(Math.atan2(y, x)) + 360) % 360;
    }

    /** Less colourful until the screen can show it */
    private static int toRgb(double light, double colour, double hue) {
        for (;; colour -= .004) {
            double a = Math.max(colour, 0) * Math.cos(Math.toRadians(hue)), b = Math.max(colour, 0) * Math.sin(Math.toRadians(hue));
            double l = cube(light + .3963377774 * a + .2158037573 * b), m = cube(light - .1055613458 * a - .0638541728 * b), s = cube(light - .0894841775 * a - 1.291485548 * b);
            double red = 4.0767416621 * l - 3.3077115913 * m + .2309699292 * s, green = -1.2684380046 * l + 2.6097574011 * m - .3413193965 * s, blue = -.0041960863 * l - .7034186147 * m + 1.707614701 * s;
            if (colour <= 0 || shown(red) && shown(green) && shown(blue)) return 0xff000000 | screen(red) << 16 | screen(green) << 8 | screen(blue);
        }
    }

    private static double cube(double v) { return v * v * v; }

    private static boolean shown(double v) { return v >= -.0005 && v <= 1.0005; }

    private static int screen(double v) {
        v = Math.min(1, Math.max(0, v));
        return (int) Math.round((v <= .0031308 ? v * 12.92 : 1.055 * Math.pow(v, 1 / 2.4) - .055) * 255);
    }
}
