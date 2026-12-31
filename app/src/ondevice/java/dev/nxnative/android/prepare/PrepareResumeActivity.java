package dev.nxnative.android.prepare;

import dev.nxnative.android.PackService;
import dev.nxnative.android.R;

import android.app.Activity;
import android.app.ForegroundServiceStartNotAllowedException;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.ResultReceiver;
import android.widget.ProgressBar;
import android.widget.Toast;

/** After a dataSync timeout Android checks whether the service process has been on top.
 * Show progress in :pack for the user's Resume, until PackService has handled the request. */
public final class PrepareResumeActivity extends Activity {
    private boolean sent;

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (saved != null && saved.getBoolean("sent")) { finish(); return; }
        setContentView(new ProgressBar(this));
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        state.putBoolean("sent", sent);
        super.onSaveInstanceState(state);
    }

    @Override public void onTopResumedActivityChanged(boolean top) {
        super.onTopResumedActivityChanged(top);
        if (!top || sent || isFinishing()) return;
        sent = true;
        boolean queue = PackService.ACTION_RESUME_QUEUE.equals(getIntent().getAction());
        Intent start = new Intent(this, PackService.class).setAction(queue ? PackService.ACTION_RESUME_QUEUE : PackService.ACTION_START)
                .setIdentifier(getIntent().getIdentifier())
                .putExtra(PackService.EXTRA_JOB, getIntent().getStringExtra(PackService.EXTRA_JOB))
                .putExtra(PackService.EXTRA_RESUME_REPLY, new ResultReceiver(new Handler(getMainLooper())) {
                    @Override protected void onReceiveResult(int code, Bundle data) { finish(); }
                });
        try {
            startForegroundService(start);
        } catch (ForegroundServiceStartNotAllowedException e) {
            Toast.makeText(this, getString(R.string.err_cannot_start_reason, e.getMessage()), Toast.LENGTH_LONG).show();
            finish();
        }
    }
}
