package android.os;

public class ResultReceiver implements Parcelable {
    public ResultReceiver(Handler handler) {}
    protected void onReceiveResult(int code, Bundle data) {}
    public void send(int code, Bundle data) { onReceiveResult(code, data); }
    public int describeContents() { return 0; }
    public void writeToParcel(Parcel p, int flags) { throw new UnsupportedOperationException(); }
}
