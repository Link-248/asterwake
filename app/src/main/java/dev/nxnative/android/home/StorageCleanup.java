package dev.nxnative.android.home;

import dev.nxnative.android.PackService;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.PrepareLine;
import dev.nxnative.android.library.PrepareQueue;
import dev.nxnative.android.library.StorageScan;
import dev.nxnative.android.prepare.Ondevice;

import android.content.Context;

import java.io.File;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/** Protect the inputs and outputs of preparations, including jobs whose storage is away. */
final class StorageCleanup {
    private StorageCleanup() {}

    static StorageScan.Roots roots(Context c, List<Game> games) {
        StorageScan.Roots r = AppStorage.roots(c, games);
        protectJobs(c, games, r);
        return r;
    }

    static StorageScan.Roots recheck(Context a, List<Game> current, StorageScan.Roots r, List<StorageScan.Item> l) {
        StorageScan.Roots now = AppStorage.roots(a, current);   // a copy or job may have started and stopped since the scan
        now.jobs.addAll(r.jobs);
        protectJobs(a, current, now);
        for (String path : PrepareLine.queued(a)) try {
            Job selected = PackService.queuedJob(a, path);
            File pack = selected.pack();
            if (l.stream().anyMatch(it -> GameList.samePath(it.file.getPath(), pack.getPath())) && StorageScan.refuse(now, pack) == null
                    && !PackService.removeQueued(a, selected)) now.preparing.add(pack);
        } catch (java.io.IOException | SecurityException e) {   // The job's card may be out. Keep that title's local packs until we can check.
            for (StorageScan.Item it : l) if (new File(now.ext, "packs").equals(it.file.getParentFile())
                    && path.contains("/" + it.file.getName().split("-", 2)[0] + "-work/")) now.preparing.add(it.file);
        }
        return now;
    }

    /** With the card out, the job's path still names the default pack (DumpCheck.workOf, AppStorage.pack). */
    private static final java.util.regex.Pattern JOB_PATH = java.util.regex.Pattern.compile(
            "/(" + StorageScan.TITLE + ")-work(?:/([0-9]+-[0-9a-f]{64}))?/ondevice/job\\.json\\z");

    private static void protectAway(StorageScan.Roots r, String path) {
        java.util.regex.Matcher m = JOB_PATH.matcher(path);
        if (!m.find()) return;
        String id = m.group(1), build = m.group(2);
        r.preparing.add(new File(r.ext, "packs/" + id + (build == null ? "" : "-" + build)));
        r.preparing.add(new File(r.ext, "temp/" + id));
    }

    /** A stopped service can leave a resumable job, including a copied game with no card or queue entry yet. */
    private static void protectJobs(Context c, List<Game> games, StorageScan.Roots r) {
        List<String> waiting = PrepareLine.queued(c);
        Set<String> paths = new LinkedHashSet<>(waiting);
        paths.add(PrepareLine.active(c));
        paths.addAll(Job.receipts(c));
        File remembered = Job.remembered(c);
        if (remembered != null) paths.add(remembered.getPath());
        for (Game g : games) for (File dir : Ondevice.jobsOf(g)) paths.add(new File(dir, "job.json").getPath());
        File[] roots = CopyPlan.games(r.ext).listFiles(f -> f.getName().matches(StorageScan.TITLE + "-work"));
        if (roots != null) for (File root : roots) {
            paths.add(Job.fileOf(root).getPath());
            File[] builds = root.listFiles(File::isDirectory);
            if (builds != null) for (File build : builds) paths.add(Job.fileOf(build).getPath());
        }
        for (String path : paths) {
            if (path == null) continue;
            File file = new File(path);
            String request = PrepareQueue.request(waiting, path);
            try {
                if (request == null && !file.isFile()) {
                    if (!CopyPlan.inApp(r.ext, path) && AppStorage.away(c, file)) protectAway(r, path);
                    continue;
                }
                Job j = Job.queued(file, request);
                if ("done".equals(j.state())) continue;
                r.preparing.add(j.work());
                r.preparing.add(j.dump());
                r.preparing.add(j.pack());
                r.preparing.add(new File(r.ext, "temp/" + j.titleId()));
                for (Nup n : Nup.companions(j.dump())) r.preparing.add(n.file);
            } catch (java.io.IOException | SecurityException e) {
                if (e instanceof SecurityException || AppStorage.away(c, file)) protectAway(r, path);
            }
        }
    }
}
