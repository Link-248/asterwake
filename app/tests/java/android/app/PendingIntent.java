package android.app;

import android.content.*;

public class PendingIntent {
    private final IntentSender sender;
    private PendingIntent(int id, Intent intent) { sender = new IntentSender(id, intent); }
    public static PendingIntent getBroadcast(Context c, int id, Intent intent, int flags) {
        assert (flags & 0x02000000) != 0 && c.getPackageName().equals(intent.pkg);
        return new PendingIntent(id, intent);
    }
    public IntentSender getIntentSender() { return sender; }
}
