package dev.nxnative.android.home;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.Covers;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.content.Intent;
import android.net.Uri;

/** The game page's row for a cover (Covers), the picker and the crop screen */
public final class CoverUi {
    private CoverUi() {}

    static final int PICK = 70, CROP = 71;
    private static Game pendingGame;
    private static Runnable pendingAgain;

    /** The row of the game page: opens a small menu with Set cover image and, when there is one, Reset cover. again redraws the page after a change */
    static Ui.Setting row(HomeScreen a, Game g, Runnable again) {
        boolean has = Covers.has(a, g);
        return new Ui.Setting(a, "🖼️", Tx.s(R.string.game_cover_image), R.string.help_cover, v -> menu(a, g, again)).value(Tx.s(has ? R.string.game_cover_own : R.string.game_cover_default)).chevron(a);
    }

    private static void menu(HomeScreen a, Game g, Runnable again) {
        boolean has = Covers.has(a, g);
        String[] items = has ? new String[] {Tx.s(R.string.game_cover_set), Tx.s(R.string.game_cover_reset)} : new String[] {Tx.s(R.string.game_cover_set)};
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_cover_image)).setItems(items, (d, w) -> {
            if (w == 0) pick(a, g, again);
            else { Covers.delete(a, g); again.run(); a.refresh(); }
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** The system picker (no storage permission: the grant is for the one picture), then the crop screen */
    static void pick(HomeScreen a, Game g, Runnable again) {
        pendingGame = g;
        pendingAgain = again;
        a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("image/*"), PICK);
    }

    /** MainActivity.onActivityResult: true when the request was one of these */
    public static boolean activityResult(HomeScreen a, int request, int result, Intent data) {
        if (request != PICK && request != CROP) return false;
        Game g = pendingGame;
        if (request == PICK) {
            Uri u = result == HomeScreen.RESULT_OK && data != null ? data.getData() : null;
            if (g == null || u == null) { pendingGame = null; return true; }
            a.startActivityForResult(new Intent(a, CropActivity.class).setData(u).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                    .putExtra(CropActivity.EXTRA_ID, g.orderId()), CROP);
            return true;
        }
        Runnable again = pendingAgain;
        pendingGame = null;
        pendingAgain = null;
        if (result == CropActivity.SAVED) { a.refresh(); if (again != null) again.run(); }
        else if (result == CropActivity.FAILED) android.widget.Toast.makeText(a, Tx.s(R.string.game_cover_could_not_be_read), android.widget.Toast.LENGTH_LONG).show();
        return true;
    }

    /** "Set cover image" for a game: picker, crop, save */
    public static void start(HomeScreen a, Game g) { pick(a, g, () -> { }); }

    /** "Reset cover": the game's own picture again; Home redraws */
    public static void reset(HomeScreen a, Game g) { Covers.delete(a, g); a.refresh(); }
}
