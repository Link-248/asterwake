package dev.nxnative.android.formats;

import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.MediaStore;

import java.io.File;

/** A Storage Access Framework tree (or document) URI → the /storage path the host can open (All files access lets it read there). */
public final class PathUtil {
    private PathUtil() {}

    /** null when the tree is not on a local volume (a cloud provider, say). */
    public static String treeToPath(Uri tree) {
        String id;
        try {
            id = DocumentsContract.getTreeDocumentId(tree);
        } catch (IllegalArgumentException e) {
            return null;
        }
        return idToPath(id);
    }

    /** A picked document (ACTION_OPEN_DOCUMENT: a .nup) → its path; null when it is not on a local volume or its provider gives no path (Recent, a MediaStore number) */
    public static String documentToPath(Uri doc) {
        String id;
        try {
            id = DocumentsContract.getDocumentId(doc);
        } catch (IllegalArgumentException e) {
            return null;
        }
        return idToPath(id);
    }

    /**
     * A picked document that documentToPath cannot name (Downloads or Recent: a MediaStore number) → its path from MediaStore's DATA column, which All files access
     * lets the app read; null when MediaStore does not know it (a cloud provider) or the picker's grant has ended
     */
    public static String mediaPath(Context c, Uri doc) {
        try {
            Uri m = MediaStore.getMediaUri(c, doc);
            if (m == null) return null;
            try (Cursor k = c.getContentResolver().query(m, new String[] {MediaStore.MediaColumns.DATA}, null, null, null)) {
                return k != null && k.moveToFirst() ? k.getString(0) : null;
            }
        } catch (RuntimeException e) {
            return null;
        }
    }

    private static String idToPath(String id) {
        if (id == null) return null;
        if (id.startsWith("raw:")) return id.substring(4);   // the Downloads provider's direct paths
        if (id.startsWith("msf:")) {   // MediaStore ids: some devices put a path after the prefix
            String rest = id.substring(4);
            return rest.startsWith("/") ? rest : null;
        }
        int colon = id.indexOf(':');
        if (colon < 0) return null;
        String volume = id.substring(0, colon), rel = id.substring(colon + 1);
        String root;
        if (volume.equals("primary")) root = Environment.getExternalStorageDirectory().getAbsolutePath();
        else {   // an SD card or USB drive: its volume ID names its mount
            root = null;
            for (String p : new String[] {"/storage/" + volume, "/mnt/media_rw/" + volume}) if (new File(p).isDirectory()) { root = p; break; }
            if (root == null) return null;
        }
        return Frontend.volumePath(root, rel);   // relative to the volume, or (some pickers) the whole path
    }
}
