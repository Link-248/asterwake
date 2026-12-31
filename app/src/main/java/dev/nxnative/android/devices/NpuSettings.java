package dev.nxnative.android.devices;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.settings.DlssTune;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.settings.GameUpscaler;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.content.Context;
import java.util.function.Consumer;

public final class NpuSettings {
    public static final boolean AVAILABLE = BuildConfig.NX_HTP || BuildConfig.NX_HEXAGON;

    public static boolean enabled(Context c, String id) {
        if (!AVAILABLE) return false;
        if (Setting.NPU.own(c, id)) return Setting.NPU.get(c, id);
        // Honor choices made before the per-game switch was introduced.
        return Setting.NPU_MOTION.get(c, id) == 1
                || Setting.NPU_UPSCALER.own(c, id) && Setting.NPU_UPSCALER.get(c, id) > 0;
    }

    static void enable(Context c, String id, boolean on) {
        Setting.NPU.set(c, id, on);
    }

    public static Ui.Setting toggle(HomeScreen a, String id, Runnable again) {
        boolean checked = enabled(a, id);
        String note = Tx.s(R.string.npu_enable_note);
        if (checked) {
            NpuPolicy.Workloads tasks = workloads(a, id);
            // These are requests for the next launch. Only the game can
            // confirm which processor actually ran a frame.
            if (tasks.power != 0)
                note += "\n" + Tx.s(R.string.npu_fsr) + " · " + Tx.s(tasks.power == 2 ? R.string.npu_burst : R.string.npu_auto);
            if (tasks.motion)
                note += "\n" + Tx.s(R.string.npu_motion) + " · " + Tx.s(R.string.npu_dsp);
            if (tasks.mlfg) note += "\n" + Tx.s(R.string.npu_mlfg);
            if (!tasks.graphics(true, true)) {
                if (BuildConfig.NX_FSR4 && BuildConfig.NX_HTP) {
                    note += "\n" + Tx.s(R.string.game_picture) + " → ";
                    if (!tasks.upscale)
                        note += Tx.s(Prefs.dlssGame(id) ? R.string.common_game_upscaler : R.string.common_upscaler) + " → ";
                    note += Tx.s(R.string.npu_fsr) + (tasks.upscale ? " → " + Tx.s(R.string.npu_auto) : "");
                }
                if (BuildConfig.NX_HEXAGON)
                    note += canUseMotion(a) ? "\n" + Tx.s(R.string.game_picture) + " → "
                            + Tx.s(R.string.npu_motion) + " → " + Tx.s(R.string.npu_dsp)
                            : "\n" + Tx.s(R.string.home_settings) + " → " + Tx.s(R.string.settings_frame_generation)
                            + " → " + Tx.s(R.string.game_performance);
            }
        }
        return new Ui.Setting(a, "⚡", Tx.s(R.string.npu_enable), null)
                .toggle(a, checked, (button, on) -> {
                    if (on && NpuSetup.needed(a, wantsSupport(a, id))) NpuSetup.enable(a, wantsSupport(a, id));
                    else if (on) turnOn(a, id, again);
                    else { enable(a, id, false); again.run(); }
                }).note(note);
    }

    // Motion estimation alone runs without the companion. Every other feature needs it.
    private static boolean wantsSupport(Context c, String id) {
        NpuPolicy.Workloads tasks = workloads(c, id, true);
        return BuildConfig.NX_HTP && (tasks.needsSupport() || !tasks.motion);
    }

    /** After any setup: the switch goes on, and a game with nothing for the NPU to do is offered FSR 4.1 Lite. */
    public static void turnOn(HomeScreen a, String id, Runnable again) {
        enable(a, id, true);
        again.run();
        if (!BuildConfig.NX_FSR4 || !BuildConfig.NX_HTP || workloads(a, id).graphics(true, true)) return;
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.npu_fsr)).setMessage(Tx.s(R.string.npu_choose))
                .setNegativeButton(Tx.s(R.string.game_not_now), null)
                .setPositiveButton(Tx.s(R.string.settings_turn_on), (d, w) -> {
                    if (power(a, id) == 0) Setting.NPU_UPSCALER.set(a, id, 1);
                    if (Prefs.dlssGame(id)) GameUpscaler.dlssMode(a, id, DlssTune.MODE_FSR4);
                    else GameUpscaler.mode(a, id, GameUpscaler.MODE_FSR4);
                    again.run();
                }).show();
    }

    public static void offer(HomeScreen a, String id) {
        if (NpuSetup.missing(a, workloads(a, id))) NpuSetup.feature(a, false);
    }

    private static int power(Context c, String id) {
        return BuildConfig.NX_HTP ? Setting.NPU_UPSCALER.get(c, id) : 0;
    }

    private static boolean canUseMotion(Context c) {
        return NpuPolicy.canUseMotion(BuildConfig.NX_HEXAGON, Setting.FRAME_GENERATION.get(c), Setting.FRAME_QUALITY.get(c));
    }

    private static boolean canUseMlfg(Context c, String id) {
        return Prefs.dlssGame(id) && Setting.FRAME_GENERATION.get(c) && NpuDevice.mlfgArch() != 0;
    }

    public static NpuPolicy.Workloads workloads(Context c, String id) { return workloads(c, id, enabled(c, id)); }

    private static NpuPolicy.Workloads workloads(Context c, String id, boolean on) {
        boolean motion = on && canUseMotion(c) && Setting.NPU_MOTION.get(c, id) == 1;
        boolean mlfg = on && canUseMlfg(c, id) && Setting.NPU_FRAMES.get(c, id);
        return new NpuPolicy.Workloads(on, GameUpscaler.fsr4(c, id), power(c, id), motion, mlfg);
    }

    private static void choice(HomeScreen c, String id, Consumer<Ui.Setting> add, Runnable again, Setting<Integer> s,
                               String label, String[] names, String note) {
        int now = s.get(c, id);
        Ui.Setting row = new Ui.Setting(c, "⚡", label, v -> new PadFocus.Builder(c).setTitle(label)
                .setSingleChoiceItems(names, now, (d, i) -> {
                    s.set(c, id, i);
                    d.dismiss();
                    again.run();
                    if (i != 0 && s == Setting.NPU_UPSCALER) offer(c, id);
                }).show()).value(names[now]).chevron(c);
        add.accept(row.note(note));
    }
    public static void rows(HomeScreen c, String id, Consumer<Ui.Setting> add, Runnable again) {
        if (NpuSetup.missing(c, workloads(c, id)))
            add.accept(new Ui.Setting(c, "⚡", Tx.s(R.string.npu_support), v -> NpuSetup.feature(c, false))
                    .value(Tx.s(R.string.game_install)).chevron(c));
        NpuDevice.row(c, add, again);
        String gpu = Tx.s(R.string.npu_gpu);
        boolean mlfg = canUseMlfg(c, id);
        boolean selected = mlfg && Setting.NPU_FRAMES.get(c, id);
        if (!selected && BuildConfig.NX_HTP && GameUpscaler.fsr4(c, id))
            choice(c, id, add, again, Setting.NPU_UPSCALER, Tx.s(R.string.npu_fsr),
                    new String[]{gpu, Tx.s(R.string.npu_auto), Tx.s(R.string.npu_burst)}, Tx.s(R.string.game_experimental));
        if (mlfg)
            add.accept(new Ui.Setting(c, "⚡", Tx.s(R.string.npu_mlfg), null)
                    .toggle(c, selected, (button, on) -> {
                        Setting.NPU_FRAMES.set(c, id, on);
                        again.run();
                        if (on) offer(c, id);
                    }).note(Tx.s(R.string.game_experimental) + (selected && GameUpscaler.fsr4(c, id)
                            ? "\n" + Tx.s(R.string.npu_fsr) + " · " + gpu : "")));
        if (!selected && canUseMotion(c))
            choice(c, id, add, again, Setting.NPU_MOTION, Tx.s(R.string.npu_motion),
                    new String[]{gpu, Tx.s(R.string.npu_dsp)}, Tx.s(R.string.npu_motion_note));
    }
}
