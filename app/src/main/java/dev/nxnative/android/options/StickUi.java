package dev.nxnative.android.options;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.settings.SettingLabels;
import dev.nxnative.android.ui.AppVolume;
import dev.nxnative.android.ui.StepSlider;
import dev.nxnative.android.ui.Ui;

import java.util.function.Consumer;

/** The gamepad sticks' dead zone and sensitivity (Setting.DEAD_ZONE, Setting.STICK_SENSITIVITY): a row each in Settings (g null) and on a game's page, in steps of 5 % and 10 % */
public final class StickUi {
    private static final int DEAD_STEP = 5, SENS_STEP = 10;

    private StickUi() {}

    /** lo, lo + step .. hi, as "<n> %" */
    static String[] names(int lo, int hi, int step) {
        String[] out = new String[(hi - lo) / step + 1];
        for (int i = 0; i < out.length; i++) out[i] = AppVolume.percent(lo + i * step);
        return out;
    }

    /** The step nearest to pct */
    static int stepOf(int pct, int lo, int step) { return Math.round((pct - lo) / (float) step); }

    public static Ui.Setting deadzone(HomeScreen a, Game g, Runnable done) {
        String id = g == null ? null : g.titleId;
        return row(a, g, "🕹️", R.string.common_stick_dead_zone, R.string.help_stick_dead_zone, 0, Prefs.DEADZONE_MAX, DEAD_STEP,
                g == null ? Setting.DEAD_ZONE.get(a) : Setting.DEAD_ZONE.get(a, id), Setting.DEAD_ZONE.get(a), g == null || Setting.DEAD_ZONE.own(a, id),
                pct -> { if (g == null) Setting.DEAD_ZONE.set(a, pct); else Setting.DEAD_ZONE.set(a, id, pct); }, done);
    }

    public static Ui.Setting sensitivity(HomeScreen a, Game g, Runnable done) {
        String id = g == null ? null : g.titleId;
        return row(a, g, "🎚️", R.string.common_stick_sensitivity, R.string.help_stick_sensitivity, Prefs.STICK_MIN, Prefs.STICK_MAX, SENS_STEP,
                g == null ? Setting.STICK_SENSITIVITY.get(a) : Setting.STICK_SENSITIVITY.get(a, id), Setting.STICK_SENSITIVITY.get(a), g == null || Setting.STICK_SENSITIVITY.own(a, id),
                pct -> { if (g == null) Setting.STICK_SENSITIVITY.set(a, pct); else Setting.STICK_SENSITIVITY.set(a, id, pct); }, done);
    }

    private static Ui.Setting row(HomeScreen a, Game g, String icon, int label, int help, int lo, int hi, int step, int now, int settings, boolean own,
                                  Consumer<Integer> set, Runnable done) {
        Ui.Setting row = new Ui.Setting(a, icon, Tx.s(label), null).note(Tx.s(help)).chevron(a);
        row.value(g == null ? AppVolume.percent(now) : SettingLabels.ownLabel(own, AppVolume.percent(now)));
        int[] at = {stepOf(now, lo, step)};
        row.view.setOnClickListener(v -> StepSlider.dialog(a, Tx.s(label), g == null ? "" : " · " + g.name, names(lo, hi, step), at[0],
                AppVolume.percent(lo), AppVolume.percent(hi), g == null ? null : AppVolume.percent(settings), own, i -> {
                    if (i != null) at[0] = i;
                    set.accept(i == null ? null : lo + i * step);
                    if (g == null) row.value(AppVolume.percent(lo + i * step));
                }, done));
        return row;
    }
}
