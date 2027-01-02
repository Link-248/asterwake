package android.net;

import android.os.*;
import java.io.File;

public record Uri(String value) implements Parcelable {
    public static Uri parse(String s) { return new Uri(s); }
    public static Uri fromFile(File file) { return parse(file.toURI().toString()); }
    public String getPath() { return java.net.URI.create(value).getPath(); }
    public String getHost() { return java.net.URI.create(value).getHost(); }
    public String getScheme() { return java.net.URI.create(value).getScheme(); }
    public String getLastPathSegment() { return new File(getPath()).getName(); }
    public String toString() { return value; }
    public int describeContents() { return 0; }
    public void writeToParcel(Parcel p, int flags) { throw new AssertionError(); }
}
