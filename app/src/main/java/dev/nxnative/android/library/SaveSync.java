package dev.nxnative.android.library;

import android.system.Os;
import android.system.OsConstants;

/** Directory sync policy for Android storage providers. */
public final class SaveSync {
    private SaveSync() {}

    public static SaveStore.FolderSync android() {
        // As in swap_tree.h, some storage refuses directory sync even when all the files were synced.
        java.util.concurrent.atomic.AtomicBoolean warned = new java.util.concurrent.atomic.AtomicBoolean();
        return dir -> {
            try {
                java.io.FileDescriptor fd = Os.open(dir.getPath(), OsConstants.O_RDONLY | OsConstants.O_CLOEXEC, 0);
                try { Os.fsync(fd); } finally { Os.close(fd); }
            } catch (android.system.ErrnoException e) {
                int n = e.errno;   // ENOTSUP is EOPNOTSUPP on Android
                if (n != OsConstants.EINVAL && n != OsConstants.EOPNOTSUPP && n != OsConstants.EROFS
                        && n != OsConstants.ENOSYS && n != OsConstants.EACCES && n != OsConstants.EPERM) throw new java.io.IOException("cannot sync " + dir + " (" + e.getMessage() + ")", e);
                if (!warned.getAndSet(true)) android.util.Log.w("SaveStore", "Storage cannot sync folders, continuing with files synced", e);
            }
        };
    }
}
