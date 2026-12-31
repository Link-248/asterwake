package dev.nxnative.android.prepare;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.PackNative;
import dev.nxnative.android.library.PackPolicy;

import android.app.ActivityManager;
import android.content.Context;
import android.system.ErrnoException;
import android.system.Os;

import java.util.LinkedHashMap;
import java.util.Map;

/**
 * What runs a step's tool: the native engine (PackNative, libnxpack.so: the embedded CPython running the repository's tools, which load the translator and SPIRV-Tools from the APK through ctypes)
 * or FakeEngine (-PnxPackEngine=fake). The service calls run() on its worker thread, one tool at a time, and interrupt() from any thread.
 */
public interface PackEngine {
    /** PackNative.packRun's contract (see there) */
    int run(String tool, String[] argv, String logPath);

    /** PackNative.packInterrupt's contract (see there) */
    void interrupt();

    /** A simulated engine: its pack is a placeholder that is never played */
    boolean simulated();

    /** Exit code of a tool stopped by interrupt() (128 + SIGINT, as a shell reports it) */
    int INTERRUPTED = 130;

    /** dm_pack_run's -ENOSPC, available even if the log cannot be written */
    int NO_SPACE = -28;

    /** The tools' environment as the service set it: the native engine passes it with each run (Python reads the process environment only once, at its start) */
    Map<String, String> ENV = new LinkedHashMap<>();

    static PackEngine create(Context c) {
        if ("fake".equals(BuildConfig.NX_PACK_ENGINE)) return new FakeEngine();
        PackNative.context(c);
        return new PackEngine() {
            @Override public int run(String tool, String[] argv, String logPath) { return PackNative.packRun(tool, argv, logPath); }
            @Override public void interrupt() { PackNative.packInterrupt(); }
            @Override public boolean simulated() { return false; }
        };
    }

    static PackPolicy.Budget budget(Context context, int cores, int requested, boolean reduced) {
        ActivityManager.MemoryInfo m = new ActivityManager.MemoryInfo();
        context.getSystemService(ActivityManager.class).getMemoryInfo(m);
        return new PackPolicy.Budget(cores, requested, m.availMem, m.threshold, m.lowMemory, reduced);
    }

    /** Environment the tools read, set before a run: in ENV (the native engine's runs) and in the process (Os.setenv: native code's getenv) */
    static void setenv(String key, String value) {
        synchronized (ENV) { ENV.put(key, value); }
        try {
            Os.setenv(key, value, true);
        } catch (ErrnoException e) {
            throw new IllegalStateException(e);
        }
    }
}

