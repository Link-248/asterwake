package dev.nxnative.android.library;

import java.io.File;
import java.io.IOException;

/** The persistent play reservation gives a waiting game priority over another optional compiler run.
 * Both native writers hold the cache lock until their process exits. An abandoned reservation also
 * disappears with its process, including a game killed before it acquired the writer lock. */
public final class GpuCacheLease implements AutoCloseable {
    private final File scope;
    private SaveStore.Lock reservation, writer;

    public GpuCacheLease(File scope) { this.scope = scope; }

    /** Keep the lock files outside the purgeable GPU cache, so eviction cannot replace a locked inode. */
    public static File scope(File privateDir, String title, String build) {
        return new File(new File(new File(privateDir, "gpu-leases"), title), build == null ? "packaged" : build);
    }

    public static File cacheDirectory(File files, String title, String build) {
        File base = new File(files, "temp/" + title);
        return build == null ? base : new File(base, build);
    }

    private static File priority(File scope) { return new File(scope.getPath() + "-play"); }

    public static boolean playRequested(File scope) { return SaveStore.inUse(priority(scope)); }

    /** Each attempt is nonblocking so the waiting game's activity can still receive input. */
    public boolean tryPlay() throws IOException {
        if (reservation == null) {
            java.nio.file.Files.createDirectories(scope.getParentFile().toPath());
            reservation = SaveStore.tryLock(priority(scope));
        }
        if (reservation == null) return false;
        if (writer == null) writer = SaveStore.tryLock(scope);
        return writer != null;
    }

    public static SaveStore.Lock tryCompiler(File scope) throws IOException {
        java.nio.file.Files.createDirectories(scope.getParentFile().toPath());
        if (playRequested(scope)) return null;
        SaveStore.Lock lock = SaveStore.tryLock(scope);
        if (lock != null && playRequested(scope)) {
            lock.close();
            return null;
        }
        return lock;
    }

    @Override public void close() {
        if (writer != null) { writer.close(); writer = null; }
        if (reservation != null) { reservation.close(); reservation = null; }
    }
}
