package dev.nxnative.android.saves;

import dev.nxnative.android.library.Users;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.util.AtomicFile;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;

public final class UserImages {
    static final int SIDE = 256;
    private static final int JPEG_MAX = 128 * 1024;

    private UserImages() {}

    private static File dir(Context c) { return new File(c.getFilesDir(), "users"); }
    private static File jpeg(Context c, String uid) { return new File(dir(c), uid + ".jpg"); }
    private static File legacy(Context c, String uid) { return new File(dir(c), uid + ".png"); }

    static Bitmap photo(Context c, String uid) {
        File f = jpeg(c, uid);
        if (!f.isFile()) f = legacy(c, uid);
        return f.isFile() ? BitmapFactory.decodeFile(f.getPath()) : null;
    }

    static void remove(Context c, String uid) {
        new AtomicFile(jpeg(c, uid)).delete();
        legacy(c, uid).delete();
    }

    static boolean save(Context c, String uid, Bitmap source, Rect crop) {
        Bitmap square = Bitmap.createBitmap(SIDE, SIDE, Bitmap.Config.ARGB_8888);
        try {
            square.eraseColor(Color.WHITE);
            new Canvas(square).drawBitmap(source, crop, new Rect(0, 0, SIDE, SIDE), new Paint(Paint.FILTER_BITMAP_FLAG));
            AtomicFile file = new AtomicFile(jpeg(c, uid));
            FileOutputStream out = null;
            try {
                out = file.startWrite();
                if (!square.compress(Bitmap.CompressFormat.JPEG, 90, out) || out.getChannel().size() > JPEG_MAX) {
                    file.failWrite(out);
                    return false;
                }
                file.finishWrite(out);
                return true;
            } catch (IOException e) {
                if (out != null) file.failWrite(out);
                return false;
            }
        } finally {
            square.recycle();
        }
    }

    public static String env(Context c) {
        boolean any = false;
        for (Users.User user : Users.list(c)) {
            File f = jpeg(c, user.uid);
            if (!f.isFile() && legacy(c, user.uid).isFile()) {
                Bitmap old = BitmapFactory.decodeFile(legacy(c, user.uid).getPath());
                if (old != null) {
                    try { save(c, user.uid, old, null); }
                    finally { old.recycle(); }
                }
            }
            any |= f.isFile();
        }
        return any ? "DM_USER_IMAGES=" + dir(c).getAbsolutePath() : null;
    }
}
