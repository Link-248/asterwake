package dev.nxnative.android.settings;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.ui.PadFocus;

import android.app.Activity;
import android.content.Context;
import android.system.Os;
import android.system.OsConstants;
import java.util.HashSet;
import java.util.Set;
import java.util.function.LongSupplier;

/**
 * Phones whose memory pages are larger than the 4 KiB a Switch game is made for (16 KiB on some newer ones): not supported yet, and said so once per game, before a preparation
 * and before the game's native code loads. Every way into a game ends in GameActivity.onCreate, every preparation the player starts in Ondevice's startService. A phone with
 * 4 KiB pages is asked nothing: one system call, no preference read
 */
public final class BigPages {
    private BigPages() {}

    static final long GAME_PAGE = 4096;
    static LongSupplier page = () -> Os.sysconf(OsConstants._SC_PAGESIZE);
    private static final Set<String> yes = new HashSet<>();   // also when the answer could not be stored: never asked twice in a row

    public static boolean asks(Context c, String titleId) { return page.getAsLong() > GAME_PAGE && !yes.contains(titleId) && !Prefs.bigPages(c, titleId); }

    /** goOn: the button's text; then: what it does; no: Cancel or Back */
    public static void ask(Activity a, String titleId, int goOn, Runnable then, Runnable no) {
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.big_pages_title)).setMessage(Tx.s(R.string.big_pages_text))
                .setPositiveButton(Tx.s(goOn), (d, w) -> { yes.add(titleId); Prefs.markBigPages(a, titleId); then.run(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), (d, w) -> no.run()).setOnCancelListener(d -> no.run()).show();
    }
}
