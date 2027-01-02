package dev.nxnative.android.controllers;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.Game;
import dev.nxnative.android.settings.PadMap;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.app.AlertDialog;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;
import java.util.function.Consumer;

/**
 * The Button mapping editor (PadMap): a row per Switch button with the controller button that presses it; a tap waits for a press on the controller ("press a
 * button") and puts that button there, swapping with the one it replaces. Save stores the map (DM_PAD_MAP for the next start), Reset to default drops it.
 * Settings has the default for every game and may have one for a single controller, which wins over it; a game's own (Game settings) wins over both. The on-screen controls are not changed.
 */
public final class PadMapUi {
    private PadMapUi() {}

    /** Settings › Button mapping: for every controller, or for one of those connected */
    public static void forDefault(Activity a, Runnable done) {
        List<InputDevice> pads = new ArrayList<>();
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (PadKeys.gamepadLike(d) && d.hasKeys(KeyEvent.KEYCODE_BUTTON_A)[0]) pads.add(d);
        }
        if (pads.isEmpty()) { forAll(a, done); return; }
        String[] names = new String[pads.size() + 1];
        names[0] = Tx.s(R.string.game_every_controller);
        for (int i = 0; i < pads.size(); i++) {
            String spec = Prefs.controllerMap(a, pads.get(i).getDescriptor());
            names[i + 1] = pads.get(i).getName() + (spec.isEmpty() ? "" : " · " + PadMap.summary(spec, labelled(pads.get(i))));
        }
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.common_button_mapping)).setItems(names, (x, w) -> { if (w == 0) forAll(a, done); else forController(a, pads.get(w - 1), done); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** One controller's own, for every game without a mapping of its own; it starts from the common one */
    private static void forController(Activity a, InputDevice pad, Runnable done) {
        String key = pad.getDescriptor(), own = Prefs.controllerMap(a, key);
        edit(a, Tx.s(R.string.common_button_mapping), pad.getName() + ": " + Tx.s(R.string.game_for_every_game_without_its), own.isEmpty() ? Setting.BUTTON_MAP.get(a) : own, labelled(pad),
                spec -> { Prefs.controllerMap(a, key, spec); done.run(); }, Tx.s(R.string.game_reset_to_default), () -> { Prefs.controllerMap(a, key, ""); done.run(); });
    }

    private static int labelled(InputDevice pad) { return PadKeys.usesThorLabels(pad) ? 1 : 0; }

    private static void forAll(Activity a, Runnable done) {
        edit(a, Tx.s(R.string.common_button_mapping), Tx.s(R.string.game_for_every_game_without_its), Setting.BUTTON_MAP.get(a), labelled(Setting.XBOX_LABELS.get(a)),
                spec -> { Setting.BUTTON_MAP.set(a, spec); done.run(); }, Tx.s(R.string.game_reset_to_default), () -> { Setting.BUTTON_MAP.set(a, ""); done.run(); });
    }

    /** Game settings › Button mapping: this game's own; Reset follows Settings again */
    public static void forGame(Activity a, Game g, Runnable done) {
        String id = g.titleId;
        edit(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_button_mapping), g.name), Tx.s(R.string.game_mapping_for_game_only, g.name), Setting.BUTTON_MAP.get(a, id),
                labelled(Setting.XBOX_LABELS.get(a, id)), spec -> { Setting.BUTTON_MAP.set(a, id, spec); done.run(); }, Tx.s(R.string.game_reset_to_default), () -> { Setting.BUTTON_MAP.set(a, id, null); done.run(); });
    }

    /** The value a settings row shows */
    public static String label(Activity a, String titleId) {
        if (titleId == null) return PadMap.summary(Setting.BUTTON_MAP.get(a), labelled(Setting.XBOX_LABELS.get(a)));
        return PadMap.gameLabel(Setting.BUTTON_MAP.own(a, titleId), Setting.BUTTON_MAP.get(a, titleId), labelled(Setting.XBOX_LABELS.get(a, titleId)));
    }

    /** On the Thor, show the built-in pad's defaults before the player starts remapping buttons. */
    private static int labelled(int xboxButtons) {
        if (xboxButtons == 2) return 2;
        if ("AYN Thor".equals(android.os.Build.MODEL)) {
            for (int id : InputDevice.getDeviceIds()) {
                if (PadKeys.usesThorLabels(InputDevice.getDevice(id))) return 1;
            }
        }
        return 0;
    }

    private static void edit(Activity a, String title, String note, String spec, int labelled, Consumer<String> save, String resetName, Runnable reset) {
        PadMap m = PadMap.parse(spec, labelled);
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(Ui.small(a, note + " " + Tx.s(R.string.game_tap_a_switch_button)));
        Ui.Setting[] rows = new Ui.Setting[PadMap.SWITCH.length];
        Runnable refresh = () -> { for (int sw : PadMap.EDIT_ORDER) rows[sw].value(Tx.s(R.string.game_controller_colon, m.pressedBy(sw))); };
        for (int sw : PadMap.EDIT_ORDER) {
            rows[sw] = new Ui.Setting(a, "🎮", Tx.s(R.string.game_switch_button, PadMap.SWITCH_NAMES[sw]), v -> capture(a, sw, src -> { m.assign(src, sw); refresh.run(); })).chevron(a);
            Ui.add(box, rows[sw].view, 0);
        }
        refresh.run();
        Ui.sheet(a, title, box).setPositiveButton(Tx.s(R.string.game_save), (x, w) -> save.accept(m.edited() ? m.spec() : ""))
                .setNeutralButton(resetName, (x, w) -> reset.run()).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** Waits for one controller button (a key, an analog trigger past half way, or the hat) and hands its source on; Back or Cancel ends it */
    private static void capture(Activity a, int sw, java.util.function.IntConsumer picked) {
        FrameLayout f = new FrameLayout(a);
        TextView t = Ui.small(a, Tx.s(R.string.game_press_button_for_switch, PadMap.SWITCH_NAMES[sw]));
        t.setTextSize(16);
        f.addView(t);
        f.setFocusable(true);
        f.setFocusableInTouchMode(true);
        AlertDialog d = Ui.sheet(a, Tx.s(R.string.game_switch_button, PadMap.SWITCH_NAMES[sw]), f).setNegativeButton(Tx.s(R.string.common_cancel), null).create();
        boolean[] done = {false};
        java.util.function.IntConsumer take = src -> {
            if (done[0] || src < 0) return;
            done[0] = true;
            picked.accept(src);
            d.dismiss();
        };
        d.setOnKeyListener((x, code, e) -> {   // before the dialog's views: the D-pad would move the focus, B would close it
            int src = PadMap.sourceOfKey(PadKeys.joyKey(e, false).getKeyCode());
            if (src < 0) return false;   // Back, a keyboard key: the dialog's own
            if (e.getAction() == KeyEvent.ACTION_UP) take.accept(src);
            return true;
        });
        f.setOnGenericMotionListener((v, e) -> {
            if ((e.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK || e.getAction() != MotionEvent.ACTION_MOVE) return false;
            if (Math.max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE)) > 0.5f) take.accept(PadMap.source("BUTTON_L2"));
            else if (Math.max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS)) > 0.5f) take.accept(PadMap.source("BUTTON_R2"));
            else if (e.getAxisValue(MotionEvent.AXIS_HAT_X) < -0.5f) take.accept(PadMap.source("DPAD_LEFT"));
            else if (e.getAxisValue(MotionEvent.AXIS_HAT_X) > 0.5f) take.accept(PadMap.source("DPAD_RIGHT"));
            else if (e.getAxisValue(MotionEvent.AXIS_HAT_Y) < -0.5f) take.accept(PadMap.source("DPAD_UP"));
            else if (e.getAxisValue(MotionEvent.AXIS_HAT_Y) > 0.5f) take.accept(PadMap.source("DPAD_DOWN"));
            return true;
        });
        d.setOnShowListener(x -> f.requestFocus());
        d.show();
    }
}
