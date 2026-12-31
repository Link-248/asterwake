"""The controller's Android sensor service can block while the activity is pausing or closing."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

import launcher_src


FAKES = r"""
class HandlerThread extends Thread {
    private final BlockingQueue<Runnable> queue = new LinkedBlockingQueue<>();
    private volatile boolean quit;
    HandlerThread(String name) { super(name); setDaemon(true); }
    protected void onLooperPrepared() {}
    HandlerThread getLooper() { Probe.offUi(); return this; }
    public void run() {
        onLooperPrepared();
        try { while (!quit) queue.take().run(); }
        catch (InterruptedException e) { throw new AssertionError(e); }
        Probe.done.countDown();
    }
    void post(Runnable task) { queue.add(task); }
    void quitSafely() { quit = true; }
}
class Handler {
    final HandlerThread worker;
    Handler(HandlerThread thread) { worker = thread; }
    void post(Runnable task) { worker.post(task); }
}
class JoyCons {
    static final int RIGHT = 1;
    boolean paired(int id) { return false; }
    int side(int id) { return 0; }
    int host(int id) { return id; }
}
class InputDevice {
    static InputDevice getDevice(int id) { Probe.offUi(); return new InputDevice(); }
    int getId() { return 1; }
    int getVendorId() { return 0; }
    int getProductId() { return 0; }
    String getName() { return "pad"; }
    SensorManager getSensorManager() { return new SensorManager(); }
}
interface SensorEventListener {
    void onSensorChanged(SensorEvent event);
    void onAccuracyChanged(Sensor sensor, int accuracy);
}
class Sensor {
    static final int TYPE_ALL = 0, TYPE_ACCELEROMETER = 1, TYPE_GYROSCOPE = 2;
    int getType() { return 1; }
    String getName() { return "sensor"; }
}
class SensorEvent { Sensor sensor; float[] values; }
class SensorManager {
    Sensor getDefaultSensor(int type) { return new Sensor(); }
    List<Sensor> getSensorList(int type) { return List.of(); }
    boolean registerListener(SensorEventListener p, Sensor sensor, int period, int delay, Handler h) {
        Probe.offUi();
        assert h.worker == Thread.currentThread();
        Probe.calls.add("register");
        Probe.first.countDown(); Probe.second.countDown();
        return true;
    }
    void unregisterListener(SensorEventListener p) {
        Probe.offUi();
        Probe.calls.add("remove");
        Probe.closing.countDown();
        Probe.await(Probe.release);
    }
}
class Native {
    static void note(String s) {}
    static boolean padMotion(int id, int side, float... values) { return true; }
}
class PadAxes { static float[] toHost(int v, int p, boolean pair, float[] values) { return values; } }
class Probe {
    static final Thread ui = Thread.currentThread();
    static final CountDownLatch first = new CountDownLatch(2), second = new CountDownLatch(4), closing = new CountDownLatch(1),
            release = new CountDownLatch(1), done = new CountDownLatch(1);
    static final List<String> calls = new ArrayList<>();
    static void offUi() { assert Thread.currentThread() != ui : "sensor service on UI"; }
    static void await(CountDownLatch latch) {
        try { assert latch.await(4, TimeUnit.SECONDS); }
        catch (InterruptedException e) { throw new AssertionError(e); }
    }
    public static void main(String[] args) {
        PadMotion motion = new PadMotion(new JoyCons());
        motion.resume();
        motion.attach(1);
        await(first);
        motion.pause();
        await(closing);
        motion.resume();
        release.countDown();
        await(second);
        motion.detach(1);
        motion.release();
        await(done);
        assert calls.equals(List.of("register", "register", "remove", "register", "register", "remove")) : calls;
    }
}
"""


@unittest.skipUnless(shutil.which('java') and shutil.which('javac'), 'JDK required')
class SensorDispatch(unittest.TestCase):
    def test_pause_and_resume(self):
        source = (launcher_src.APP / 'main/java/dev/nxnative/android/PadMotion.java').read_text()
        source = re.sub(r'^import android\..*;', '', source, flags=re.MULTILINE)
        source = source.replace('import java.util.Map;', 'import java.util.*;\nimport java.util.concurrent.*;')
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'PadMotion.java'
            p.write_text(source + FAKES)
            subprocess.run(['javac', '-d', d, p], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.Probe'], check=True, timeout=15)


if __name__ == '__main__':
    unittest.main()
