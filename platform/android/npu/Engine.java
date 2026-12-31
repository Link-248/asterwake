// SPDX-License-Identifier: GPL-3.0-or-later
package dev.asterwake.support;

import android.app.Service;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.os.RemoteException;
import android.util.Log;
import java.io.*;
import java.util.concurrent.Semaphore;

// Only a signed sibling can request a session. There is no file or network interface.
public final class Engine extends Service {
    private static native void serve(int socket, String root);
    private final Semaphore slots = new Semaphore(2); // one per render tier
    private File payload;

    @Override public IBinder onBind(Intent intent) { return binder; }

    private final Binder binder = new Binder() {
        @Override protected boolean onTransact(int code, Parcel data, Parcel reply, int flags)
                throws RemoteException {
            if (code != FIRST_CALL_TRANSACTION) return super.onTransact(code, data, reply, flags);
            data.enforceInterface("dev.asterwake.support.v1");
            if (getPackageManager().checkSignatures(getCallingUid(), Process.myUid()) != PackageManager.SIGNATURE_MATCH)
                throw new SecurityException();
            if (reply == null || !slots.tryAcquire()) return false;
            ParcelFileDescriptor server = null;
            try {
                ParcelFileDescriptor[] pair = ParcelFileDescriptor.createSocketPair();
                server = pair[0];
                try (ParcelFileDescriptor client = pair[1]) {
                    reply.writeNoException();
                    reply.writeTypedObject(client, 0);
                }
                new Thread(() -> runGraph(pair[0]), "npu-graph").start();
                return true;
            } catch (IOException | RuntimeException ex) {
                slots.release();
                if (server != null) try { server.close(); } catch (IOException ignored) {}
                Log.w("Support", "Cannot open session", ex);
                return false;
            }
        }
    };

    private void runGraph(ParcelFileDescriptor socket) {
        try (ParcelFileDescriptor fd = socket) {
            serve(fd.getFd(), prepare().getPath());
        } catch (IOException | LinkageError | RuntimeException ex) {
            Log.w("Support", "Graph unavailable", ex);
        } finally {
            slots.release();
        }
    }

    private synchronized File prepare() throws IOException {
        if (payload != null) return payload;
        System.loadLibrary("support");
        File root = new File(getNoBackupFilesDir(), "graphs-" + android.os.Build.FINGERPRINT.hashCode()
                + "-" + new File(getPackageCodePath()).lastModified());
        File ready = new File(root, ".ready");
        if (!ready.isFile()) {
            for (String folder : getAssets().list("fsr4")) {
                File dir = new File(root, folder);
                if (!dir.mkdirs() && !dir.isDirectory()) throw new IOException(folder);
                for (String name : getAssets().list("fsr4/" + folder)) {
                    try (InputStream in = getAssets().open("fsr4/" + folder + "/" + name);
                         OutputStream out = new FileOutputStream(new File(dir, name))) {
                        in.transferTo(out);
                    }
                }
            }
            if (!ready.createNewFile()) throw new IOException("Incomplete NPU setup");
        }
        return payload = root;
    }
}
