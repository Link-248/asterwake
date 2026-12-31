package dev.nxnative.android.library;

import dev.nxnative.android.base.App;
import dev.nxnative.android.ui.Ui;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.util.LruCache;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;

/**
 * A game's own cover picture, chosen by the player (Game page › Cover image): the picture they picked, cropped to the tile's square on the crop screen
 * (CropActivity) and kept downscaled (at most {@link #MAX} px) as a JPEG in the app's private files, one per game id (GameOrder: title ID and pack). Nothing is
 * written into the game's dump, pack or save folders, and the picked picture is read once, by the crop screen. Every place that draws a game's art asks {@link #show}
 * (Home's tile, the game's page); a game without a cover keeps its own icon (GameMeta). Deleting a game's entry calls {@link #delete}.
 */
public final class Covers {
    private Covers() {}

    /** The longest side of a kept cover, in pixels */
    public static final int MAX = 1024;
    /** Longest side a cover is decoded at for a tile (a tile is at most about 600 px on the screen) */
    private static final int TILE_PX = 640;

    private static final LruCache<String, Bitmap> cache = new LruCache<>(6);

    /** The file name for a game id: letters and digits of the id and a hash of it, so two ids never share a file and the name is always a legal one */
    static String key(String id) {
        String clean = id.replaceAll("[^A-Za-z0-9]", "_");
        if (clean.length() > 40) clean = clean.substring(0, 40);
        return clean + "-" + Integer.toHexString(id.hashCode()) + ".jpg";
    }

    private static File dir(Context c) { return new File(c.getFilesDir(), "covers"); }
    private static File file(Context c, String id) { return new File(dir(c), key(id)); }

    public static boolean has(Context c, Game g) { return file(c, g.orderId()).isFile(); }

    /** Removes a game's cover (nothing if it has none). For the code that removes a game's entry from Home */
    public static void delete(Context c, String id) {
        File f = file(c, id);
        if (f.exists() && !f.delete()) f.deleteOnExit();
        synchronized (cache) { cache.evictAll(); }
    }

    public static void delete(Context c, Game g) { delete(c, g.orderId()); }

    /** The game's picture for the entry that takes its card (Game.carry); one that has its own keeps it */
    static void carry(Context c, Game from, Game to) {
        if (!has(c, from) || has(c, to)) return;
        try { java.nio.file.Files.copy(file(c, from.orderId()).toPath(), file(c, to.orderId()).toPath()); }
        catch (java.io.IOException e) { android.util.Log.w("nxnative", "cover not carried to " + to.gameDir + ": " + e); }
    }

    /** As delete(Context, id) with the app's own context: for Remove game, which has the game's orderId() at hand */
    public static void delete(String id) { delete(App.context, id); }

    /** Keeps the cropped picture as the game's cover; false if it could not be written (the old cover stays) */
    public static boolean save(Context c, String id, Bitmap b) {
        File d = dir(c);
        if (!d.isDirectory() && !d.mkdirs()) return false;
        File tmp = new File(d, key(id) + ".tmp");
        try (FileOutputStream o = new FileOutputStream(tmp)) {
            if (!b.compress(Bitmap.CompressFormat.JPEG, 90, o)) return false;
        } catch (IOException e) {
            return false;
        }
        File f = file(c, id);
        if (!tmp.renameTo(f)) { tmp.delete(); return false; }
        synchronized (cache) { cache.evictAll(); }
        return true;
    }

    /** The cover, decoded for a tile (cached), or null when the game has none or the file is unreadable */
    public static Bitmap bitmap(Context c, Game g) {
        File f = file(c, g.orderId());
        if (!f.isFile()) return null;
        String k = f.getPath() + ":" + f.lastModified() + ":" + f.length();
        synchronized (cache) { Bitmap b = cache.get(k); if (b != null) return b; }
        BitmapFactory.Options o = new BitmapFactory.Options();
        o.inJustDecodeBounds = true;
        BitmapFactory.decodeFile(f.getPath(), o);
        int n = 1;
        while (Math.max(o.outWidth, o.outHeight) / (n * 2) >= TILE_PX) n *= 2;
        o = new BitmapFactory.Options();
        o.inSampleSize = n;
        Bitmap b = Ui.whole(BitmapFactory.decodeFile(f.getPath(), o));
        if (b != null) synchronized (cache) { cache.put(k, b); }
        return b;
    }

    /** Puts the game's cover on a tile made by Ui.tile; false (the tile is left as it is) when it has none. The callers skip the game's own icon when this says true */
    public static boolean show(TextView tile, Game g) {
        Bitmap b = bitmap(tile.getContext(), g);
        if (b == null) return false;
        Ui.tileIcon(tile, b);
        return true;
    }
}
