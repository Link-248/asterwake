package dev.nxnative.android;

import dev.nxnative.android.library.PrepareLine;

import android.app.job.JobInfo;
import android.app.job.JobParameters;
import android.app.job.JobScheduler;
import android.app.job.JobService;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.IBinder;
import android.util.Log;

/**
 * Goes on with a preparation that the daily limit of Android 15+ for background work stopped (PackService.onTimeout, or a start it refused), while the phone charges. The limit is
 * the foreground service's; a job has none while charging, but Android may stop it at any time. PackService then pauses the preparation as for the limit, and a fresh job goes on
 * from what was kept. Its process is PackService's (:pack), which it only binds: a job may not start a service.
 */
public final class ChargingPrepare extends JobService {
    private static final long GAP_MS = 60_000;   // the service before it has ended by then (PackService.requestStop: 20 s at most)

    private Run current;

    static void schedule(Context c) { schedule(c, 1); }

    private static void schedule(Context c, int id) {
        JobInfo job = new JobInfo.Builder(id, new ComponentName(c, ChargingPrepare.class)).setRequiresCharging(true).setMinimumLatency(GAP_MS).build();
        if (c.getSystemService(JobScheduler.class).schedule(job) != JobScheduler.RESULT_SUCCESS) Log.w("nxpack", "the charging job was not accepted");
    }

    @Override public boolean onStartJob(JobParameters p) {
        if (current != null) return false;
        Run run = new Run(p);
        if (!run.app.bindService(new Intent(run.app, PackService.class), run, BIND_AUTO_CREATE)) {
            schedule(run.app, 3 - p.getJobId());
            return false;
        }
        current = run;
        return true;
    }

    @Override public boolean onStopJob(JobParameters p) {
        Run run = current;
        if (run == null || run.params.getJobId() != p.getJobId()) return false;
        current = null;
        if (!run.started) run.run();   // stopped before the service connected
        if (!run.started || PackService.stopInJob(run)) schedule(run.app, 3 - p.getJobId());
        return false;
    }

    // Each binding owns its callback. A delayed connection or completion cannot start or unbind the next job.
    private final class Run implements ServiceConnection, Runnable {
        final Context app = getApplicationContext();
        final JobParameters params;
        boolean started;
        Run(JobParameters p) { params = p; }

        @Override public void onServiceConnected(ComponentName name, IBinder binder) {
            if (current != this || started) return;
            started = PackService.goOnInJob(this);
            if (!started) run();
        }

        @Override public void onServiceDisconnected(ComponentName name) {}

        @Override public void run() {
            app.unbindService(this);
            if (current != this) return;
            current = null;
            jobFinished(params, !started && PrepareLine.awaitingCharge(app));
        }
    }
}
