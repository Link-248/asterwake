package dev.nxnative.android.ui;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;

import android.app.AlertDialog;
import android.content.Context;
import android.view.Gravity;
import android.view.View;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;

import java.util.function.Consumer;

/** A setting with steps in the Groups look: a list to pick from while the steps are few, else one big value with less and more around it (volume, motion) */
public final class GroupsSteps {
    private static final int LIST_MAX = 7;

    private GroupsSteps() {}

    /** first: the words for "no own choice" (picked gets null), or null; own: the setting has its own choice; first's step is atFirst */
    public static void dialog(Context c, String title, String[] names, int index, String first, int atFirst, boolean own, Consumer<Integer> set, Runnable done) {
        if (names.length <= LIST_MAX) list(c, title, names, index, first, own, set, done);
        else slider(c, title, names, index, first, atFirst, own, set, done);
    }

    private static void list(Context c, String title, String[] names, int index, String first, boolean own, Consumer<Integer> set, Runnable done) {
        int lead = first == null ? 0 : 1;
        String[] labels = new String[names.length + lead];
        if (first != null) labels[0] = first;
        System.arraycopy(names, 0, labels, lead, names.length);
        new PadFocus.Builder(c).setTitle(title).setSingleChoiceItems(labels, first != null && !own ? 0 : index + lead, (x, w) -> {
            set.accept(w < lead ? null : w - lead);
            x.dismiss();
            done.run();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private static void slider(Context c, String title, String[] names, int index, String first, int atFirst, boolean own, Consumer<Integer> set, Runnable done) {
        Slab s = GroupsDialog.slab(c);
        LinearLayout box = new LinearLayout(c), row = new LinearLayout(c);
        box.setOrientation(LinearLayout.VERTICAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        TextView value = new TextView(c);
        s.style(value, s.wide ? 40 : 48, Look.hi(), Slab.HEAVY);
        value.setGravity(Gravity.CENTER);
        SeekBar bar = new SeekBar(c);
        CheckBox std = first == null ? null : new CheckBox(c);
        bar.setMax(names.length - 1);
        bar.setProgress(index);
        bar.setContentDescription(title);
        value.setText(names[bar.getProgress()]);
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar b, int v, boolean user) {
                value.setText(names[v]);
                if (user && std != null) std.setChecked(false);   // moving it is a choice of its own
            }
            @Override public void onStartTrackingTouch(SeekBar b) {}
            @Override public void onStopTrackingTouch(SeekBar b) {}
        });
        Consumer<Integer> by = n -> {
            if (std != null) std.setChecked(false);
            bar.setProgress(bar.getProgress() + n);
        };
        row.addView(step(s, "\u2212", v -> by.accept(-1)));
        row.addView(value, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        row.addView(step(s, "+", v -> by.accept(1)));
        box.addView(row);
        LinearLayout.LayoutParams under = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        under.topMargin = s.px(12);
        box.addView(bar, under);
        if (std != null) {
            std.setText(first);
            std.setChecked(!own);
            std.setOnCheckedChangeListener((b, on) -> { if (on && atFirst >= 0) bar.setProgress(atFirst); });
            box.addView(std, new LinearLayout.LayoutParams(under));
        }
        AlertDialog d = new PadFocus.Builder(c).setTitle(title).setView(box)
                .setPositiveButton(android.R.string.ok, (x, w) -> { set.accept(std != null && std.isChecked() ? null : bar.getProgress()); done.run(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        if (HintBar.hasPad(c)) d.getWindow().getDecorView().post(bar::requestFocus);
    }

    private static View step(Slab s, String sign, View.OnClickListener act) {
        Slab.Btn b = new Slab.Btn(s, sign, Skin.Kind.PLAIN, 28, 0, act);
        b.setLayoutParams(new LinearLayout.LayoutParams(s.px(64), s.px(48)));
        return b;
    }
}
