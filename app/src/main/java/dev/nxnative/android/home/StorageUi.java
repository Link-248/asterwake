package dev.nxnative.android.home;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.MainActivity;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.PackService;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameCopy;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.PrepareLine;
import dev.nxnative.android.library.PrepareQueue;
import dev.nxnative.android.library.SaveWork;
import dev.nxnative.android.library.StorageScan;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.prepare.PackUi;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.updates.Updater;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.content.Context;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * Settings › Storage: lists what the app wrote that can go (StorageScan), grouped by kind with each item's size and the total, and removes only what the player ticks
 * and confirms. A game's pack and shaders go only through its "Remove game data…", which names every folder first. Saves are never listed or removed (StorageScan's
 * guard; the save folders of every game, picked or default, are added to it here). Refused while a game, Prepare, a copy, a save backup or a pack export runs.
 */
public final class StorageUi {
    private StorageUi() {}

    /** Why nothing may be scanned now, or null */
    public static String busy(Context c, List<Game> games) { return busy(c, games, null); }

    /** back: the game whose NX copy is turned back into its file, null for anything else. Another game's preparation reads none of its files, so that one does not refuse it */
    public static String busy(Context c, List<Game> games, Game back) {
        String preparing = back == null ? null : Ondevice.active(c);
        return busy(c, games, preparing != null && !GameList.samePath(preparing, back.gameDir));
    }

    /** others: a preparation or shader build may run, as it has nothing to do with the files in question */
    static String busy(Context c, List<Game> games, boolean others) {
        ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        List<ActivityManager.RunningAppProcessInfo> l = am == null ? null : am.getRunningAppProcesses();
        if (l != null) for (ActivityManager.RunningAppProcessInfo p : l) {
            if (p.processName == null) continue;
            if (p.processName.endsWith(":game")) return "A game is running: stop it first (its in-game panel › Stop the game).";
            // :pack also hosts the shader build of the games played (LayerService), and Android keeps it cached after: only a process that runs something refuses
            if (!others && p.processName.endsWith(":pack") && p.importance < ActivityManager.RunningAppProcessInfo.IMPORTANCE_CACHED)
                return Tx.s(R.string.game_prepare_or_a_shader_build);
        }
        if (GameCopy.running()) return Tx.s(R.string.game_a_copy_into_the_app);
        for (Game g : games) if (SaveWork.busy(g.saveId()) || PackUi.busy(g.titleId)) return Tx.s(R.string.game_backup_or_export_running, g.name);
        return null;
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

    static List<StorageScan.Listed> listed(List<Game> games) {
        List<StorageScan.Listed> l = new ArrayList<>();
        for (Game g : games) l.add(new StorageScan.Listed(g.titleId, g.gameDir, g.packDir));
        return l;
    }

    public static void dialog(MainActivity a) {
        List<Game> games = Game.load(a);
        String why = busy(a, games);
        if (why != null) { a.error(why); return; }
        AlertDialog wait = new PadFocus.Builder(a).setMessage(Tx.s(R.string.game_looking_at_the_app_s)).setCancelable(false).show();
        Context app = a.getApplicationContext();
        new Thread(() -> {
            StorageScan.Roots r = AppStorage.roots(app, games);
            protectJobs(app, games, r);
            List<StorageScan.Item> items = StorageScan.scan(r, listed(games), BuildConfig.NX_DMSH_VK_CHAIN, Updater.pending());
            a.runOnUiThread(() -> {
                wait.dismiss();
                if (!gone(a)) show(a, r, games, items);
            });
        }, "nxstorage-scan").start();
    }

    private static boolean gone(Activity a) { return a.isFinishing() || a.isDestroyed(); }

    private static void show(MainActivity a, StorageScan.Roots r, List<Game> games, List<StorageScan.Item> items) {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        TextView total = Ui.body(a, "");
        box.addView(total);
        List<CheckBox> boxes = new ArrayList<>();
        List<StorageScan.Item> order = new ArrayList<>();
        Runnable sum = () -> {
            long n = 0;
            for (int i = 0; i < boxes.size(); i++) if (boxes.get(i).isChecked()) n += order.get(i).bytes;
            total.setText(Tx.s(R.string.game_storage_found, StorageScan.bytes(StorageScan.total(items)), StorageScan.bytes(n)));
        };
        if (items.isEmpty()) Ui.add(box, Ui.small(a, Tx.s(R.string.game_nothing_to_clean_up)), 8);
        for (Map.Entry<StorageScan.Kind, List<StorageScan.Item>> e : StorageScan.byKind(items).entrySet()) {
            StorageScan.Kind k = e.getKey();
            Ui.add(box, Ui.section(a, k.title + " · " + StorageScan.bytes(StorageScan.total(e.getValue()))), 16);
            Ui.add(box, Ui.small(a, k.about), 2);
            for (StorageScan.Item it : e.getValue()) {
                CheckBox cb = new CheckBox(a);
                cb.setText(it.label + " · " + StorageScan.bytes(it.bytes));
                cb.setChecked(k.preselected);
                cb.setOnCheckedChangeListener((b, on) -> sum.run());
                Ui.add(box, cb, 2);
                boxes.add(cb);
                order.add(it);
            }
        }
        sum.run();
        if (!games.isEmpty()) {
            Ui.add(box, Ui.section(a, Tx.s(R.string.game_a_game_s_data)), 16);
            Ui.add(box, Ui.small(a, Tx.s(R.string.game_a_game_s_pack_and)), 2);
        }
        AlertDialog[] d = {null};
        for (Game g : games) Ui.add(box, Ui.button(a, Tx.s(R.string.game_remove_name_data, g.name), Ui.Kind.TONAL, v -> { d[0].dismiss(); gameData(a, r, games, g); }), 6);
        AlertDialog.Builder b = Ui.sheet(a, Tx.s(R.string.settings_storage), box).setNegativeButton(Tx.s(R.string.common_close), null);
        if (!items.isEmpty()) b.setPositiveButton(Tx.s(R.string.game_remove_ticked), (x, w) -> {
            List<StorageScan.Item> pick = new ArrayList<>();
            for (int i = 0; i < boxes.size(); i++) if (boxes.get(i).isChecked()) pick.add(order.get(i));
            if (pick.isEmpty()) return;
            confirm(a, r, Tx.n(R.plurals.game_remove_n_items, pick.size(), pick.size()), pick, null);
        });
        d[0] = b.show();
    }

    // A standalone NX archive supplies RomFS, not the code needed to prepare its pack again.
    private static void protectPacks(MainActivity a, List<Game> games, List<StorageScan.Item> items) {
        for (Game g : games) {
            if (NxPlayback.only(a, g.titleId, new File(g.gameDir)))
                items.removeIf(i -> GameList.canon(i.file.getPath()).equals(GameList.canon(g.packDir)));
        }
    }

    private static void gameData(MainActivity a, StorageScan.Roots r, List<Game> games, Game g) {
        List<StorageScan.Item> l = StorageScan.gameData(r, listed(List.of(g)).get(0), listed(games));
        protectPacks(a, games, l);
        if (l.isEmpty()) { a.error(Tx.s(R.string.err_no_data_that_can_go, g.name)); return; }
        confirm(a, r, Tx.s(R.string.game_remove_name_data_question, g.name), l, Tx.s(R.string.game_the_game_stays_in_your));
    }

    /** Names exactly what goes, then removes it off the UI thread (each item checked by the guard again) */
    private static void confirm(MainActivity a, StorageScan.Roots r, String title, List<StorageScan.Item> pick, String note) {
        List<StorageScan.Item> l = StorageScan.distinct(pick);
        StringBuilder m = new StringBuilder();
        for (StorageScan.Item it : l) m.append("· ").append(it.label).append(" (").append(StorageScan.bytes(it.bytes)).append(")\n");
        m.append("\n").append(Tx.s(R.string.game_in_all_cannot_be_undone, StorageScan.bytes(StorageScan.total(l))));
        if (note != null) m.append(" ").append(note);
        else m.append(" ").append(Tx.s(R.string.game_saves_never_removed));
        Ui.confirmDanger(a, title, m, Tx.s(R.string.common_remove), () -> {
            List<Game> current = Game.load(a);
            protectPacks(a, current, l);
            if (l.isEmpty() || NxPlayback.checking()) { a.error(Tx.s(R.string.nx_only_unavailable)); return; }
            String why = busy(a, current);   // something may have started while the list showed
            if (why != null) { a.error(why); return; }
            AlertDialog wait = new PadFocus.Builder(a).setMessage(Tx.s(R.string.game_removing)).setCancelable(false).show();
            new Thread(() -> {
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
                StorageScan.Result res = StorageScan.delete(now, l);
                a.runOnUiThread(() -> {
                    for (StorageScan.Item it : l) if (it.file.equals(now.unfinished)) GameCopy.forgetRemoved(a, it.file);
                    wait.dismiss();
                    if (gone(a)) return;
                    a.refresh();
                    String done = Tx.s(R.string.game_n_freed, StorageScan.bytes(res.freed));
                    if (res.problems.isEmpty()) new PadFocus.Builder(a).setMessage(done).setPositiveButton(android.R.string.ok, null).show();
                    else Ui.explain(a, Tx.s(R.string.game_not_everything_was_removed), done, String.join("\n", res.problems)).setPositiveButton(android.R.string.ok, null).show();
                });
            }, "nxstorage-remove").start();
        });
    }
}
