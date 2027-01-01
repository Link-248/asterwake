package android.content.pm;

import android.content.IntentSender;
import java.io.*;
import java.util.*;

/** Keep a staged session across close and reopen, until commit or abandonment. */
public class PackageInstaller {
    public static final String EXTRA_SESSION_ID = "android.content.pm.extra.SESSION_ID", EXTRA_STATUS = "android.content.pm.extra.STATUS";
    public static final int STATUS_FAILURE = 1, STATUS_FAILURE_ABORTED = 3, STATUS_PENDING_USER_ACTION = -1;
    public static class SessionParams {
        String pkg;
        long bytes;
        int action;
        public SessionParams(int mode) { assert mode == 1; }
        public void setAppPackageName(String name) { pkg = name; }
        public void setRequireUserAction(int value) { action = value; }
        public void setSize(long n) { bytes = n; }
    }
    public record SessionInfo(int id, String name, boolean active) {
        public int getSessionId() { return id; }
        public String getAppPackageName() { return name; }
        public boolean isActive() { return active; }
    }

    public final List<SessionInfo> sessions = new ArrayList<>();
    public final Set<Integer> abandoned = new HashSet<>();
    public String fail;
    public int next, committed;
    public Runnable duringCopy;
    public final ByteArrayOutputStream bytes = new ByteArrayOutputStream();
    private SessionParams params;
    private boolean synced;
    public List<SessionInfo> getMySessions() { return List.copyOf(sessions); }
    public void abandonSession(int id) { abandoned.add(id); sessions.removeIf(s -> s.id == id); }
    public int createSession(SessionParams sp) throws IOException {
        if ("space".equals(fail)) throw new IOException("no space");
        params = sp;
        bytes.reset();
        synced = false;
        sessions.add(new SessionInfo(++next, sp.pkg, false));
        return next;
    }
    public Session openSession(int id) { assert id == next && !abandoned.contains(id); return new Session(); }
    public class Session implements AutoCloseable {
        public OutputStream openWrite(String name, long offset, long n) throws IOException {
            assert "base.apk".equals(name) && offset == 0 && n == params.bytes;
            assert Thread.currentThread().getName().equals("nx-update-install");
            if (duringCopy != null) duringCopy.run();
            if ("write".equals(fail)) throw new IOException("copy failed");
            return bytes;
        }
        public void fsync(OutputStream out) { assert out == bytes && bytes.size() == params.bytes; synced = true; }
        public void close() {}
        public void commit(IntentSender sender) {
            assert synced && sender.request() == next && params.action == 1 && "test".equals(params.pkg);
            if ("commit".equals(fail)) throw new IllegalStateException("commit");
            committed = next;
        }
    }
}
