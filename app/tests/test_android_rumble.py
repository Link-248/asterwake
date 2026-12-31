"""Exercise the launcher's rumble worker with recording phone and controller vibrators. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

APP = launcher_src.APP
MAIN = APP / 'main/java/dev/nxnative/android'
TEST = APP / 'jvmtest/java/dev/nxnative/android/RumbleJvmTest.java'
STUBS = {
    'android/content/Context.java': """package android.content;
public class Context {
    public final android.os.VibratorManager vm = new android.os.VibratorManager();
    public <T> T getSystemService(Class<T> c) { return c.cast(vm); }
}""",
    'android/os/Build.java': 'package android.os; public class Build { public static class VERSION { public static int SDK_INT; } }',
    'android/os/VibrationAttributes.java': """package android.os;
public class VibrationAttributes {
    public static final int USAGE_MEDIA = 19;
    public static class Builder {
        public Builder setUsage(int u) { return this; }
        public VibrationAttributes build() { return new VibrationAttributes(); }
    }
}""",
    'android/os/VibrationEffect.java': """package android.os;
public class VibrationEffect {
    public static Runnable preparing;
    int amp;
    public static VibrationEffect createWaveform(long[] times, int[] amps, int repeat) {
        if (repeat != 0 || times.length != 1 || amps.length != 1) throw new AssertionError();
        if (preparing != null) preparing.run();
        VibrationEffect fx = new VibrationEffect(); fx.amp = amps[0]; return fx;
    }
}""",
    'android/os/Vibrator.java': """package android.os;
public class Vibrator {
    public Runnable starting;
    public volatile int amp;
    public boolean hasVibrator() { return true; }
    public boolean hasAmplitudeControl() { return true; }
    public void vibrate(VibrationEffect fx) { if (starting != null) starting.run(); amp = fx.amp; }
    public void vibrate(VibrationEffect fx, VibrationAttributes attrs) { vibrate(fx); }
    public void cancel() { amp = 0; }
}""",
    'android/os/VibratorManager.java': """package android.os;
public class VibratorManager {
    private final Vibrator v = new Vibrator();
    public boolean hasMotor = true;
    public int[] getVibratorIds() { return hasMotor ? new int[] { 1 } : new int[0]; }
    public Vibrator getDefaultVibrator() { return v; }
}""",
    'android/view/InputDevice.java': """package android.view;
public class InputDevice {
    private static final InputDevice[] pads = {null, new InputDevice(true), new InputDevice(false), new InputDevice(true), new InputDevice(true)};
    private final android.os.VibratorManager vm = new android.os.VibratorManager();
    private InputDevice(boolean hasMotor) { vm.hasMotor = hasMotor; }
    public static InputDevice getDevice(int id) { return pads[id]; }
    public String getName() { return "pad"; }
    public android.os.VibratorManager getVibratorManager() { return vm; }
}""",
    'dev/nxnative/android/Native.java': """package dev.nxnative.android;
final class Native {
    static boolean setRumbleListener(Object listener) { return true; }
    static final int[] players = {-1, 0, 1, 2, 3};
    static final boolean[] routes = new boolean[16];
    static void rumbleRoute(int player, boolean on) { routes[player] = on; }
    static void note(String msg) {}
    static int devicePlayer(int id) { return players[id]; }
}""",
}


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class RumbleJvm(unittest.TestCase):
    def test_rumble(self):
        with tempfile.TemporaryDirectory() as d:
            for rel, text in STUBS.items():
                p = Path(d) / rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(MAIN / 'Rumble.java'), str(MAIN / 'JoyCons.java'),
                                str(TEST), *map(str, Path(d).rglob('*.java'))], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.RumbleJvmTest'], capture_output=True, text=True, timeout=30)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
