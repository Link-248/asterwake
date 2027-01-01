package android.os;

public interface IBinder {
    interface DeathRecipient { void binderDied(); }
    void linkToDeath(DeathRecipient listener, int flags) throws RemoteException;
    boolean isBinderAlive();
    void send(Message m) throws RemoteException;
}
