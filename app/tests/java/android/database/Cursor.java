package android.database;

import android.os.Bundle;

public interface Cursor extends java.io.Closeable {
    boolean moveToFirst();
    boolean moveToNext();
    int getColumnIndex(String name);
    String getString(int i);
    long getLong(int i);
    boolean isNull(int i);
    Bundle getExtras();
    void close();
}
