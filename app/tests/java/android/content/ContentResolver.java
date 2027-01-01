package android.content;

import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import java.io.*;
import java.util.*;

/** A tree of documents with independent reported lengths, provider errors and streams. */
public class ContentResolver {
    public android.os.ParcelFileDescriptor openFileDescriptor(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode) || !files.containsKey(uri.toString())) throw new FileNotFoundException(uri.toString());
        return new android.os.ParcelFileDescriptor();
    }
    public record Entry(String id, String name, String mime, Long bytes) {}
    public final Map<String,List<Entry>> children = new HashMap<>();
    public final Map<String,byte[]> files = new HashMap<>();
    public final List<Uri> released = new ArrayList<>();
    public final Bundle extras = new Bundle();
    public boolean omitSize;
    public final ByteArrayOutputStream output = new ByteArrayOutputStream();
    public OutputStream openOutputStream(Uri uri) { return output; }
    public OutputStream openOutputStream(Uri uri, String mode) { return output; }
    public InputStream openInputStream(Uri uri) throws FileNotFoundException {
        byte[] data = files.get(uri.getLastPathSegment());
        if (data == null) throw new FileNotFoundException(uri.toString());
        return new ByteArrayInputStream(data);
    }
    public void releasePersistableUriPermission(Uri uri, int mode) { released.add(uri); }
    public Cursor query(Uri uri, String[] columns, String where, String[] args, String order) {
        String id = uri.getLastPathSegment();
        List<Entry> rows = uri.getPath().contains("/children/") ? children.get(id)
                : List.of(new Entry(id, id, "", null));
        if (rows == null) return null;
        return new Cursor() {
            int row = -1;
            public boolean moveToFirst() { row = -1; return moveToNext(); }
            public boolean moveToNext() { return ++row < rows.size(); }
            public int getColumnIndex(String key) { return omitSize && key.equals("_size") ? -1 : Arrays.asList(columns).indexOf(key); }
            public String getString(int i) {
                Entry e = rows.get(row);
                return switch (columns[i]) {
                    case "document_id" -> e.id;
                    case "_display_name" -> e.name;
                    case "mime_type" -> e.mime;
                    default -> throw new AssertionError(columns[i]);
                };
            }
            public boolean isNull(int i) { return columns[i].equals("_size") && rows.get(row).bytes == null; }
            public long getLong(int i) { return rows.get(row).bytes; }
            public Bundle getExtras() { return extras; }
            public void close() {}
        };
    }
}
