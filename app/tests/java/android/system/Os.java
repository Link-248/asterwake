package android.system;

import java.io.FileDescriptor;
import java.util.concurrent.*;

public class Os {
    public static String getenv(String name) { return null; }
    public static final BlockingQueue<FileDescriptor> decoders = new LinkedBlockingQueue<>();
    public static FileDescriptor dup2(FileDescriptor fd, int to) throws InterruptedException {
        if (to != 2) throw new AssertionError(to);
        // The decoder process stays alive until its Binder dies. Never redirect the JVM's stderr.
        decoders.add(fd);
        new CountDownLatch(1).await();
        throw new AssertionError();
    }
}
