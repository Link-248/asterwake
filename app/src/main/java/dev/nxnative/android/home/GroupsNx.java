package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.StorageScan;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.view.View;
import android.widget.LinearLayout;
import java.io.File;
import java.io.IOException;

/** Where a game's data is read from (its own file or an NX archive) as rows, in the Overhaul look's Files and mods. NxConvertUi.nxPlaybackCard is the same in the other looks */
public final class GroupsNx {
    private GroupsNx() {}

    public static void show(MainActivity a, LinearLayout content, Game g, NxPlayback.Source source, boolean convertible) {
        LinearLayout card = Ui.add(content, Ui.listCard(a), 6);
        boolean nx = source == NxPlayback.Source.NX, saved = source != NxPlayback.Source.ORIGINAL;
        if (nx && NxPlayback.only(a, g.titleId, new File(g.gameDir))) { only(a, card, g, convertible); return; }
        String original = Tx.s(R.string.nx_original);
        Ui.Setting from = new Ui.Setting(a, "📜", Tx.s(R.string.nx_playback), saved ? v -> choose(a, g, new String[] {original, "NX"}, nx) : v -> a.nx.pickNx(g));
        card.addView(from.value(nx ? "NX" : Tx.s(R.string.game_original)).note(Tx.s(nx ? R.string.nx_using_archive : R.string.nx_using_original)).chevron(a).view);
        if (saved) {
            row(a, card, R.string.nx_manage, null, () -> a.nx.manageNx(g));
            if (nx && convertible && NxPlayback.converted(a, g)) row(a, card, R.string.nx_only, Tx.s(R.string.nx_only_warning), () -> a.nx.confirmNxConversion(g,
                    CopyPlan.isCopy(AppStorage.root(a), g.gameDir) ? NxPlayback.Conversion.KEEP : NxPlayback.Conversion.VERIFY_EXTERNAL));
            return;
        }
        if (!convertible) return;   // the first row already picks an archive
        Ui.Setting convert = row(a, card, R.string.nx_convert_action, Tx.s(R.string.ready_checking), () -> a.nx.confirmNxConversion(g));
        a.nx.nxLargest(g, largest -> convert.note(Tx.s(NxConvertUi.nxHeading(largest)) + "\n" + NxConvertUi.nxReason(largest)));
        row(a, card, R.string.nx_pick, null, () -> a.nx.pickNx(g));
    }

    /** NX where a game is looked at or has just been made ready, only while the check of its files speaks for it: one tap leads to the confirmation */
    static void offer(MainActivity a, LinearLayout content, Game g) {
        if (NxPlayback.source(a, g) != NxPlayback.Source.ORIGINAL || !NxPlayback.canConvert(a, g)) return;
        LinearLayout card = Ui.add(content, Ui.listCard(a), 6);
        card.setVisibility(View.GONE);
        a.nx.nxLargest(g, largest -> {
            if (!NxConvertUi.nxLarge(largest)) return;
            row(a, card, R.string.nx_convert_action, NxConvertUi.nxReason(largest), () -> a.nx.confirmNxConversion(g))
                    .note.setVisibility(View.VISIBLE);   // the reason stands in the row even where the side panel explains
            card.setVisibility(View.VISIBLE);
        });
    }

    /** The original is gone: only NX is left to play from */
    private static void only(MainActivity a, LinearLayout card, Game g, boolean convertible) {
        card.addView(new Ui.Setting(a, "📜", Tx.s(R.string.nx_playback), null)
                .value("NX · " + StorageScan.bytes(NxPlayback.localBytes(a, g))).note(Tx.s(R.string.nx_only_warning)).view);
        if (CopyPlan.isCopy(AppStorage.root(a), g.gameDir)) row(a, card, R.string.nx_restore, null, () -> a.nx.confirmNxConversion(g, NxPlayback.Conversion.RESTORE));
        else if (convertible) row(a, card, R.string.nx_remove_action, null, () -> a.nx.confirmNxConversion(g, NxPlayback.Conversion.USE_ORIGINAL));
    }

    private static Ui.Setting row(MainActivity a, LinearLayout card, int title, String note, Runnable tap) {
        Ui.Setting row = new Ui.Setting(a, "📦", Tx.s(title), v -> tap.run()).note(note).chevron(a);
        card.addView(row.view);
        return row;
    }

    /** Only the next start changes; neither copy is removed */
    private static void choose(MainActivity a, Game g, String[] names, boolean nx) {
        new PadFocus.Builder(a).setTitle(R.string.nx_playback).setSingleChoiceItems(names, nx ? 1 : 0, (d, i) -> {
            d.dismiss();
            try { NxPlayback.enable(a, g, i == 1); }
            catch (IOException e) { a.error(Tx.s(R.string.nx_read_failed, e.getMessage())); }
            a.gameSettingsAgain();   // read again even if writing it failed
        }).setNegativeButton(android.R.string.cancel, null).show();
    }
}
