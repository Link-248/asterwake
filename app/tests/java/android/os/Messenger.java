package android.os;

public class Messenger implements Parcelable {
    public static class Endpoint implements IBinder {
        private DeathRecipient recipient;
        private boolean dead;
        public synchronized void linkToDeath(DeathRecipient r, int flags) throws RemoteException {
            if (dead) throw new RemoteException();
            recipient = r;
        }
        public synchronized boolean isBinderAlive() { return !dead; }
        public synchronized void die() {
            dead = true;
            if (recipient != null) recipient.binderDied();
        }
        public void send(Message m) throws RemoteException { throw new AssertionError(m.what); }
    }
    private final IBinder binder;
    public Messenger(IBinder b) { binder = b; }
    public Messenger(Handler h) {
        binder = new Endpoint() {
            public void send(Message m) { Looper.main.execute(() -> h.callback.handleMessage(m)); }
        };
    }
    public IBinder getBinder() { return binder; }
    public static java.util.function.Consumer<Message> sent = m -> {};
    public void send(Message m) throws RemoteException { sent.accept(m); binder.send(m); }
    public boolean equals(Object other) { return other instanceof Messenger m && m.binder == binder; }
    public int hashCode() { return binder.hashCode(); }
    public int describeContents() { return 0; }
    public void writeToParcel(Parcel p, int flags) { throw new UnsupportedOperationException(); }
}
