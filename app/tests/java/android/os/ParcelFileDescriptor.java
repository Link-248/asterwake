package android.os;

import java.io.FileDescriptor;

public class ParcelFileDescriptor implements Parcelable, AutoCloseable {
    public static ParcelFileDescriptor fromFd(int fd) { return new ParcelFileDescriptor(); }
    public FileDescriptor getFileDescriptor() { return new FileDescriptor(); }
    public void close() {}
    public int describeContents() { return 0; }
    public void writeToParcel(Parcel p, int flags) { throw new UnsupportedOperationException(); }
}
