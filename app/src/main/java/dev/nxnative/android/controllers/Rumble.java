package dev.nxnative.android.controllers;

import dev.nxnative.android.Native;

import android.content.Context;
import android.os.VibrationAttributes;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;
import android.view.InputDevice;

import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.Map;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

/**
 * The game's rumble (the host's rumble thread, nxhost_rumble_callback) on a vibrator: a controller's own (InputDevice.getVibratorManager), else the phone's for player 1, who
 * also uses it with on-screen controls. A handheld's built-in pad has no vibrator of its own and need not say it is built in: the AYN Odin 2
 * Portal's is an "Xbox Wireless Controller" on USB that reports itself external, and its motor is the phone's vibrator. The host sends a player's vibration only while
 * reroute() has given it one (Native.rumbleRoute), and only when it changes.
 * A Switch 2 game streams HD rumble: Donkey Kong Bananza sends 400 values a second, short peaks (0.3-0.55) between near-silence. Passed on one by one, every value
 * cancelled the vibration before it and lasted about 12 ms, too short for a phone's motor to spin up: it ran at 6-9 %. So the vibrator follows the rumble's envelope
 * instead: every TICK_MS the strongest value since the last tick (and the value holding now), easing off by DECAY a tick once the game goes quiet, and a new vibration
 * only when the amplitude moved by a few steps. A square root lifts the game's usual 0.1-0.4 and keeps their order, so the game's own rumble setting still scales it.
 * The vibrators have one motor, so the sharpness (low / high frequency) is not used. DM_RUMBLE=0 in env.txt turns rumble off, DM_RUMBLE_GAIN scales it (0..3, the host's).
 */
public final class Rumble {
    private final Vibrator phone;
    private final Map<Integer, Vibrator> byPlayer = new HashMap<>();   // under this
    private final VibrationAttributes attrs = android.os.Build.VERSION.SDK_INT >= 33 ? new VibrationAttributes.Builder().setUsage(VibrationAttributes.USAGE_MEDIA).build() : null;   // API 33
    private static final int TICK_MS = 40, STEP = 6;   // the envelope's rate, and the least amplitude change (of 255) worth a new vibration
    private static final float DECAY = 0.6f;            // a tick's fall once the game goes quiet: about 0.2 s from full to off
    /** Per vibrator: the value now, the peak since the last tick, the level sent (0..1, under this) */
    private static final class Env { float now, peak, out; int amp; }
    private final Map<Vibrator, Env> env = new IdentityHashMap<>();
    private final Object output = new Object();   // serialize vibrate and cancel without holding the host callback's lock across device calls
    private volatile int generation;   // stopAll also discards input already waiting for the lock
    private ScheduledExecutorService ticker;
    private volatile boolean muted;   // the in-game panel's Rumble off (mute): the game's changes are dropped until it is on again

    public Rumble(Context c) {
        VibratorManager vm = c.getSystemService(VibratorManager.class);
        Vibrator v = vm != null ? vm.getDefaultVibrator() : null;
        phone = v != null && v.hasVibrator() ? v : null;
    }

    /** Right after Native.start (the host reads DM_RUMBLE then, and its lines reach the log): installs the listener and gives player 1 the phone (until a controller takes it) */
    public boolean start() {
        if (!Native.setRumbleListener(this)) return false;
        set(0, phone);
        Native.note("rumble: " + (phone != null ? "the phone's vibrator" + (phone.hasAmplitudeControl() ? "" : " (no amplitude control: full strength)") : "no vibrator in the phone"));
        return true;
    }

    private static final int RIGHT_HALF = 8;   // the host's number for the right Joy-Con of player p + 1's pair: p + 8 (nxhost_rumble_route)
    private static Vibrator own(InputDevice d) { return d != null && d.getVibratorManager().getVibratorIds().length > 0 ? d.getVibratorManager().getDefaultVibrator() : null; }

    private Map<Integer, Integer> owners = Map.of();   // player to device, on the UI thread

    /** Follow host assignments. Release moved motors before reusing them, leaving other players' held effects alone. */
    public void reroute(Iterable<Integer> devices, JoyCons joys) { reroute(devices, joys, -1); }

    /** Also refresh a controller whose capabilities or Joy-Con partner changed without changing its player. */
    public void reroute(Iterable<Integer> devices, JoyCons joys, int changed) {
        Map<Integer, Integer> next = new HashMap<>();
        for (int id : devices) {
            int p = Native.devicePlayer(id);
            if (p >= 0) next.put(p, id);
        }
        for (int p : owners.keySet()) {
            if (owners.get(p).equals(next.get(p))) continue;
            set(p + RIGHT_HALF, null);
            set(p, p == 0 && !next.containsKey(p) ? phone : null);
        }
        for (int p : next.keySet()) {
            int device = next.get(p);
            if (device != changed && next.get(p).equals(owners.get(p))) continue;
            route(p, device, joys);
        }
        owners = next;
    }

    private void route(int p, int device, JoyCons joys) {
        InputDevice d = InputDevice.getDevice(device);
        Vibrator left = own(d), right = null;
        if (joys.paired(device)) {
            left = own(InputDevice.getDevice(joys.half(device, JoyCons.LEFT)));
            right = own(InputDevice.getDevice(joys.half(device, JoyCons.RIGHT)));
            if (left == null) { left = right; right = null; }   // one vibrator only: it gets both sides
        }
        Vibrator v = left != null ? left : p == 0 ? phone : null;
        boolean halves = set(p + RIGHT_HALF, right);
        if (set(p, v) || halves) {
            String target = v == null ? "no vibrator" : right != null ? "both Joy-Con's vibrators" : left != null ? "the controller's vibrator" : "the phone's vibrator";
            Native.note("rumble: player " + (p + 1) + " (" + (d == null ? "gone" : d.getName()) + ") on " + target);
        }
    }

    /** A player's vibrator; true when it changed */
    private boolean set(int player, Vibrator v) {
        synchronized (output) {
            Vibrator was;
            synchronized (this) {
                was = byPlayer.get(player);
                if (was == v && byPlayer.containsKey(player)) return false;
                byPlayer.put(player, v);
                env.remove(was);
            }
            if (was != null) was.cancel();
        }
        Native.rumbleRoute(player, v != null);
        return true;
    }

    /** From the host's rumble thread (nxlaunch.c rumble): intensity 0..1, 0 = quiet. Only noted here: tick() drives the vibrator */
    @SuppressWarnings("unused")
    void onRumble(int player, float intensity, float sharpness) {
        int before = generation;
        if (muted) return;
        Vibrator v;
        synchronized (this) {
            if (before != generation) return;
            v = byPlayer.get(player);
            if (v == null) return;
            Env e = env.get(v); if (e == null) env.put(v, e = new Env());
            e.now = Math.max(0, Math.min(1, intensity)); e.peak = Math.max(e.peak, e.now);
            if (ticker == null && e.now > 0) {
                ticker = Executors.newSingleThreadScheduledExecutor(r -> { Thread t = new Thread(r, "rumble"); t.setDaemon(true); return t; });
                ticker.scheduleAtFixedRate(this::tick, 0, TICK_MS, TimeUnit.MILLISECONDS);
            }
        }
    }

    /** Every TICK_MS: each vibrator to its envelope (the peak since the last tick, else the level easing off) */
    private void tick() {
        Map<Vibrator, Env> send = new IdentityHashMap<>();
        synchronized (this) {
            for (Map.Entry<Vibrator, Env> m : env.entrySet()) {
                Env e = m.getValue();
                float target = Math.max(e.peak, e.now); e.peak = 0;
                e.out = Math.max(target, e.out * DECAY);
                if (e.out < 0.02f) e.out = 0;
                int amp = e.out <= 0 ? 0 : Math.max(1, Math.min(255, Math.round(255 * (float)Math.sqrt(e.out))));
                if (amp == e.amp || (amp != 0 && e.amp != 0 && Math.abs(amp - e.amp) < STEP)) continue;
                e.amp = amp; send.put(m.getKey(), e);
            }
        }
        for (Map.Entry<Vibrator, Env> m : send.entrySet()) {
            Vibrator v = m.getKey();
            int amp = m.getValue().amp;
            // One long step that repeats: held until the next change replaces it or cancel() stops it
            VibrationEffect fx = amp == 0 ? null : VibrationEffect.createWaveform(new long[] {10_000}, new int[] {amp}, 0);
            synchronized (output) {
                synchronized (this) { if (env.get(v) != m.getValue()) continue; }   // stopped or rerouted since this tick began
                if (fx == null) v.cancel();
                else if (android.os.Build.VERSION.SDK_INT >= 33 && attrs != null) v.vibrate(fx, attrs); else v.vibrate(fx);   // Android 12: the vibrator's default usage
            }
        }
    }

    /** The in-game panel's Rumble switch while the game runs: off stops every vibrator at once; on takes the game's next change */
    public void mute(boolean m) { muted = m; if (m) stopAll(); }

    /** The screen goes away or the game is suspended: every vibrator stops (the host sends the next change when the game rumbles again) */
    public void stopAll() {
        synchronized (output) {
            Vibrator[] all;
            synchronized (this) { generation++; env.clear(); all = byPlayer.values().toArray(new Vibrator[0]); }
            for (Vibrator v : all) if (v != null) v.cancel();
        }
    }
}
