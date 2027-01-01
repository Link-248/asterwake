package dev.nxnative.android.prepare;

import android.content.Context;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameList;
import java.io.File;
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

    static Job resume(Job paused, File existing, long version, String titleId) {
        if (paused.file.equals(existing) && paused.version() == version && paused.titleId().equals(titleId)) try {
            Job j = Job.read(existing);
            if (j.sameRequest(paused) && "paused".equals(j.state()) && ("user".equals(j.reason()) || j.gpuUserPaused())) return j;
        } catch (IOException e) { /* the check outlived the job */ }
        return null;
    }

    /** The list's card of this job's game with its pack; for a job of program n &gt; 0 (prepareProgram) the dump's card, whose edition switch plays that pack (Edition.forPlay) */
    static Game listedGame(Context a, Job j) {
        for (Game g : Game.load(a)) if (GameList.samePath(g.gameDir, j.dump().getPath()) && (j.program() > 0 || GameList.samePath(g.packDir, j.pack().getPath()))) return g;
        return null;
    }

    /** Whether the list has this job's game with its pack (listedGame) */
    private static boolean listed(Context a, Job j) { return listedGame(a, j) != null; }

    static boolean onGameCard(Context a, Job j, boolean ready, boolean alive) {
        if (ready && !j.gpuPhase()) return listed(a, j) || relinked(a, j);
        return !alive && j.lostPack() && listed(a, j);
    }

    /** A relink can keep the playable pack while the finished job still names the old file.
     * Editions, repairs and work in progress still need the original source match. */
    static boolean relinked(Context a, Job j) {
        if (j.program() != 0 || !"done".equals(j.state()) || j.version() < 0) return false;
        for (Game g : Game.load(a)) {
            if (!g.titleId.equalsIgnoreCase(j.titleId()) || !GameList.samePath(g.packDir, j.pack().getPath())) continue;
            if (GameList.version(Game.key(g)) == j.version() && Game.ready(g)) return true;
        }
        return false;
    }
}
