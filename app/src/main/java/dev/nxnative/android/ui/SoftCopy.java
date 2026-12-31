package dev.nxnative.android.ui;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;

import java.util.Map;
import java.util.WeakHashMap;

/** A small blurred copy of a game's picture, to be drawn large behind the picture itself */
final class SoftCopy {
    private static final int SMALL = 20, READ = 80, OUT = 120;
    private static final Map<Drawable, Bitmap> MADE = new WeakHashMap<>();   // the screen's thread only

    private SoftCopy() {}

    static Bitmap of(Drawable d) { return MADE.computeIfAbsent(d, SoftCopy::make); }

    private static Bitmap make(Drawable d) {
        Bitmap read = Bitmap.createBitmap(READ, READ, Bitmap.Config.ARGB_8888);
        d.setBounds(0, 0, READ, READ);
        d.draw(new Canvas(read));
        int[] in = new int[READ * READ], out = new int[SMALL * SMALL];
        read.getPixels(in, 0, READ, 0, 0, READ, READ);
        for (int y = 0; y < SMALL; y++) for (int x = 0; x < SMALL; x++) out[y * SMALL + x] = mean(in, x, y);
        Bitmap small = Bitmap.createBitmap(out, SMALL, SMALL, Bitmap.Config.ARGB_8888);
        return Bitmap.createScaledBitmap(small, OUT, OUT, true);
    }

    /** The mean colour around a point of the small copy, one of its cells to each side */
    private static int mean(int[] in, int x, int y) {
        int step = READ / SMALL, reach = step, r = 0, g = 0, b = 0, n = 0;
        for (int v = Math.max(0, y * step - reach); v < Math.min(READ, y * step + step + reach); v++) {
            for (int u = Math.max(0, x * step - reach); u < Math.min(READ, x * step + step + reach); u++) {
                int c = in[v * READ + u];
                r += c >> 16 & 255;
                g += c >> 8 & 255;
                b += c & 255;
                n++;
            }
        }
        return 0xff000000 | r / n << 16 | g / n << 8 | b / n;
    }
}
