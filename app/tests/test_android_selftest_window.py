"""Destroy the first surface before the graphics-test worker starts."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class SelftestWindow(unittest.TestCase):
    def test_surface_lifetime(self):
        test = (SRC / 'SelftestActivity.java').read_text()
        callbacks = test[test.index('@Override public void surfaceCreated('):test.index('/** The Vulkan device')]
        with tempfile.TemporaryDirectory() as d:
            source = Path(d) / 'SelftestActivity.java'
            source.write_text("""
class SelftestActivity {
    static class SurfaceHolder {
        Object getSurface() { assert !Thread.worker; return this; }
    }
    static class Thread {
        static boolean worker;
        static Runnable next;
        Thread(Object g, Runnable run, String name, int stack) { next = run; }
        void start() {}
    }
    static class Native {
        static Object window;
        static boolean hasSelftest() { return true; }
        static void setSurface(Object surface) { assert !Thread.worker; window = surface; }
        static int selftest(int frames) { assert window == null; return 0; }
        static int selftest(Object surface, int frames) { window = surface; return selftest(frames); }
        static void note(String s) {} static void selftestEnv(String[] env) {}
    }
    static class GpuDriver {
        static Info selected(Object a) { return null; }
        static class Info { java.io.File dir; String label() { return ""; } }
    }
    static class Tx { static String s(Object... args) { return ""; } }
    static class R { static class string { static int ready_selftest_running, ready_selftest_pass, ready_selftest_fail; } }
    static class Color { static int GREEN, RED; }
    boolean running;
    static final int FRAMES = 10;
    SelftestActivity ui = this, status = this;
    void setText(String s) {} void setTextColor(int c) {} void post(Runnable r) {}
""" + callbacks.replace('@Override ', '') + """
    public static void main(String[] args) {
        SelftestActivity screen = new SelftestActivity();
        SurfaceHolder first = new SurfaceHolder(), next = new SurfaceHolder();
        screen.surfaceCreated(first);
        screen.surfaceDestroyed(first);
        Thread.worker = true;
        Thread.next.run();
        Thread.worker = false;
        screen.surfaceCreated(next);
        assert Native.window == next;
        screen.surfaceDestroyed(next);
        assert Native.window == null;
    }
}
""")
            subprocess.run(['javac', '-d', d, source], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'SelftestActivity'], check=True)
