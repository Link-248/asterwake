package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.NxConvertService;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.library.AppStorage;
import dev.nxnative.android.library.CompanionFile;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.GameList;
import dev.nxnative.android.library.PickedNup;
import dev.nxnative.android.library.StorageScan;
import dev.nxnative.android.prepare.Ondevice;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;

/** The NX playback choice, storage advice and conversion of a game. */
public final class NxConvertUi {
    private final MainActivity a;

    public NxConvertUi(MainActivity a) { this.a = a; }

    public static final int PICK_NX = 111;
    private String pendingNx;

    public void restore(Bundle saved) { pendingNx = saved.getString("nx_card"); }
    public void save(Bundle out) { if (pendingNx != null) out.putString("nx_card", pendingNx); }
    public void close() { if (nxConversion != null) nxConversion.close(); }
    public void reset() { nxCheck = null; }
    public void pause() { if (nxCheck != null && nxCheck.result != null) nxCheck = null; }

    private NxConvertService.Session nxConversion;

    /** One lookup per visit to a game. Changing tabs shares even a pending version check.
     * This is only advice. Play always resolves and validates the source independently. */
    private static final class NxCheck {
        final String game, pack;
        Long result;
        java.util.function.LongConsumer display;
        NxCheck(Game g) { game = g.gameDir; pack = g.packDir; }
    }

    private NxCheck nxCheck;

    void nxAdvice(LinearLayout parent, Game g, Runnable storage) {
        boolean shortcut = storage != null;
        LinearLayout panel = Ui.add(parent, shortcut ? Ui.listCard(a) : Ui.inner(a, R.color.bn_tint), shortcut ? 10 : 0);
        TextView title = Ui.text(a, Tx.s(R.string.ready_checking), 16, R.color.bn_accent, 800);
        if (shortcut) panel.setVisibility(View.GONE);
        else panel.addView(title);
        java.util.function.LongConsumer display = largest -> {
            boolean large = nxLarge(largest);
            int heading = nxHeading(largest);
            String reason = nxReason(largest);
            if (shortcut) {
                if (largest < 0) return;
                Ui.Setting row = new Ui.Setting(a, "📦", Tx.s(heading), v -> storage.run());
                row.title.setTextColor(Ui.col(a, large ? R.color.bn_accent : R.color.bn_leaf));
                panel.addView(row.value(reason).chevron(a).view);
                panel.setVisibility(View.VISIBLE);
            } else {
                title.setText(Tx.s(heading));
                if (largest == 0) title.setTextColor(Ui.col(a, R.color.bn_leaf));
                Ui.add(panel, Ui.small(a, reason), 4);
            }
        };
        nxLargest(g, display);
    }

    /** The native NUP reader defaults to a temporary file at 64 MiB. This is a reason to test NX for scattered reads, never a prediction of frame rate. */
    static boolean nxLarge(long largest) { return largest >= (64L << 20); }
    static int nxHeading(long largest) { return nxLarge(largest) ? R.string.nx_try : largest == 0 ? R.string.nx_stay : R.string.nx_uncertain; }
    static String nxReason(long largest) {
        return nxLarge(largest) ? Tx.s(R.string.nx_big_file, largest >> 20)
                : Tx.s(largest < 0 ? R.string.nx_unavailable : largest == 0 ? R.string.nx_raw : R.string.nx_small);
    }

    /** Tells display the largest compressed file of the game, at once when it was read before */
    void nxLargest(Game g, java.util.function.LongConsumer display) {
        long started = System.nanoTime();
        if (nxCheck != null && g.gameDir.equals(nxCheck.game) && g.packDir.equals(nxCheck.pack)) {
            if (nxCheck.result == null) nxCheck.display = display;
            else {
                display.accept(nxCheck.result);
                android.util.Log.d("asterwake-nx", "recommendation " + g.titleId + " reused_us=" + (System.nanoTime() - started) / 1000);
            }
            return;
        }
        NxCheck check = new NxCheck(g);
        nxCheck = check;
        check.display = display;
        new Thread(() -> {
            long largest = NxPlayback.largestCompressed(a.getApplicationContext(), g);
            long checked = System.nanoTime();
            a.runOnUiThread(() -> {
                if (a.isFinishing() || a.isDestroyed() || check != nxCheck) return;
                check.result = largest;
                check.display.accept(largest);
                check.display = null;
                android.util.Log.d("asterwake-nx", "recommendation " + g.titleId + " largest=" + largest
                        + " check_us=" + (checked - started) / 1000 + " ui_us=" + (System.nanoTime() - started) / 1000);
            });
        }, "nx-storage-check").start();
    }

    void nxPlaybackCard(LinearLayout content, Game g, NxPlayback.Source source, boolean convertible) {
        boolean saved = source != NxPlayback.Source.ORIGINAL;
        if (!saved && !convertible && !new File(g.packDir, "pack.tsv").isFile()) return;
        boolean nx = source == NxPlayback.Source.NX;
        if (Ui.groups()) { GroupsNx.show(a, content, g, source, convertible); return; }
        String original = Tx.s(R.string.nx_original);
        Ui.add(content, Ui.section(a, Tx.s(R.string.nx_playback)), 10);
        LinearLayout card = Ui.add(content, Ui.card(a), 6);
        if (nx && NxPlayback.only(a, g.titleId, new File(g.gameDir))) {
            String size = StorageScan.bytes(NxPlayback.localBytes(a, g));
            Ui.add(card, Ui.text(a, Tx.s(R.string.nx_using_archive) + " · " + size, 15, R.color.bn_text, 700), 0);
            if (CopyPlan.isCopy(AppStorage.root(a), g.gameDir))
                Ui.add(card, Ui.action(a, R.drawable.ic_build, Tx.s(R.string.nx_restore),
                        Ui.Kind.PRIMARY, v -> confirmNxConversion(g, NxPlayback.Conversion.RESTORE)), 12);
            else if (convertible)
                Ui.add(card, Ui.button(a, Tx.s(R.string.nx_remove_action), Ui.Kind.TONAL,
                        v -> confirmNxConversion(g, NxPlayback.Conversion.USE_ORIGINAL)), 12);
            Ui.add(card, Ui.small(a, Tx.s(R.string.nx_only_warning)), 8);
            return;
        }
        if (convertible) nxAdvice(card, g, null);
        if (saved) {
            // Switching only changes the source for the next launch. Neither copy is removed.
            Ui.add(card, new Ui.Segmented(a, new String[]{original, "NX"}, nx ? 1 : 0, index -> {
                try { NxPlayback.enable(a, g, index == 1); }
                catch (IOException e) { a.error(Tx.s(R.string.nx_read_failed, e.getMessage())); }
                a.gameSettingsAgain();   // Re-read the saved choice even if writing it failed.
            }), convertible ? 10 : 0);
        }
        String status = Tx.s(nx ? R.string.nx_using_archive : R.string.nx_using_original);
        Ui.add(card, Ui.text(a, "✓  " + status, 15, R.color.bn_text, 700), saved || convertible ? 10 : 0);
        if (saved) {
            Ui.add(card, Ui.button(a, Tx.s(R.string.nx_manage), Ui.Kind.TONAL, v -> manageNx(g)), 10);
            if (nx && convertible && NxPlayback.converted(a, g))
                Ui.add(card, Ui.button(a, Tx.s(R.string.nx_only), Ui.Kind.TONAL, v -> confirmNxConversion(g,
                        CopyPlan.isCopy(AppStorage.root(a), g.gameDir)
                                ? NxPlayback.Conversion.KEEP : NxPlayback.Conversion.VERIFY_EXTERNAL)), 8);
        } else {
            if (convertible) Ui.add(card, Ui.action(a, R.drawable.ic_build, Tx.s(R.string.nx_convert_action),
                    Ui.Kind.PRIMARY, v -> confirmNxConversion(g)), 12);
            Ui.add(card, Ui.button(a, Tx.s(R.string.nx_pick), Ui.Kind.TONAL, v -> pickNx(g)), 8);
        }
    }

    void pickNx(Game g) {
        if (NxPlayback.checking()) {
            Toast.makeText(a, Tx.s(R.string.nx_checking), Toast.LENGTH_SHORT).show();
            return;
        }
        pendingNx = GameList.canon(g.gameDir);
        a.startActivityForResult(PickedNup.pickIntent(), PICK_NX);
    }

    void manageNx(Game g) {
        if (NxPlayback.checking()) {
            Toast.makeText(a, Tx.s(R.string.nx_checking), Toast.LENGTH_SHORT).show();
            return;
        }
        String[] labels = {Tx.s(R.string.nx_pick), Tx.s(R.string.nx_remove_action)};
        new PadFocus.Builder(a).setTitle(R.string.nx_manage).setItems(labels, (d, i) -> {
            if (i == 0) pickNx(g);
            else Ui.confirmDanger(a, Tx.s(R.string.nx_remove_action), Tx.s(R.string.nx_remove_confirm),
                    Tx.s(R.string.common_remove), () -> { if (!NxPlayback.forget(a, g)) a.error(Tx.s(R.string.nx_only_unavailable)); a.gameSettingsAgain(); });
        }).setNegativeButton(android.R.string.cancel, null).show();
    }

    void confirmNxConversion(Game g) {
        confirmNxConversion(g, CopyPlan.isCopy(AppStorage.root(a), g.gameDir) && NxPlayback.standsAlone(new File(g.gameDir))
                && CompanionFile.active(a, g.titleId) == null
                ? NxPlayback.Conversion.REPLACE : NxPlayback.Conversion.EXTERNAL);
    }

    void confirmNxConversion(Game g, NxPlayback.Conversion mode) {
        if (NxPlayback.checking()) {
            Toast.makeText(a, Tx.s(R.string.nx_checking), Toast.LENGTH_SHORT).show();
            return;
        }
        boolean restore = mode == NxPlayback.Conversion.RESTORE;
        String action = Tx.s(restore ? R.string.nx_restore : mode == NxPlayback.Conversion.USE_ORIGINAL
                ? R.string.nx_remove_action : mode.reuse() ? R.string.nx_only : R.string.nx_convert_action);
        String message;
        if (mode == NxPlayback.Conversion.EXTERNAL) message = Tx.s(R.string.nx_convert_confirm);
        else if (mode == NxPlayback.Conversion.VERIFY_EXTERNAL) message = Tx.s(R.string.nx_only_move);
        else if (mode == NxPlayback.Conversion.USE_ORIGINAL) message = Tx.s(R.string.nx_remove_confirm);
        else {
            File nup = new File(g.gameDir);
            String change = restore ? "NX → " + nup.getName()
                    : nup.getName() + " (" + StorageScan.bytes(nup.length()) + ") → NX";
            message = g.name + "\n" + change + "\n\n"
                    + Tx.s(R.string.nx_only_delete, restore ? "NX" : "NUP", restore ? "NUP" : "NX");
        }
        if (!mode.toOriginal()) message += "\n\n" + Tx.s(R.string.nx_only_warning);
        Ui.confirmDanger(a, action, message, action, () -> convertNx(g, mode, () -> { }));
    }

    private void convertNx(Game g, NxPlayback.Conversion mode, Runnable after) {
        String why = StorageUi.busy(a, Game.load(a), mode == NxPlayback.Conversion.RESTORE ? g : null);
        if (why != null) { a.error(why); return; }
        nxConversion = NxConvertService.start(a, g, mode, success -> {
            nxConversion = null;
            a.refresh();
            if (a.currentGame() != null) a.gameSettingsAgain();
            // An interrupted restore can leave a readable file even when verification fails.
            if (success) after.run();
        });
    }

    /**
     * Prepare of a game only its NX archive is left of: Prepare reads the game's own file, so that is made again first, and Prepare starts when it is there.
     * ask: false for the app's own updates, which leave such a game to the player. true: this file is such a game's, nothing else is to be done
     */
    public boolean backToOriginal(File game, boolean ask) {
        for (Game g : Game.load(a)) {
            if (!GameList.samePath(g.gameDir, game.getPath()) || !NxPlayback.restorable(a, g.titleId, game)) continue;
            if (!ask) return true;
            if (NxPlayback.checking()) { Toast.makeText(a, Tx.s(R.string.nx_checking), Toast.LENGTH_SHORT).show(); return true; }
            new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_prepare_name, g.name)).setMessage(Tx.s(R.string.nx_prepare_first, g.name))
                    .setPositiveButton(Tx.s(R.string.common_prepare), (d, w) -> convertNx(g, NxPlayback.Conversion.RESTORE, () -> {
                        if (Ondevice.isDump(game)) Ondevice.prepareNow(a, game, false);   // else the conversion said why it did not finish
                    })).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            return true;
        }
        return false;
    }

    public void nxPicked(int result, Intent data) {
        String path = pendingNx;
        pendingNx = null;
        if (path == null || result != Activity.RESULT_OK || data == null || data.getData() == null) return;
        for (Game g : Game.load(a)) {
            if (!GameList.canon(g.gameDir).equals(path)) continue;
            Toast.makeText(a, Tx.s(R.string.nx_checking), Toast.LENGTH_SHORT).show();
            new Thread(() -> {
                try {
                    NxPlayback.choose(a.getApplicationContext(), g, data.getData());
                    a.runOnUiThread(() -> {
                        if (a.isFinishing() || a.isDestroyed()) return;
                        if (a.currentGame() != null) a.gameSettingsAgain();
                        Toast.makeText(a, Tx.s(R.string.nx_using_archive), Toast.LENGTH_SHORT).show();
                    });
                } catch (IOException | SecurityException | UnsatisfiedLinkError e) {
                    a.runOnUiThread(() -> {
                        if (!a.isFinishing() && !a.isDestroyed())
                            a.error(Tx.s(R.string.nx_read_failed, e.getMessage()));
                    });
                }
            }, "nx-check-archive").start();
            break;
        }
    }
}
