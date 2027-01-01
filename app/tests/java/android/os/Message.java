package android.os;

public class Message {
    public int what, arg1, sendingUid = Process.myUid();
    public Messenger replyTo;
    private Bundle data;
    public static Message obtain(Handler h, int what) { Message m = new Message(); m.what = what; return m; }
    public Bundle getData() { return data; }
    public void setData(Bundle b) { data = b; }
}
