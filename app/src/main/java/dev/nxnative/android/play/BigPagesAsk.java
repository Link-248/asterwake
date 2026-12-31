package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.R;
import dev.nxnative.android.settings.BigPages;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;

/** The question of {@link BigPages} before a game starts, on a screen of its own in the game's process: GameActivity has made nothing yet, and starts again after "Start anyway" */
public final class BigPagesAsk extends Activity {
    private static final int GRANTS = Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION;

    /** Shows the question in place of a game's screen that is being created */
    public static void instead(Activity game) { go(game, BigPagesAsk.class); }

    private static void go(Activity from, Class<? extends Activity> to) {
        Intent i = new Intent(from.getIntent()).setClass(from, to).setFlags(Intent.FLAG_ACTIVITY_NEW_TASK | (from.getIntent().getFlags() & GRANTS));
        from.finishAndRemoveTask();
        from.startActivity(i);
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        BigPages.ask(this, String.valueOf(getIntent().getStringExtra("title_id")), R.string.home_start_anyway, () -> go(this, GameActivity.class), this::finishAndRemoveTask);
    }
}
