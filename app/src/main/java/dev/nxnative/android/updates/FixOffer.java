package dev.nxnative.android.updates;

import dev.nxnative.android.R;
import dev.nxnative.android.base.LogDigest;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.Streams;
import dev.nxnative.android.settings.AdvancedSettings;
import dev.nxnative.android.settings.AdvancedTable;
import dev.nxnative.android.settings.FixFinder;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.RendererEnv;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;
import android.content.Context;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/**
 * The fix finder on the exit notice and its "What it means" page (ExitWatch): FixFinder's pick for the run's end, shown as a line and a button "Try: &lt;row&gt;". A tap sets
 * the Advanced row for the game (AdvancedSettings.set), the line says it applies at the next start and the button becomes Undo (Auto again). A fix is offered once per row
 * and game: it is remembered as offered when the notice shows it.
 */
final class FixOffer {
    private FixOffer() {}

    private static List<FixFinder.Fix> cache;

    static synchronized List<FixFinder.Fix> fixes(Context c) {
        if (cache == null) {
            try (InputStream in = c.getAssets().open(FixFinder.ASSET)) { cache = FixFinder.parse(new String(Streams.readAll(in), StandardCharsets.UTF_8)); }
            catch (IOException e) { cache = new ArrayList<>(); }
        }
        return cache;
    }

    private static FixFinder.State state(Context c, Map<String, String> rec) {
        return new FixFinder.State() {
            @Override public String own(String name, String titleId) { return AdvancedSettings.own(c, name, titleId); }
            @Override public boolean offered(String name, String titleId) { return Prefs.of(c).getBoolean(FixFinder.offeredKey(name, titleId), false); }
            @Override public boolean softTextures(String titleId) { return "1".equals(rec.get("soft_textures")) || "1".equals(rec.get("soft_blocked")); }
        };
    }

    /** Advice only. A saved On choice can override Strong even after a foreground memory kill. */
    static String memoryTip(Context c, String id) {
        int recommended = Prefs.ramSaverDefault(c, id);
        if (recommended != 2) return "";
        Prefs.MemoryDefaults tip = Prefs.memoryDefaults(c, id, recommended, RendererEnv.extraLines(c, id));
        if (tip == null) return "";
        String text = "\n\n" + Tx.s(R.string.game_recommended_for_this_phone);
        if (tip.saver) text += "\n" + Tx.s(R.string.game_ram_saver) + " › " + Tx.s(R.string.game_default_value, Tx.s(R.string.game_ram_saver_strong));
        if (tip.detail) text += "\n" + Tx.s(R.string.game_texture_detail) + " › " + Tx.s(R.string.game_automatic);
        return text;
    }

    /** The fix for this end (v: the log's digest, rec: the exit record), or null; a fix found is remembered as offered for the game */
    static FixFinder.Fix find(Context c, LogDigest.Verdict v, Map<String, String> rec) {
        if (v == null) return null;
        String id = rec.get("title");
        FixFinder.Fix f = FixFinder.pick(fixes(c), AdvancedSettings.table(c, id), FixFinder.key(v.rule, v.kind), id, state(c, rec));
        if (f != null) Prefs.of(c).edit().putBoolean(FixFinder.offeredKey(f.name, id), true).apply();
        return f;
    }

    /** The line and the button under a dialog's message, for a fix find returned; nothing when there is none, or the row is no longer Auto (set on the other dialog) */
    static LinearLayout add(Context c, AlertDialog.Builder b, FixFinder.Fix f, Map<String, String> rec) {
        String id = rec.get("title");
        AdvancedTable.Row r = f == null ? null : FixFinder.row(AdvancedSettings.table(c, id), f, id);
        if (r == null || !FixFinder.applicable(state(c, rec), f, id)) return null;
        String target = FixFinder.target(f, id);
        LinearLayout box = new LinearLayout(c);
        box.setOrientation(LinearLayout.VERTICAL);
        int pad = Ui.dp(c, 20);
        box.setPadding(pad, Ui.dp(c, 4), pad, 0);
        TextView line = Ui.add(box, Ui.small(c, FixFinder.offerText(r, f)), 0);
        Button[] btn = new Button[1];
        boolean[] set = new boolean[1];
        btn[0] = Ui.add(box, Ui.button(c, FixFinder.button(r), Ui.Kind.TONAL, x -> {
            set[0] = !set[0];
            AdvancedSettings.set(c, f.name, target, set[0] ? f.value : null);
            line.setText(set[0] ? FixFinder.doneText(r, f, rec.get("name")) : FixFinder.offerText(r, f));
            btn[0].setText(set[0] ? Tx.s(R.string.err_undo) : FixFinder.button(r));
        }), 8);
        b.setView(box);
        return box;
    }
}
