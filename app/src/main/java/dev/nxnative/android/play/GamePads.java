package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.controllers.JoyCons;
import dev.nxnative.android.controllers.PadKeys;
import dev.nxnative.android.controllers.PadMotion;
import dev.nxnative.android.controllers.PadOrder;
import dev.nxnative.android.controllers.Rumble;
import dev.nxnative.android.settings.PadPanel;
import dev.nxnative.android.settings.Prefs;
import dev.nxnative.android.settings.Setting;

import android.content.Context;
import android.hardware.input.InputManager;
import android.os.Handler;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;

import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;

public final class GamePads {
    private final GameActivity act;
    private final Handler ui;

    public GamePads(GameActivity act, Handler ui) {
        this.act = act;
        this.ui = ui;
    }

    private SidePanel panel;
    private final HashSet<Integer> pads = new HashSet<>();   // the gamepads with a player: the on-screen controls hide while there is one
    private JoyCons joys = new JoyCons(false);   // the Joy-Con connected, and which two are one player (hostSetup)
    private boolean halfLost;   // player 1's pair lost a Joy-Con: padLost pauses
    private PadOrder order;   // which gamepad gets a player, and which is player 1 (hostSetup)
    // The in-game panel with a controller (PadPanel): the open / close combination; the pad keys the host holds down (released when the panel opens: releaseGameInput),
    // and the keys the panel took a press of (their release is the panel's too, also after it closed)
    private PadPanel.Combo combo = new PadPanel.Combo(PadPanel.OPEN_BOTH);
    private final HashMap<Integer, HashSet<Integer>> gameKeys = new HashMap<>();
    private final HashSet<Integer> panelKeys = new HashSet<>();
    private final Runnable comboHeld = () -> { if (panel != null && combo.fire(android.os.SystemClock.uptimeMillis())) panel.padToggle(); };
    private PadMotion padMotion;   // a gamepad's own gyroscope and accelerometer as its player's six-axis sensor (PadMotion), the phone's own sensors stay the host's
    private volatile Rumble rumble;   // the game's vibration on the controller's or the phone's vibrator
    private InputManager inputManager;
    private boolean input;
    private TouchControls controls;

    public void bind(TouchControls controls, SidePanel panel, String id) {
        this.controls = controls;
        this.panel = panel;
        combo = new PadPanel.Combo(Setting.PANEL_BUTTON.get(act, id));   // Settings › Controller: in-game panel
        String padSpec = Setting.BUTTON_MAP.get(act, id);
        int padLabels = Setting.XBOX_LABELS.get(act, id) == 2 ? 2 : 0;
        panel.padButtons(PadPanel.confirmBack(padSpec, padLabels), PadPanel.confirmBack(padSpec, padLabels == 2 ? 2 : 1));
        panel.onOpen = this::releaseGameInput;
    }

    public void startRumble(String id) {
        // Rumble (Game settings, Settings) once the host has its environment and the log (Native.start): its DM_RUMBLE / DM_RUMBLE_GAIN are read then, and the
        // setup lines reach the game's log. Pads registered before get their vibrator now
        if (Setting.RUMBLE.get(act, id)) { rumble = new Rumble(act); if (!rumble.start()) rumble = null; else rumble.reroute(pads, joys); }
    }

    public void listen() {
        inputManager = (InputManager) act.getSystemService(Context.INPUT_SERVICE);
        inputManager.registerInputDeviceListener(act, ui);
        joys = new JoyCons(Setting.JOY_PAIR.get(act));
        padMotion = new PadMotion(joys);
        order = new PadOrder(new PadOrder.Host() {
            @Override public int add(PadOrder.Pad p) {
                int pl = Native.deviceAdded(p.id, p.name, PadKeys.usesThorLabels(InputDevice.getDevice(p.id)));
                String own = Setting.BUTTON_MAP.own(act, act.titleId()) ? "" : Prefs.controllerMap(act, p.key);   // a game's own mapping holds for every controller
                if (!own.isEmpty()) Native.deviceMap(p.id, own);
                if (pl >= 0 && joys.paired(p.id)) Native.devicePair(p.id, true);
                if (pl >= 0) padConnected(p.id);
                return pl;
            }
            @Override public int first(PadOrder.Pad p) {
                int pl = Native.deviceFirst(p.id, p.name);
                if (pl == 0 && rumble != null) rumble.reroute(pads, joys);   // two players traded devices: each gets its device's vibrator
                return pl;
            }
            @Override public int player(int id) { return Native.devicePlayer(id); }
        }, Setting.PLAYER_ONE.get(act));
        ui.postDelayed(padPlayers, 1000);
        java.util.List<PadOrder.Pad> now = new java.util.ArrayList<>();
        int[] ids = inputManager.getInputDeviceIds();
        for (int id : ids) { int side = PadKeys.joySide(InputDevice.getDevice(id)); if (side >= 0) joys.add(id, side); }   // first, so two Joy-Con come as one
        for (int id : ids) { InputDevice d = InputDevice.getDevice(id); if (PadKeys.gamepadLike(d) && joys.host(id) == id) now.add(pad(d)); }
        order.start(now);   // best first: an external controller is player 1 before a phone's own gamepad-like device (PadOrder)
    }

    public void release() {
        if (rumble != null) rumble.stopAll();
        if (padMotion != null) { padMotion.release(); padMotion = null; }
        if (inputManager != null) inputManager.unregisterInputDeviceListener(act);
    }

    public void hostInput() { input = Native.hasInput(); }
    public boolean connected() { return !pads.isEmpty(); }
    public void startMotion() { padMotion.resume(); }
    public void resumeMotion() { if (padMotion != null) padMotion.resume(); }
    public void pauseMotion() { if (padMotion != null) padMotion.pause(); }
    public void stopRumble() { if (rumble != null) rumble.stopAll(); }

    /**
     * The in-game panel's Rumble: kept for this game (the same setting as Game settings › Rumble) and applied at once. Off mutes the listener (the host's listener is
     * set once a process: Native.setRumbleListener), on unmutes it, or starts it when the game started with rumble off
     */
    public void rumble(boolean on) {
        Setting.RUMBLE.set(act, act.titleId(), on);
        if (!act.started()) return;
        if (rumble == null && on) {
            Rumble r = new Rumble(act);
            if (r.start()) { rumble = r; r.reroute(pads, joys); }
        }
        if (rumble != null) { rumble.mute(!on); Native.note("rumble: " + (on ? "on" : "off") + " (the in-game panel)"); }
    }

    /** The in-game panel's Player 1 choice: the gamepads connected, the one on player 1 (null: none) */
    public java.util.List<PadOrder.Pad> gamepads() { return order != null ? order.known() : java.util.Collections.emptyList(); }
    public PadOrder.Pad playerOne() { return order != null ? order.first() : null; }
    /** Player 1: this device from now on and at later starts (a descriptor; "" = automatic, PadOrder) */
    public void choosePlayerOne(String key) {
        Setting.PLAYER_ONE.set(act, key);
        if (order == null) return;
        order.choose(key);
        PadOrder.Pad one = order.first();
        Native.note("input: player 1 " + (key.isEmpty() ? "automatic" : "chosen") + " (the in-game panel): " + (one != null ? one.name : "no gamepad"));
    }

    /**
     * The panel opens over the running game: every pad button the host holds is released and every stick and trigger centred, so the game sees no press stuck
     * while the panel takes the controller (their releases go to the panel)
     */
    private void releaseGameInput() {
        if (!input) return;
        releaseMouse();
        for (Map.Entry<Integer, HashSet<Integer>> d : gameKeys.entrySet()) for (int k : d.getValue()) Native.key(joys.host(d.getKey()), k, false);
        gameKeys.clear();
        for (Map.Entry<Integer, int[]> d : deviceAxes.entrySet())
            if (order != null && order.plays(joys.host(d.getKey())) && d.getValue().length > 0) Native.axes(joys.host(d.getKey()), d.getValue(), new float[d.getValue().length]);
    }

    private static boolean gamepad(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                || (source & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD;
    }

    /** What PadOrder ranks a device by: external, gamepad buttons with a stick, a vendor ID; never its name */
    private PadOrder.Pad pad(InputDevice d) {
        if (joys.pairs() && joys.side(d.getId()) >= 0) {   // one name for a pair and for each of its Joy-Con, so the host gives the one that stays, or comes back, the same player
            InputDevice left = joys.paired(d.getId()) ? InputDevice.getDevice(joys.half(d.getId(), JoyCons.LEFT)) : d;
            return new PadOrder.Pad(joys.host(d.getId()), (left != null ? left : d).getDescriptor(), JoyCons.NAME, d.isExternal(), joys.paired(d.getId()), d.getVendorId());
        }
        boolean[] keys = d.hasKeys(KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_B);
        boolean full = keys[0] && keys[1] && d.getMotionRange(MotionEvent.AXIS_X, InputDevice.SOURCE_JOYSTICK) != null
                && d.getMotionRange(MotionEvent.AXIS_Y, InputDevice.SOURCE_JOYSTICK) != null;
        return new PadOrder.Pad(d.getId(), d.getDescriptor(), d.getName(), d.isExternal(), full, d.getVendorId());
    }

    /** Two Joy-Con are one player from now on: lead has the device id the host knows them by; other had a player of its own when it waited for a partner */
    private void joinPair(int lead, int other) {
        InputDevice d = InputDevice.getDevice(lead);
        if (d == null) return;   // it is going too: its removal comes next
        if (order.plays(other)) { Native.deviceRemoved(other); order.removed(other); pads.remove(other); }
        halfLost = false;
        deviceAxes.remove(lead); deviceAxes.remove(other);
        order.replace(pad(d));
        Native.devicePair(lead, true);
        if (rumble != null) rumble.reroute(pads, joys, lead);
        if (pads.contains(lead)) padMotion.attach(other);
        Native.note("input: two Joy-Con are one player (devices " + lead + " and " + other + ")");
    }
    /** One Joy-Con of a pair went: the other keeps the player alone, or joins one that waits. lead: the id the host knew the pair by */
    private void halfGone(int gone, int lead, int stays, PadOrder.Pad one) {
        deviceAxes.remove(gone); deviceAxes.remove(stays); gameKeys.remove(gone); gameKeys.remove(stays);
        if (padMotion != null) padMotion.detach(gone);
        InputDevice d = InputDevice.getDevice(stays);
        if (lead == gone) {
            Native.deviceRemoved(gone); order.removed(gone); pads.remove(gone);
            if (d != null) order.connected(pad(d));
            controls.setGamepad(!pads.isEmpty());
        } else {
            Native.devicePair(lead, false);
            if (d != null) order.replace(pad(d));
        }
        if (rumble != null) rumble.reroute(pads, joys, stays);
        int waiting = joys.match(stays);
        if (waiting >= 0) joinPair(waiting, stays);
        else if (one != null && one.id == lead) { halfLost = true; ui.removeCallbacks(padLost); ui.postDelayed(padLost, PAD_LOST_MS); }
    }

    /** A pad key that gives a device without a player one (the keys the host takes: gamepad buttons and the D-pad) */
    private static boolean padKey(int code) {
        return KeyEvent.isGamepadButton(code) || code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN || code == KeyEvent.KEYCODE_DPAD_LEFT
                || code == KeyEvent.KEYCODE_DPAD_RIGHT || code == KeyEvent.KEYCODE_DPAD_CENTER;
    }

    /**
     * The host moves a controller to another player when the game does not read its own (input_android.c fill: after a connect or a disconnect, when the game's supported
     * npads change, when its controller applet opens), so the players are looked at once a second and the rumble follows them
     */
    private final Runnable padPlayers = new Runnable() {
        @Override public void run() {
            if (rumble != null) rumble.reroute(pads, joys);
            ui.postDelayed(this, 1000);
        }
    };

    public void onInputDeviceAdded(int id) {
        InputDevice d = InputDevice.getDevice(id);
        deviceAxes.remove(id);
        if (order == null || !PadKeys.gamepadLike(d)) return;
        int side = PadKeys.joySide(d), lead = side >= 0 ? joys.add(id, side) : -1;
        if (lead >= 0 && lead != id) joinPair(lead, id); else order.connected(pad(d));
    }
    public void onInputDeviceRemoved(int id) {
        PadOrder.Pad one = order == null ? null : order.first();
        int lead = joys.host(id), stays = joys.remove(id);
        if (stays >= 0 && order != null) { halfGone(id, lead, stays, one); return; }
        Native.deviceRemoved(id); deviceAxes.remove(id);
        if (padMotion != null) padMotion.detach(id);
        if (order != null) order.removed(id);
        if (pads.remove(id)) {
            controls.setGamepad(!pads.isEmpty());
            if (rumble != null) rumble.reroute(pads, joys);
        }
        if (one != null && one.id == id && one.external) { ui.removeCallbacks(padLost); ui.postDelayed(padLost, PAD_LOST_MS); }
    }
    /**
     * Player 1's controller went (its battery, out of range, unplugged) and no controller has its place: the game pauses, as the console's games do with its controller screen, and
     * does not run on with nobody playing. A tap, or A / Start on any controller, continues. The delay is for one that comes back at once or as a new device
     */
    private final Runnable padLost = this::pauseIfLost;
    private void pauseIfLost() {
        PadOrder.Pad now = order.first();
        boolean half = halfLost; halfLost = false;
        if (now != null && now.external && !half || !act.resumedNow() || act.paused() || act.stopping() || controls.editing() || CtrlScreen.showing()) return;
        Native.note("player 1's controller went: the game is paused");
        act.pause();
    }
    private static final long PAD_LOST_MS = 1500;
    private void padConnected(int id) {
        if (!pads.add(id)) return;
        controls.setGamepad(true);
        if (rumble != null) rumble.reroute(pads, joys);
        if (padMotion == null) return;
        if (!joys.paired(id)) { padMotion.attach(id); return; }
        padMotion.attach(joys.half(id, JoyCons.LEFT)); padMotion.attach(joys.half(id, JoyCons.RIGHT));
    }
    public void onInputDeviceChanged(int id) {
        deviceAxes.remove(id);
        if (padMotion != null) padMotion.changed(id);
        if (rumble != null && pads.contains(joys.host(id))) rumble.reroute(pads, joys, joys.host(id));
        if (order != null && joys.side(id) < 0 && PadKeys.joySide(InputDevice.getDevice(id)) >= 0) onInputDeviceAdded(id);   // a Joy-Con whose motion sensors Android listed before its buttons
    }

    public KeyEvent joyKey(KeyEvent raw) { return PadKeys.joyKey(raw, joys.paired(raw.getDeviceId())); }

    public boolean key(KeyEvent e) {
        int device = joys.host(e.getDeviceId());   // the id the host knows it by
        // A controller opens the in-game menu and closes it or the panel (PadPanel.Combo: Home, or − and + held; Settings › Controller: in-game panel); while it is open the pad moves
        // through it and the game gets no pad keys. A key the panel took a press of stays the panel's until it comes up
        int k = e.getKeyCode();
        boolean down = e.getAction() == KeyEvent.ACTION_DOWN, up = e.getAction() == KeyEvent.ACTION_UP;
        if (gamepad(e.getSource()) || k == KeyEvent.KEYCODE_BUTTON_MODE) {
            int c = combo.key(k, down, e.getRepeatCount(), e.getEventTime());
            if (c == PadPanel.TOGGLE) { panel.padToggle(); return true; }
            if (c == PadPanel.EAT) { if (up) panelKeys.remove(k); return true; }   // the pair's release after it fired (the panel may have taken its press)
            long due = combo.due();
            ui.removeCallbacks(comboHeld);
            if (due >= 0) ui.postAtTime(comboHeld, due);   // the event's time is uptimeMillis
        }
        if (panel.isOpen() && gamepad(e.getSource())) {
            boolean took = panel.padKey(e);
            if (took && down) panelKeys.add(k);
            if (up) panelKeys.remove(k);
            return took;
        }
        if (gamepad(e.getSource()) && panelKeys.contains(k)) { if (up) panelKeys.remove(k); return true; }
        if (act.paused() && gamepad(e.getSource())) {   // paused: A or Start continues; no pad key reaches the game
            if (e.getAction() == KeyEvent.ACTION_UP && (e.getKeyCode() == KeyEvent.KEYCODE_BUTTON_A || e.getKeyCode() == KeyEvent.KEYCODE_BUTTON_START)) act.unpause();
            return true;
        }
        // Back from the phone and keyboard keys stay with the launcher: the host takes only pad buttons
        // A device without a player gets one from its first pad key (PadOrder.active: a phone's own gamepad-like device that never sends one takes none)
        if (input && gamepad(e.getSource()) && e.getDevice() != null && !e.getDevice().isVirtual()
                && (e.getAction() == KeyEvent.ACTION_DOWN || e.getAction() == KeyEvent.ACTION_UP)
                && (order.plays(device) || e.getAction() == KeyEvent.ACTION_DOWN && padKey(e.getKeyCode()) && order.active(pad(e.getDevice())))
                && Native.key(device, e.getKeyCode(), e.getAction() == KeyEvent.ACTION_DOWN)) {
            HashSet<Integer> held = gameKeys.computeIfAbsent(e.getDeviceId(), x -> new HashSet<>());
            if (down) held.add(k); else held.remove(k);
            padConnected(device);
            return true;
        }
        // A keyboard, in a game that reads one: every key a USB keyboard has goes to the game, as on the console
        InputDevice d = e.getDevice();
        if (input && !act.paused() && !panel.isOpen() && !controls.editing() && (down || up) && e.getScanCode() != 0 && d != null && !d.isVirtual()
                && d.getKeyboardType() == InputDevice.KEYBOARD_TYPE_ALPHABETIC && !PadKeys.gamepadLike(d) && Native.keyboard(e.getScanCode(), down, e.getMetaState())) return true;
        return false;
    }

    // The axes the host reads (input_map.h), and per device the ones it has (InputDevice.getMotionRange): absent axes would read 0 and pull a stick or trigger back
    private static final int[] AXES = {MotionEvent.AXIS_X, MotionEvent.AXIS_Y, MotionEvent.AXIS_Z, MotionEvent.AXIS_RZ, MotionEvent.AXIS_RX, MotionEvent.AXIS_RY,
            MotionEvent.AXIS_HAT_X, MotionEvent.AXIS_HAT_Y, MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS, MotionEvent.AXIS_BRAKE};
    private final HashMap<Integer, int[]> deviceAxes = new HashMap<>();
    private final float[] axisValues = new float[AXES.length];

    private int[] axesOf(InputDevice d, int source) {
        int[] have = deviceAxes.get(d.getId());
        if (have != null) return have;
        int n = 0;
        int[] tmp = new int[AXES.length];
        int half = joys.paired(d.getId()) ? joys.side(d.getId()) : -1;   // of a pair each sends its own half: a driver app's may have a whole pad's axes, at rest
        for (int a : AXES) if (d.getMotionRange(a, source) != null && (half < 0 || JoyCons.owns(half, a))) tmp[n++] = a;
        have = Arrays.copyOf(tmp, n);
        deviceAxes.put(d.getId(), have);
        return have;
    }

    /**
     * A mouse in a game that reads one, a Switch 2 game's Joy-Con mouse for example: the first movement or click captures it, and from then on it is the right Joy-Con lying on its side (left button R,
     * right button ZR) until the menu, a pause or another window takes it back. A game that reads only a plain mouse gets that. In every other game its clicks stay touches. A touchpad is left alone: captured, Android
     * reports its fingers and no movement
     */
    public boolean takesMouse(MotionEvent e) {
        InputDevice d = e.getDevice();
        if (!input || !e.isFromSource(InputDevice.SOURCE_MOUSE) || d == null || d.supportsSource(InputDevice.SOURCE_TOUCHPAD)) return false;
        if (act.paused() || panel == null || panel.isOpen() || controls.editing() || !controls.hasWindowFocus() || !Native.mouse(0, 0, 0)) return false;
        controls.requestPointerCapture();
        return true;
    }

    public boolean mouseMoved(MotionEvent e) {
        if (!e.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) return false;
        float dx = e.getX(), dy = e.getY();
        for (int i = 0; i < e.getHistorySize(); i++) { dx += e.getHistoricalX(i); dy += e.getHistoricalY(i); }
        if (!Native.mouse(dx, dy, e.getButtonState())) controls.releasePointerCapture();
        return true;
    }

    public void releaseMouse() {
        Native.keyboard(0, false, 0);
        Native.mouse(0, 0, 0);
        controls.releasePointerCapture();
    }

    public boolean motion(MotionEvent e) {
        if (!input || panel.isOpen() || act.paused() || (e.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK || e.getAction() != MotionEvent.ACTION_MOVE || e.getDevice() == null)
            return false;
        int[] have = axesOf(e.getDevice(), e.getSource());
        for (int i = 0; i < have.length; i++) axisValues[i] = e.getAxisValue(have[i]);
        // A device without a player gets one when a stick or trigger is pushed past half (PadOrder.wakes), not from a resting stick's noise
        int device = joys.host(e.getDeviceId());
        if (!order.plays(device) && !(PadKeys.gamepadLike(e.getDevice()) && PadOrder.wakes(axisValues, have.length) && order.active(pad(e.getDevice()))))
            return false;
        return Native.axes(device, have, axisValues);   // the host reads have.length values
    }

    public void focusLost() {
        combo.reset();
        releaseGameInput();   // Android cancels held keys for the old window but never axes: a trigger let go there stayed ZL / ZR in the game (STAR WARS: The Force Unleashed's right stick then left the camera)
    }
}
