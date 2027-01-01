package dev.nxnative.android.prepare;

import android.content.Context;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.PrepareLine;
import java.io.IOException;

/** Match the card the player acted on, even across a service reply or a retry. */
final class PreparationActions {
    private Job tapped;
    private long tappedAt;

    boolean accept(Job job, long now) {
        if (tapped != null && job.sameRequest(tapped) && now - tappedAt < 500) return false;
        tapped = job;
        tappedAt = now;
        return true;
    }

    static boolean pausable(Job job, boolean alive) {
        return alive && ("running".equals(job.state()) || "paused".equals(job.state())
                && !"user".equals(job.reason()) && !"timeout".equals(job.reason()) && !"storage".equals(job.reason()));
    }

    static boolean idle(Context context, Job shown) {
        String path = shown.file.getPath();
        if (path.equals(PrepareLine.active(context)) || PrepareLine.queued(context).contains(path)) return false;
        try {
            Job saved = Job.read(shown.file);
            return shown.sameRequest(saved) && shown.updated() == saved.updated()
                    && shown.state().equals(saved.state()) && shown.reason().equals(saved.reason());
        } catch (IOException | SecurityException e) { return false; }
    }
}
