package dev.nxnative.android;

import android.content.*;
import android.content.pm.PackageManager;
import android.os.*;
import android.util.Log;
import java.io.IOException;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** Bound for the single game's process. The service is never started during discovery. */
public final class NpuLink implements ServiceConnection {
    public static final String PACKAGE = "dev.asterwake.support";
    private static final ComponentName SERVICE = new ComponentName(PACKAGE, PACKAGE + ".Engine");
    private static final NpuLink instance = new NpuLink();
    private final CountDownLatch connected = new CountDownLatch(1);
    private volatile IBinder engine;
    private boolean bound;
    private static native void attach();

    public enum State { READY, INSTALL, UNTRUSTED }

    public static State state(Context c) {
        PackageManager pm = c.getPackageManager();
        try {
            android.content.pm.PackageInfo info = pm.getPackageInfo(PACKAGE, 0);
            if (pm.checkSignatures(c.getPackageName(), PACKAGE) != PackageManager.SIGNATURE_MATCH)
                return State.UNTRUSTED;
            long version = info.getLongVersionCode();
            if (version < BuildConfig.NX_SUPPORT_VERSION) return State.INSTALL;
            // Never replace a newer companion with an older protocol.
            if (version != BuildConfig.NX_SUPPORT_VERSION) return State.UNTRUSTED;
            return info.applicationInfo != null && info.applicationInfo.enabled
                    && pm.getServiceInfo(SERVICE, PackageManager.MATCH_DISABLED_COMPONENTS).enabled
                    ? State.READY : State.UNTRUSTED;
        } catch (PackageManager.NameNotFoundException e) {
            return State.INSTALL;
        }
    }

    // Called off the UI thread, after device access checks. Binding and loading graphs are separate.
    public static boolean connect(Context c) {
        if (state(c) != State.READY) return false;
        try {
            synchronized (instance) {
                if (!instance.bound) {
                    // A visible-only worker was reclaimed during the first graph load in a foreground game.
                    instance.bound = c.getApplicationContext().bindService(
                            new Intent().setComponent(SERVICE), instance,
                            Context.BIND_AUTO_CREATE | Context.BIND_IMPORTANT);
                    if (!instance.bound) return false;
                }
            }
            if (!instance.connected.await(2, TimeUnit.SECONDS) || instance.engine == null) return false;
            attach();
            return true;
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        } catch (SecurityException | UnsatisfiedLinkError e) {
            Log.w("nxlaunch", "NPU service unavailable", e);
        }
        return false;
    }

    @Override public void onServiceConnected(ComponentName name, IBinder binder) {
        engine = binder;
        connected.countDown();
    }
    @Override public void onServiceDisconnected(ComponentName name) { engine = null; }
    @Override public void onBindingDied(ComponentName name) { engine = null; connected.countDown(); }
    @Override public void onNullBinding(ComponentName name) { connected.countDown(); }

    // Called from a native graph worker only. The caller takes ownership of the socket.
    private static int open() {
        IBinder remote = instance.engine;
        if (remote == null) return -1;
        Parcel request = Parcel.obtain(), reply = Parcel.obtain();
        try {
            request.writeInterfaceToken("dev.asterwake.support.v1");
            if (!remote.transact(IBinder.FIRST_CALL_TRANSACTION, request, reply, 0)) return -1;
            reply.readException();
            try (ParcelFileDescriptor fd = reply.readTypedObject(ParcelFileDescriptor.CREATOR)) {
                return fd == null ? -1 : fd.detachFd();
            }
        } catch (RemoteException | IOException | RuntimeException e) {
            Log.w("nxlaunch", "NPU session unavailable", e);
            return -1;
        } finally {
            request.recycle();
            reply.recycle();
        }
    }
}
