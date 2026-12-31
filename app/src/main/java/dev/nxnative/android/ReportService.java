package dev.nxnative.android;

import dev.nxnative.android.updates.ExitWatch;
import dev.nxnative.android.updates.ReportData;
import dev.nxnative.android.updates.ReportEvidence;
import dev.nxnative.android.updates.ReportQueue;
import dev.nxnative.android.updates.Reports;

import android.app.job.JobInfo;
import android.app.job.JobParameters;
import android.app.job.JobScheduler;
import android.app.job.JobService;
import android.content.ComponentName;
import android.content.Context;
import android.os.Handler;
import android.os.Looper;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.URL;
import java.nio.file.Files;
import java.util.Collections;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

import javax.net.ssl.HttpsURLConnection;

/** Android runs this in the launcher process only when a network is available. */
public final class ReportService extends JobService {
    private static final int JOB = 204;
    private static final ExecutorService UPLOAD = Executors.newSingleThreadExecutor();
    private static ReportQueue queue;
    private volatile JobParameters running;

    public static synchronized ReportQueue queue(Context c) {
        if (queue == null) {
            String host = BuildConfig.NX_REPORT_URL.replace("https://", "").replace("/", "");
            queue = new ReportQueue(new File(c.getNoBackupFilesDir(), "reports/" + host));
        }
        return queue;
    }

    public static void resume(Context c) {
        if (!Reports.enabled()) return;
        Context app = c.getApplicationContext();
        UPLOAD.execute(() -> schedule(app, 0));
    }

    // Use the other slot after jobFinished so an immediate retry cannot replace a finishing job.
    private static void schedule(Context c, int finished) {
        ReportQueue q = queue(c);
        if (q.pending().length == 0) return;
        JobScheduler scheduler = c.getSystemService(JobScheduler.class);
        int next = finished == JOB ? JOB + 1 : JOB;
        if (scheduler == null) return;
        try {
            if (scheduler.getPendingJob(next) != null || finished == 0 && scheduler.getPendingJob(JOB + 1) != null) return;
            long delay = q.delay(System.currentTimeMillis());
            JobInfo job = new JobInfo.Builder(next, new ComponentName(c, ReportService.class))
                    .setRequiredNetworkType(JobInfo.NETWORK_TYPE_ANY).setMinimumLatency(delay).build();
            scheduler.schedule(job);
        } catch (IllegalStateException | SecurityException ignored) {
            // Quotas or device restrictions can prevent scheduling. Keep the queue for the next launch.
        }
    }

    public static void automatic(Context context, File log, Map<String, String> record, ExitWatch.End end) {
        if (!Reports.enabled() || end == null || log == null
                || !ReportEvidence.automaticCandidate(record, end.reason, end.status, end.desc)) return;
        Context c = context.getApplicationContext();
        new Thread(() -> {
            try {
                long started = Long.parseLong(record.get("start"));
                if (!queue(c).optedIn(started)) return;
                ReportData data = Reports.game(c, log, record, end, ReportEvidence.Source.AUTOMATIC);
                queue(c).add(data.id, data.encode("", Collections.emptyList()), true, started);
                resume(c);
            } catch (IOException | JSONException | RuntimeException ignored) {
                // An unreadable or missing log never prevents the normal crash notice.
            }
        }, "crash-report").start();
    }

    @Override public boolean onStartJob(JobParameters params) {
        if (!Reports.enabled() || running != null) return false;
        running = params;
        UPLOAD.execute(() -> {
            ReportQueue q = queue(this);
            boolean reschedule = false;
            try {
                if (q.delay(System.currentTimeMillis()) == 0) {
                    for (File file : q.pending()) {
                        if (running != params) return;
                        if (!file.exists()) continue;
                        if (ReportQueue.automatic(file) && !q.optedIn(file.lastModified())) {
                            Files.deleteIfExists(file.toPath());
                            continue;
                        }
                        if (!send(q, file, params)) break;
                    }
                }
            } catch (IOException | RuntimeException e) {
                try { q.defer(System.currentTimeMillis(), null); }
                catch (IOException ignored) { reschedule = true; }
            } finally {
                boolean retry = reschedule;
                new Handler(Looper.getMainLooper()).post(() -> {
                    if (running != params) return;
                    running = null;
                    jobFinished(params, retry);
                    if (!retry) UPLOAD.execute(() -> schedule(this, params.getJobId()));
                });
            }
        });
        return true;
    }

    @Override public boolean onStopJob(JobParameters params) {
        if (running == null || running.getJobId() != params.getJobId()) return false;
        running = null;
        return true;
    }

    private boolean send(ReportQueue q, File file, JobParameters params) throws IOException {
        if (file.length() > ReportQueue.MAX_BYTES || file.length() == 0) {
            q.finish(file, false);
            return true;
        }
        byte[] body = Files.readAllBytes(file.toPath());
        HttpsURLConnection conn = (HttpsURLConnection) new URL(BuildConfig.NX_REPORT_URL).openConnection();
        try {
            conn.setInstanceFollowRedirects(false);
            conn.setConnectTimeout(15000);
            conn.setReadTimeout(90000);
            conn.setRequestMethod("POST");
            conn.setRequestProperty("Content-Type", "application/json");
            conn.setFixedLengthStreamingMode(body.length);
            conn.setDoOutput(true);
            if (running != params || !file.isFile()) return false;
            try (OutputStream out = conn.getOutputStream()) {
                if (running != params || !q.writeIfPending(file, body, out)) return false;
            } catch (IOException e) {
                // Closing a cancelled fixed-length request can fail with an incomplete body.
                if (running != params || !file.isFile()) return false;
                throw e;
            }
            int status = conn.getResponseCode();
            if (status == 200 && confirmed(conn, ReportQueue.id(file))) q.finish(file, true);
            else if (ReportQueue.permanent(status)) q.finish(file, false);
            else {
                q.defer(System.currentTimeMillis(), conn.getHeaderField("Retry-After"));
                return false;
            }
            return true;
        } finally {
            conn.disconnect();
        }
    }

    private static boolean confirmed(HttpsURLConnection conn, String id) throws IOException {
        try (InputStream in = conn.getInputStream(); ByteArrayOutputStream bytes = new ByteArrayOutputStream()) {
            byte[] buf = new byte[512];
            for (int n; (n = in.read(buf)) > 0; ) {
                if (bytes.size() + n > 1024) return false;
                bytes.write(buf, 0, n);
            }
            JSONObject reply = new JSONObject(bytes.toString("UTF-8"));
            return Boolean.TRUE.equals(reply.opt("ok")) && id.equals(reply.opt("id"));
        } catch (JSONException e) { return false; }
    }
}
