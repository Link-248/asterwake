package dev.nxnative.android.home;

import dev.nxnative.android.MainActivity;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.library.Edition;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.ui.Ui;

import android.widget.LinearLayout;

import java.io.File;

/** The switch on a game's page between the Switch game and its Switch 2 Edition (Edition), for a file that holds both; one save for both, each with its own settings */
final class EditionRow {
    private EditionRow() {}

    static void add(MainActivity a, LinearLayout content, Game card, Runnable again) {
        if (!Edition.offered(card)) return;
        boolean on = Edition.on(a, card.titleId);
        Ui.Setting s = new Ui.Setting(a, "🎮", Tx.s(R.string.game_switch_2_edition), null)
                .value(on ? Tx.s(R.string.game_play_starts_the_switch_2) : Tx.s(R.string.game_play_starts_the_switch_game))
                .toggle(a, on, (b, x) -> { Edition.set(a, card.titleId, x); again.run(); });
        if (Nup.isNup(new File(card.gameDir))) s.badge(Tx.s(R.string.game_experimental));
        Ui.add(content, Ui.listCard(a), 12).addView(s.view);
    }
}
