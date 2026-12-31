package dev.nxnative.android.library;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.Locale;

/**
 * A game's icon and name from the internet, for a game whose own data (GameMeta) has none. NetLookup has the sources and the rules for asking them. The picture is cut
 * to its middle square and kept in the app's files (net-icons/&lt;title ID&gt;.jpg, the name beside it as .name), so it is fetched once. With Settings › System's
 * switch off (Setting.ONLINE_DETAILS) nothing is asked and what was kept still shows. Runs on GameMeta's loader thread: nothing waits for it, and a game starts without it.
 */
public final class NetIcons {
    private NetIcons() {}

    private static final String TAG = "nxicons";
    private static final int EDGE = 512;
    private static final long MAX_PIXELS = 16_000_000L;
    private static volatile NetLookup lookup;

    private static File dir(Context c) { return new File(c.getFilesDir(), "net-icons"); }

    private static NetLookup lookup(Context c) {
        if (lookup == null) lookup = new NetLookup(dir(c));
        return lookup;
    }

    /**
     * The icon for titleId: the kept file, else (online) fetched and kept; null when it can't be had. Blocks, so never on the main thread.
     * ponytail: one lock for every title, so two games without icons fetch one after the other; per-title locks if many games lack icons
     */
    static synchronized Bitmap get(Context c, String titleId, boolean online) {
        String id = titleId == null ? "" : titleId.toUpperCase(Locale.ROOT);
        if (!NetLookup.isTitleId(id)) return null;
        File f = new File(dir(c), id + ".jpg");
        if (f.isFile()) {
            Bitmap b = BitmapFactory.decodeFile(f.getPath());
            if (b != null) return b;
        }
        Bitmap b = online ? lookup(c).picture(id, NetIcons::square) : null;
        if (b == null) return null;
        save(f, b);
        Log.i(TAG, "icon for " + id + " from the internet");
        return b;
    }

    /** Whether a picture that could not be had may be looked for again by now; says so once (Home's cards are then made again). Takes no lock: a fetch may hold it */
    public static boolean due() {
        NetLookup l = lookup;
        return l != null && l.due();
    }

    /** The name for titleId, as get */
    static synchronized String name(Context c, String titleId, boolean online) {
        return titleId == null ? null : lookup(c).name(titleId.toUpperCase(Locale.ROOT), online);
    }

    /** The picture's middle square, at most EDGE px; null when data is not an image or has too many pixels */
    private static Bitmap square(byte[] data) {
        BitmapFactory.Options o = new BitmapFactory.Options();
        o.inJustDecodeBounds = true;
        BitmapFactory.decodeByteArray(data, 0, data.length, o);
        if (o.outWidth <= 0 || o.outHeight <= 0 || (long) o.outWidth * o.outHeight > MAX_PIXELS) return null;
        Bitmap b = BitmapFactory.decodeByteArray(data, 0, data.length);
        if (b == null) return null;
        int s = Math.min(b.getWidth(), b.getHeight());
        Bitmap sq = Bitmap.createBitmap(b, (b.getWidth() - s) / 2, (b.getHeight() - s) / 2, s, s);
        return s > EDGE ? Bitmap.createScaledBitmap(sq, EDGE, EDGE, true) : sq;
    }

    private static void save(File f, Bitmap b) {
        File d = f.getParentFile(), tmp = new File(d, f.getName() + ".tmp");
        if (!d.isDirectory() && !d.mkdirs()) { Log.w(TAG, "cannot make " + d); return; }
        try (FileOutputStream o = new FileOutputStream(tmp)) {
            if (!b.compress(Bitmap.CompressFormat.JPEG, 90, o)) throw new IOException("the picture was not written whole");
        } catch (IOException e) {
            Log.w(TAG, "cannot keep " + f + ": " + e);   // shown this time, fetched again next start
            tmp.delete();
            return;
        }
        if (!tmp.renameTo(f)) tmp.delete();
    }
}
