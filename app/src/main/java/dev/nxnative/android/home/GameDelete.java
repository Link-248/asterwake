package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.Covers;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameCopy;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.library.StorageScan;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;

import java.io.File;
import java.util.ArrayList;
import java.util.List;

/**
 * Remove game (the game's page › Storage, and the long press menu on Home), in any state: what prepares it is stopped first (Ondevice.stopFor). The game leaves the list and what the app made for it goes, after one short question
 * with the total and what is kept. It takes (1) the list entry, (2) the game's pack and shader libraries when they are in the app's storage, its temporary (Prepare's work)
 * folder, its logs and its DLC links (StorageScan.gameData, the same set as Settings › Storage › Remove game data) and what its preparation left (StorageScan.preparation), (3) the copy of the game in the app's own
 * storage when it is one (GameCopy, Copy into the app) unless a save folder lies inside it, and (4) the read permission of a .nup used in place. It never takes
 * the player's own dump folder (of the job's work folder beside it, only the files the job wrote) or a pack folder outside the app, and never a save folder: StorageScan.delete refuses every folder in Roots.saves.
 */
public final class GameDelete {
    private GameDelete() {}

    /** Also for a game that is still being added: g is then its job's (Ondevice.game) */
    public static void ask(MainActivity a, Game g) {
        List<Game> games = with(Game.load(a), g);
        String why = StorageUi.busy(a, games, true);
        if (why != null) { a.error(why); return; }
        AlertDialog wait = new PadFocus.Builder(a).setMessage(Tx.s(R.string.game_looking_at_the_app_s)).setCancelable(false).show();
        android.content.Context app = a.getApplicationContext();
        new Thread(() -> {
            StorageScan.Roots r = AppStorage.roots(app, games);
            List<StorageScan.Item> items = items(r, g, games, Ondevice.jobsOf(g));
            File copy = new File(g.gameDir);
            boolean nxOnly = NxPlayback.only(app, g.titleId, copy);
            long nxBytes = NxPlayback.localBytes(app, g);
            boolean isCopy = !nxOnly && CopyPlan.isCopy(AppStorage.root(app), g.gameDir);
            boolean saveInside = false;
            if (isCopy) for (File s : r.saves) if (s.getPath().equals(copy.getPath()) || s.getPath().startsWith(copy.getPath() + "/")) saveInside = true;
            final boolean takeCopy = isCopy && !saveInside, keptCopy = isCopy && saveInside;
            long copyBytes = takeCopy && StorageScan.refuse(r, copy) == null ? StorageScan.size(copy) : 0;
            a.runOnUiThread(() -> {
                wait.dismiss();
                if (a.isFinishing() || a.isDestroyed()) return;
                StringBuilder m = new StringBuilder();
                if (items.isEmpty() && !takeCopy && !nxOnly && nxBytes == 0) m.append(Tx.s(R.string.game_delete_list_only));
                else {
                    m.append(Tx.s(R.string.game_delete_what)).append(" ");
                    boolean copied = nxOnly || nxBytes > 0 || takeCopy;
                    if (nxOnly || nxBytes > 0)
                        m.append("\n· ").append(Tx.s(R.string.game_delete_copy_line, "NX · " + StorageScan.bytes(nxBytes)));
                    if (takeCopy) m.append("\n· ").append(Tx.s(R.string.game_delete_copy_line, g.gameDir + " · " + StorageScan.bytes(copyBytes)));
                    m.append(copied ? "\n" : "").append(Tx.s(R.string.game_in_all_cannot_be_undone, StorageScan.bytes(StorageScan.total(items) + nxBytes + copyBytes)));
                }
                if (keptCopy) m.append(" ").append(Tx.s(R.string.game_delete_copy_kept));
                if (!nxOnly) m.append(" ").append(Tx.s(R.string.game_delete_not_touched));
                Ui.confirmDanger(a, Tx.s(R.string.game_delete_title, g.name), m, Tx.s(R.string.common_remove), () -> stop(a, g, takeCopy, nxOnly, nxBytes));
            });
        }, "nx-delete-scan").start();
    }

    /** The list with g in it, listed or not: its save folders are then protected (AppStorage.roots) */
    private static List<Game> with(List<Game> games, Game g) {
        List<Game> all = new ArrayList<>(games);
        if (!listed(games, g)) all.add(g);
        return all;
    }

    private static boolean listed(List<Game> games, Game g) {
        return games.stream().anyMatch(x -> x.gameDir.equals(g.gameDir) && x.titleId.equals(g.titleId) && x.packDir.equals(g.packDir));
    }

    private static List<StorageScan.Item> items(StorageScan.Roots r, Game g, List<Game> games, List<File> jobs) {
        StorageScan.Listed it = new StorageScan.Listed(g.titleId, g.gameDir, g.packDir);
        List<StorageScan.Item> items = StorageScan.distinct(StorageScan.gameData(r, it, StorageUi.listed(games)));
        items.addAll(StorageScan.preparation(r, it, StorageUi.listed(games), jobs));
        return items;
    }

    /** The player said yes: whatever prepares the game ends first, then it goes */
    private static void stop(MainActivity a, Game g, boolean takeCopy, boolean nxOnly, long nxBytes) {
        boolean listed = listed(Game.load(a), g);
        AlertDialog wait = new PadFocus.Builder(a).setMessage(Tx.s(R.string.game_removing)).setCancelable(false).show();
        android.content.Context app = a.getApplicationContext();
        new Thread(() -> {
            boolean stopped = Ondevice.stopFor(app, g);
            a.runOnUiThread(() -> {
                wait.dismiss();
                if (a.isFinishing() || a.isDestroyed()) return;
                if (stopped) run(a, g, listed, takeCopy, nxOnly, nxBytes);
                else a.error(Tx.s(R.string.game_prepare_or_a_shader_build));
            });
        }, "nx-delete-stop").start();
    }

    private static void run(MainActivity a, Game g, boolean listed, boolean takeCopy, boolean nxOnly, long nxBytes) {
        List<Game> before = with(Game.load(a), g);
        String why = StorageUi.busy(a, before, true);   // something may have started while the question showed
        if (why == null && Ondevice.waits(a, g)) why = Tx.s(R.string.game_prepare_or_a_shader_build);
        if (why != null) { a.error(why); return; }
        synchronized (Game.class) {
            List<Game> list = Game.load(a);
            if (listed && !listed(list, g)
                    || nxBytes != NxPlayback.localBytes(a, g) || nxOnly != NxPlayback.only(a, g.titleId, new File(g.gameDir)) || !NxPlayback.forget(a, g, nxOnly)) {
                a.error(Tx.s(R.string.nx_only_unavailable));
                return;
            }
            list.removeIf(x -> x.gameDir.equals(g.gameDir));
            Game.save(a, list);
        }
        Covers.delete(g.orderId());   // the player's own cover picture goes with the game
        PickedNup.forget(a, new File(g.gameDir));   // a .nup used where it is: its read permission goes back (another entry of it keeps it)
        a.refresh();
        AlertDialog wait = new PadFocus.Builder(a).setMessage(Tx.s(R.string.game_removing)).setCancelable(false).show();
        android.content.Context app = a.getApplicationContext();
        new Thread(() -> {
            StorageScan.Roots r = AppStorage.roots(app, before);
            List<File> jobs = Ondevice.jobsOf(g);
            List<StorageScan.Item> items = items(r, g, before, jobs);   // looked at again: the preparation wrote on until it was stopped
            StorageScan.Result res = StorageScan.delete(r, items);
            List<String> problems = new ArrayList<>(res.problems);
            if (takeCopy && !GameCopy.deleteCopy(app, new File(g.gameDir), res)) problems.add(Tx.s(R.string.err_not_all_deleted, g.gameDir));
            final long done = res.freed + nxBytes;
            File work = Ondevice.workRoot(g);
            final String kept = work.exists() ? " " + Tx.s(R.string.game_delete_work_kept, work.getPath()) : "";
            a.runOnUiThread(() -> {
                wait.dismiss();
                if (a.isFinishing() || a.isDestroyed()) return;
                Ondevice.jobsGone(a, jobs);
                a.refresh();
                String text = Tx.s(R.string.game_n_freed, StorageScan.bytes(done)) + kept;
                if (problems.isEmpty()) new PadFocus.Builder(a).setMessage(Tx.s(R.string.game_delete_done, g.name) + " " + text).setPositiveButton(android.R.string.ok, null).show();
                else Ui.explain(a, Tx.s(R.string.game_not_everything_was_removed), text, String.join("\n", problems)).setPositiveButton(android.R.string.ok, null).show();
            });
        }, "nx-delete-game").start();
    }
}
