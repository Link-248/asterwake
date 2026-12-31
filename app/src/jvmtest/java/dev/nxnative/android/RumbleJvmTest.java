package dev.nxnative.android;

import android.content.Context;
import android.os.Build;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.view.InputDevice;

import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.List;
import java.util.concurrent.Executors;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;

/** Run the real 40 ms ticks by hand. A repeating waveform stays on the recording vibrator until cancelled or replaced. */
public final class RumbleJvmTest {
    private static final StringBuilder errors = new StringBuilder();
    private static FutureTask<Void> other;
    private final Context context = new Context();
    private final Vibrator phone = context.vm.getDefaultVibrator();
    private final Rumble r = new Rumble(context);
    private final Method tick = Rumble.class.getDeclaredMethod("tick");

    private RumbleJvmTest() throws Exception {
        tick.setAccessible(true);
        Field ticker = Rumble.class.getDeclaredField("ticker");
        ticker.setAccessible(true);
        ticker.set(r, Executors.newSingleThreadScheduledExecutor());   // already installed, no timer racing the test
        if (!r.start()) throw new AssertionError();
    }

    private void ticks(int n) throws Exception { while (n-- > 0) tick.invoke(r); }

    private static void check(String what, Vibrator v, int expected) {
        if (v.amp != expected) errors.append("API ").append(Build.VERSION.SDK_INT).append(' ').append(what).append(" expected ").append(expected).append(" got ").append(v.amp).append('\n');
    }

    /** Give the other thread the turn, until it finishes or needs a lock held by this one. */
    private static void contend(Runnable action) {
        other = new FutureTask<>(action, null);
        Thread t = new Thread(other);
        t.setDaemon(true); t.start();
        long end = System.nanoTime() + TimeUnit.SECONDS.toNanos(5);
        while (!other.isDone() && t.getState() != Thread.State.BLOCKED) {
            if (System.nanoTime() > end) throw new AssertionError("other thread did not run");
            Thread.yield();
        }
    }

    private void stop(boolean mute, boolean starting) throws Exception {
        r.onRumble(0, 1, 0);
        Runnable race = () -> contend(mute ? () -> r.mute(true) : r::stopAll);
        if (starting) phone.starting = race; else VibrationEffect.preparing = race;
        ticks(1);
        VibrationEffect.preparing = phone.starting = null;
        other.get(5, TimeUnit.SECONDS);
        if (mute) r.onRumble(0, 1, 0);
        ticks(10);
        check((mute ? "mute" : "pause") + (starting ? " during vibrate" : " before vibrate"), phone, 0);
        if (mute) r.mute(false);
        r.onRumble(0, 0.25f, 0);
        ticks(1);
        check("fresh input", phone, 128);
        r.onRumble(0, 0, 0);
        ticks(10);
        check("decay", phone, 0);
    }

    private void pendingInput(boolean mute) throws Exception {
        synchronized (r) {
            contend(() -> r.onRumble(0, 1, 0));
            if (mute) r.mute(true); else r.stopAll();
        }
        other.get(5, TimeUnit.SECONDS);
        ticks(1);
        check(mute ? "input waiting at mute" : "input waiting at pause", phone, 0);
    }

    private void route() throws Exception {
        Vibrator pad = InputDevice.getDevice(1).getVibratorManager().getDefaultVibrator();
        r.onRumble(0, 1, 0);
        r.reroute(List.of(1), new JoyCons(false));
        r.onRumble(0, 0.25f, 0);
        ticks(1);
        check("old route", phone, 0);
        check("new route", pad, 128);
        r.stopAll();
        ticks(10);
        check("old route after pause", phone, 0);
        check("new route after pause", pad, 0);
    }

    private static Vibrator motor(int id) { return InputDevice.getDevice(id).getVibratorManager().getDefaultVibrator(); }

    private void multiplayer() throws Exception {
        JoyCons joys = new JoyCons(false);
        r.reroute(List.of(2, 3), joys);   // touch, a controller without a motor and one with a motor
        r.onRumble(1, 1, 0);
        r.onRumble(2, 0.25f, 0);
        ticks(1);
        check("player two has no motor", phone, 0);
        check("player three", motor(3), 128);
        if (Native.routes[1]) errors.append("player two incorrectly reported a motor\n");
        r.onRumble(0, 0.25f, 0);
        r.onRumble(1, 0, 0);
        ticks(10);
        check("touch held while player two stops", phone, 128);

        r.reroute(List.of(1, 2, 3), joys);
        check("player one switched to a controller", phone, 0);
        check("unrelated join leaves player three running", motor(3), 128);
        r.onRumble(0, 1, 0);
        ticks(1);
        check("player one", motor(1), 255);

        Native.players[1] = 1;
        Native.players[2] = 0;
        r.reroute(List.of(1, 2, 3), joys);
        check("old player one stopped", motor(1), 0);
        r.onRumble(0, 0.25f, 0);
        r.onRumble(1, 1, 0);
        ticks(1);
        check("player one fallback", phone, 128);
        check("player two now has a motor", motor(1), 255);

        r.reroute(List.of(2, 3), joys);
        check("unplugged", motor(1), 0);
        check("unrelated removal leaves player one running", phone, 128);
        Native.players[1] = 0;
        Native.players[2] = 1;
        r.stopAll();
    }

    private void reconnect() throws Exception {
        JoyCons joys = new JoyCons(false);
        List<Integer> pads = List.of(1, 2);
        r.reroute(pads, joys);
        InputDevice.getDevice(2).getVibratorManager().hasMotor = true;
        r.reroute(pads, joys, 2);
        r.onRumble(1, 1, 0);
        ticks(1);
        check("motor appeared", motor(2), 255);
        Native.players[2] = -1;
        r.reroute(pads, joys);
        check("game released player two", motor(2), 0);
        Native.players[2] = 1;
        r.reroute(pads, joys);
        r.onRumble(1, 0.25f, 0);
        ticks(1);
        check("rejoined", motor(2), 128);
        InputDevice.getDevice(2).getVibratorManager().hasMotor = false;
        r.reroute(pads, joys, 2);
        check("motor disappeared", motor(2), 0);
        r.reroute(List.of(2), joys);
        r.onRumble(0, 1, 0);
        ticks(1);
        check("touch after player one disconnects", phone, 255);
        r.stopAll();
    }

    private void paired() throws Exception {
        JoyCons joys = new JoyCons(true);
        joys.add(3, JoyCons.LEFT);
        joys.add(4, JoyCons.RIGHT);
        r.reroute(List.of(3), joys);
        r.onRumble(2, 1, 0);
        r.onRumble(10, 0.25f, 0);
        ticks(1);
        check("left", motor(3), 255);
        check("right", motor(4), 128);
        joys.remove(4);
        r.reroute(List.of(3), joys, 3);
        check("right disconnected", motor(4), 0);
        if (Native.routes[10]) errors.append("stale right motor\n");
        r.stopAll();
    }

    public static void main(String[] args) throws Exception {
        for (int api : new int[] {31, 33}) {
            Build.VERSION.SDK_INT = api;
            new RumbleJvmTest().stop(false, false);
            new RumbleJvmTest().stop(true, false);
            new RumbleJvmTest().stop(false, true);
            new RumbleJvmTest().pendingInput(true);
            new RumbleJvmTest().pendingInput(false);
            new RumbleJvmTest().route();
            new RumbleJvmTest().multiplayer();
            new RumbleJvmTest().paired();
            new RumbleJvmTest().reconnect();
        }
        if (errors.length() != 0) throw new AssertionError(errors.toString());
        System.out.println("ok");
    }
}
