package android.provider;

import android.net.Uri;

public class DocumentsContract {
    public static String getTreeDocumentId(Uri uri) { return uri.getLastPathSegment(); }
    public static Uri buildDocumentUriUsingTree(Uri tree, String id) { return Uri.parse(tree + "/" + id); }
    public static Uri buildChildDocumentsUriUsingTree(Uri tree, String id) { return Uri.parse(tree + "/children/" + id); }
}
