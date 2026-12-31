package dev.nxnative.android.home;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.MainActivity;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.library.Pack;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.ComputeProgress;
import dev.nxnative.android.library.DumpLayout;
import dev.nxnative.android.library.Folders;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.library.SaveStore;
import dev.nxnative.android.play.Shortcuts;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.prepare.PackUi;
import dev.nxnative.android.saves.SaveUi;
import dev.nxnative.android.ui.Ui;
import dev.nxnative.android.updates.Reports;

import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.util.List;

/** Saves and storage on a game's page. */
final class GameFilesPage {
    /**
     * A game's page, its Saves tab (save backups in &lt;Switch2&gt;/save-backups/&lt;id&gt;/, verified; a restore backs up the current save first: SaveUi, SaveStore) or its
     * Storage tab: Prepare again from a dump, the pack as one .zip out and in (PackUi, PackZip: an import goes into the app's packs/&lt;id&gt; and is checked before
     * it replaces anything), its folders, the home screen shortcut, its log, its facts (title ID, folders) under a closed Details, and Remove from list apart at the
     * bottom (asked first; it deletes nothing on the storage). An action that works on Home's card (Prepare, Remove) goes back to Home first
     */
    static void gameTab(MainActivity a, LinearLayout content, Game g, boolean savesTab) {
        String noProfile = Profile.missing(g.titleId, g.name);
        if (savesTab) {
            LinearLayout saves = Ui.add(content, Ui.listCard(a), 16);
            saves.addView(new Ui.Setting(a, "💾", Tx.s(R.string.home_back_up_saves), R.string.help_back_up_saves, v -> SaveUi.backup(a, g)).value(SaveUi.backupLine(a, g)).chevron(a).view);
            saves.addView(new Ui.Setting(a, "♻️", Tx.s(R.string.home_restore_saves), v -> SaveUi.restoreList(a, g)).value(Tx.s(R.string.home_from_a_backup_the_current)).chevron(a).view);
            saves.addView(new Ui.Setting(a, "📥", Tx.s(R.string.home_import_save), v -> SaveUi.importPick(a, g)).value(Tx.s(R.string.home_a_zip_or_a_save)).chevron(a).view);
            if (Ui.groups()) return;   // the path stays out of the new look: Back up and Restore need none
            File save = Folders.userSave(a, g).main;   // the save of the user games start with (Back up / Restore / Import act on it)
            TextView where = Ui.add(content, Ui.small(a, Tx.s(R.string.home_the_save_at, save != null ? save.getPath() : Tx.s(R.string.home_not_set))), 6);
            where.setTextSize(12);
            where.setTextIsSelectable(true);
            where.setPadding(a.dp(4), 0, a.dp(4), 0);
            return;
        }
        // What the dump holds: base, updates, DLC (DumpLayout.contents, read off the main thread: a .nup's TOC is hashed)
        Ui.add(content, Ui.section(a, Tx.s(R.string.home_game_files)), 16);
        LinearLayout files = Ui.add(content, Ui.listCard(a), 6);
        TextView reading = Ui.small(a, Tx.s(R.string.home_reading_the_game_files));
        reading.setPadding(a.dp(10), a.dp(10), a.dp(10), a.dp(10));
        files.addView(reading);
        new Thread(() -> {
            List<DumpLayout.Item> items = NxPlayback.only(a, g.titleId, new File(g.gameDir))
                    ? List.of(new DumpLayout.Item("base", "NX", Tx.s(R.string.nx_using_archive)))
                    : DumpLayout.contents(new File(g.gameDir), Profile.of(g.titleId));
            a.runOnUiThread(() -> {
                if (a.isFinishing()) return;
                files.removeAllViews();
                for (DumpLayout.Item it : items) {
                    String emoji = it.kind.equals("base") ? "🎮" : it.kind.equals("update") ? "⬆️" : it.kind.equals("dlc") ? "🧩" : "⚠️";
                    Ui.Setting s = new Ui.Setting(a, emoji, it.title, null).value(it.detail);
                    if (it.kind.equals("problem")) s.status(it.title);
                    s.view.setClickable(false);
                    s.view.setFocusable(false);
                    files.addView(s.view);
                }
            });
        }, "nx-game-files").start();
        Ui.add(content, Ui.section(a, Tx.s(R.string.home_pack)), 16);
        LinearLayout pack = Ui.add(content, Ui.listCard(a), 6);
        File newer = a.addGames.updateOf(g);
        if (newer != null) pack.addView(new Ui.Setting(a, "⬆️", Tx.s(R.string.home_prepare_newer), v -> a.addGames.prepareNewer(g)).value(newer.getName()).chevron(a).view);
        if (NxPlayback.canPrepare(a, g.titleId, new File(g.gameDir)) && noProfile == null)
            pack.addView(new Ui.Setting(a, "🔁", Tx.s(R.string.common_prepare_again), v -> { a.page(false); Ondevice.prepare(a, new File(g.gameDir), true); }).value(Tx.s(R.string.home_remakes_what_does_not_fit)).chevron(a).view);
        if (Ondevice.shows(g))   // its card is the progress card: the job's own Manage (Forget, the deletes)
            pack.addView(new Ui.Setting(a, "⏳", Tx.s(R.string.common_preparing), v -> { a.page(false); Ondevice.manageJob(a); }).value(Tx.s(R.string.home_forget_the_job_or_delete)).chevron(a).view);
        pack.addView(new Ui.Setting(a, "📦", Tx.s(R.string.home_export_pack), v -> PackUi.exportPick(a, g)).value(Tx.s(R.string.home_one_zip_into_a_folder)).chevron(a).view);
        if (noProfile == null)
            pack.addView(new Ui.Setting(a, "📲", Tx.s(R.string.common_import_pack), v -> PackUi.importPick(a, g)).value(Tx.s(R.string.home_a_zip_or_a_pack)).chevron(a).view);
        pack.addView(new Ui.Setting(a, "📁", Tx.s(R.string.common_folders), v -> Folders.dialog(a, g)).value(Tx.s(R.string.common_game_pack_and_save_folders)).chevron(a).view);
        Ui.add(content, Ui.section(a, Tx.s(R.string.home_more)), 16);
        LinearLayout more = Ui.add(content, Ui.listCard(a), 6);
        if (noProfile == null && Shortcuts.supported(a))
            more.addView(new Ui.Setting(a, "🏠", Tx.s(R.string.home_add_to_home_screen), v -> Shortcuts.pin(a, g)).value(Tx.s(R.string.home_a_shortcut_that_starts_this)).chevron(a).view);
        if (Reports.enabled()) more.addView(new Ui.Setting(a, "🐞", Tx.s(R.string.report_problem), v -> a.reports.newest(g.titleId)).chevron(a).view);
        more.addView(new Ui.Setting(a, "📨", Tx.s(R.string.common_share_log), v -> a.shareLog(g.titleId)).value(Tx.s(R.string.home_this_game_s_newest_log)).chevron(a).view);
        String lp = Pack.libraryProblem(new File(g.packDir), g.titleId);
        File save = Folders.save(a, g);
        Ui.Details info = Ui.details(a, Tx.s(R.string.home_game_details, g.titleId,
                NxPlayback.only(a, g.titleId, new File(g.gameDir)) ? "NX" : PickedNup.is(a, g.gameDir) ? Tx.s(R.string.home_nup_in_place, new File(g.gameDir).getName()) : g.gameDir + (Nup.isNup(new File(g.gameDir)) ? Tx.s(R.string.home_nup) : ""),
                g.packDir, lp == null ? Tx.s(R.string.home_shaders_present, BuildConfig.NX_DMSH_VK_CHAIN) : lp, save != null ? save.getPath() : Tx.s(R.string.home_not_set)));
        Profile selected = Pack.profileFor(new File(g.packDir), g.titleId);
        if (selected != null) {
            ComputeProgress compute = ComputeProgress.forBuild(a, g.titleId, selected.buildKey);
            if (compute != null) info.set(info.text.getText() + "\n" + computeDetail(g, compute));
            long room = ComputeProgress.partsRoom(a, g.titleId, selected.buildKey);
            if (room > 0) info.set(info.text.getText() + "\n" + Tx.s(R.string.compute_short, SaveStore.size(room)));
        }
        info.text.setTextSize(12);
        Ui.add(content, info, 8);
        Ui.add(content, Ui.divider(a), 12, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, a.dp(1)));
        if (!NxPlayback.only(a, g.titleId, new File(g.gameDir))) Ui.add(content, Ui.button(a, Tx.s(R.string.home_remove_from_list), Ui.Kind.DANGER, v -> { a.page(false); a.addGames.confirmRemove(g); }), 12, Ui.wrap());
        Ui.add(content, Ui.button(a, Tx.s(R.string.home_delete_game), Ui.Kind.DANGER, v -> GameDelete.ask(a, g)), 10, Ui.wrap());
        Ui.add(content, Ui.small(a, Tx.s(R.string.home_delete_game_hint)), 6);   // under the button it explains: between the two it read as Remove from list's words
    }

    private static String computeDetail(Game g, ComputeProgress compute) {
        Job j = GameChecks.stoppedJob(new File(g.gameDir), g.titleId);
        if (j == null || !j.gpuPhase()) return compute.detail();
        ComputeProgress p = j.driverProgress();
        return p == null ? j.gpuStepText() : p.detail(Tx.percent(Ondevice.part(j)));
    }
}
