package dev.nxnative.android.devices;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.NpuLink;
import dev.nxnative.android.R;

import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageInstaller;
import android.os.Build;
import android.util.Log;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.UUID;
import java.net.URL;
import javax.net.ssl.HttpsURLConnection;

/** One foreground request. The user approves the install in Android. Only build-pinned payloads are accepted. */
final class NpuInstall extends BroadcastReceiver {
    private final Context app;
    private final android.os.Handler ui = new android.os.Handler(android.os.Looper.getMainLooper());
    private NpuSetup owner;
    private Boolean result;
    private Intent confirmation;
    private int progress = -1;
    private final String action;
    private final boolean support;
    private boolean registered;
    private volatile HttpsURLConnection download;
    private volatile boolean closed;
    private volatile int session = -1;

    NpuInstall(NpuSetup owner, boolean support) {
        this.support = support;
        this.app = owner.getApplicationContext();
        this.owner = owner;
        action = app.getPackageName() + ".NPU_INSTALL." + UUID.randomUUID();
    }

    private boolean available(Context c) {
        if (support) return !BuildConfig.NX_SUPPORT_SHA256.isEmpty() && NpuLink.state(c) == NpuLink.State.INSTALL;
        return !BuildConfig.NX_NPU_KIT_SHA256.isEmpty() && NpuHelper.usesKit(c)
                && NpuHelper.kitIssue(c) == R.string.npu_absent;
    }

    void start() {
        IntentFilter filter = new IntentFilter(action);
        try {
            if (Build.VERSION.SDK_INT >= 33) app.registerReceiver(this, filter, Context.RECEIVER_NOT_EXPORTED);
            else app.registerReceiver(this, filter);
            registered = true;
            new Thread(this::write, "nx-helper-install").start();
        } catch (SecurityException e) {
            Log.w("nxlaunch", "NPU installer registration blocked", e);
            complete(false);
        }
    }

    private InputStream source() throws IOException {
        if (!support) return app.getAssets().open("npu/helper.apk");
        if (BuildConfig.NX_SUPPORT_URL.isEmpty()) return app.getAssets().open("npu/support.apk");
        URL url = new URL(BuildConfig.NX_SUPPORT_URL);
        for (int i = 0; i < 4 && !closed; i++) {
            if (!"https".equals(url.getProtocol())) throw new IOException("HTTPS required");
            HttpsURLConnection c = (HttpsURLConnection) url.openConnection();
            download = c;
            c.setInstanceFollowRedirects(false);
            c.setConnectTimeout(10000);
            c.setReadTimeout(20000);
            c.setRequestProperty("Accept-Encoding", "identity");
            int code = c.getResponseCode();
            if (code == 200) return c.getInputStream();
            String next = c.getHeaderField("Location");
            c.disconnect();
            if (code < 300 || code >= 400 || next == null) break;
            url = new URL(url, next);
        }
        throw new IOException("Download unavailable");
    }

    private void write() {
        try {
            PackageInstaller pi = app.getPackageManager().getPackageInstaller();
            if (closed || !available(app) || !app.getPackageManager().canRequestPackageInstalls())
                throw new IOException("Helper install unavailable");
            PackageInstaller.SessionParams params = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
            params.setAppPackageName(support ? NpuLink.PACKAGE : NpuPolicy.KIT);
            if (support) params.setSize(BuildConfig.NX_SUPPORT_SIZE);
            params.setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_REQUIRED);
            session = pi.createSession(params);
            if (closed) { pi.abandonSession(session); return; }
            try (PackageInstaller.Session s = pi.openSession(session)) {
                MessageDigest hash = MessageDigest.getInstance("SHA-256");
                long total = 0;
                int percent = -1;
                try (InputStream in = source();
                     OutputStream out = s.openWrite("base.apk", 0, -1)) {
                    byte[] b = new byte[65536];
                    for (int n; (n = in.read(b)) > 0;) {
                        if (closed) throw new IOException("Cancelled");
                        total += n;
                        if (support) {
                            if (total > BuildConfig.NX_SUPPORT_SIZE) throw new IOException("Size mismatch");
                            int now = (int) (100L * total / BuildConfig.NX_SUPPORT_SIZE);
                            if (now != percent) {
                                percent = now;
                                ui.post(() -> {
                                    progress = now;
                                    if (!closed && owner != null) owner.progress(now);
                                });
                            }
                        }
                        hash.update(b, 0, n);
                        out.write(b, 0, n);
                    }
                    s.fsync(out);
                }
                StringBuilder hex = new StringBuilder();
                for (byte b : hash.digest()) hex.append(Integer.toHexString(256 + (b & 255)).substring(1));
                String expected = support ? BuildConfig.NX_SUPPORT_SHA256 : BuildConfig.NX_NPU_KIT_SHA256;
                if (closed || (support && total != BuildConfig.NX_SUPPORT_SIZE) ||
                        !expected.contentEquals(hex) || !available(app))
                    throw new IOException("Helper package changed");
                Intent callback = new Intent(action).setPackage(app.getPackageName());
                PendingIntent result = PendingIntent.getBroadcast(app, session, callback,
                        PendingIntent.FLAG_MUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
                s.commit(result.getIntentSender());
            }
        } catch (IOException | NoSuchAlgorithmException | RuntimeException e) {
            Log.w("nxlaunch", "NPU helper install", e);
            ui.post(() -> complete(false));
        } finally {
            if (download != null) download.disconnect();
        }
    }

    @Override public void onReceive(Context c, Intent i) {
        if (closed || !action.equals(i.getAction()) || session < 0 ||
                session != i.getIntExtra(PackageInstaller.EXTRA_SESSION_ID, -1)) return;
        int status = i.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
            @SuppressWarnings("deprecation")
            Intent prompt = Build.VERSION.SDK_INT >= 33 ? i.getParcelableExtra(Intent.EXTRA_INTENT, Intent.class)
                    : (Intent)i.getParcelableExtra(Intent.EXTRA_INTENT);
            if (prompt == null) complete(false);
            else {
                confirmation = prompt;
                if (owner != null) resume();
            }
        } else {
            session = -1;
            complete(status == PackageInstaller.STATUS_SUCCESS);
        }
    }

    // All UI state, including a pending Android confirmation, belongs to the
    // retained request. Background I/O uses only the application context.
    void attach(NpuSetup activity) {
        owner = activity;
        if (activity == null) return;
        if (result != null) activity.installed(result);
        else if (progress >= 0) activity.progress(progress);
    }

    void resume() {
        if (confirmation != null && owner != null && owner.resumed()) {
            Intent prompt = confirmation;
            confirmation = null;
            owner.confirmInstall(prompt);
        }
    }

    private void complete(boolean success) {
        if (closed) return;
        result = success;
        confirmation = null;
        if (owner != null) owner.installed(success);
    }

    void close() {
        if (closed) return;
        closed = true;
        owner = null;
        if (registered) app.unregisterReceiver(this);
        if (session >= 0) {
            try { app.getPackageManager().getPackageInstaller().abandonSession(session); }
            catch (RuntimeException e) { Log.w("nxlaunch", "Installer session already closed", e); }
        }
    }
}
