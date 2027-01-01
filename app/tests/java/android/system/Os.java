package android.system;

import java.io.FileDescriptor;
import java.util.concurrent.*;

public class Os {
    public static StructStat fstat(FileDescriptor fd) { return new StructStat(); }
    public static int fail, error, open;
    public static FileDescriptor open(String name, int flags, int mode) throws ErrnoException {
        if (fail == 1) throw new ErrnoException(error);
        open++;
        return new FileDescriptor();
    }
    public static void fsync(FileDescriptor fd) throws ErrnoException { if (fail == 2) throw new ErrnoException(error); }
    public static void close(FileDescriptor fd) { open--; }

    public static String buildTag;
    public static String getenv(String name) { return name.equals("NX_BUILD_TAG") ? buildTag : null; }
    public static final BlockingQueue<FileDescriptor> decoders = new LinkedBlockingQueue<>();
    public static FileDescriptor dup2(FileDescriptor fd, int to) throws InterruptedException {
        if (to != 2) throw new AssertionError(to);
        // The decoder process stays alive until its Binder dies. Never redirect the JVM's stderr.
        decoders.add(fd);
        new CountDownLatch(1).await();
        throw new AssertionError();
    }
}
