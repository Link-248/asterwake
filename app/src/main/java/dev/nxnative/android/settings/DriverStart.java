package dev.nxnative.android.settings;

import android.content.Context;
import android.os.Build;

import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;

import java.io.File;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/** Android side of DriverChoice. Called serially on a worker, before any game device exists. */
public final class DriverStart {
    private DriverStart() {}

    private static String revision(File file) {
        try {
            android.system.StructStat st = android.system.Os.stat(file.getPath());
            return st.st_ino + "/" + st.st_size + "/" + st.st_mtim.tv_sec + "/" + st.st_mtim.tv_nsec;
        } catch (android.system.ErrnoException e) { return "-"; }
    }

    /** The version in metadata can stay the same when a package is replaced. Include the actual library and manifest. */
    private static DriverChoice.Driver driver(String path, GpuDriver.Info info) {
        if (path.isEmpty()) return new DriverChoice.Driver("", "");
        File dir = new File(path);
        File library = info == null ? dir : new File(dir, info.library);
        String version = info == null ? "" : info.version + "/" + info.packageVersion;
        return new DriverChoice.Driver(path, version + "/" + revision(library) + "/" + revision(new File(dir, "meta.json")));
    }

    public static GpuDriver.Info find(List<GpuDriver.Info> drivers, String path) {
        for (GpuDriver.Info d : drivers) if (path.equals(d.dir.getPath())) return d;
        return null;
    }

    private static String system(String[] env) {
        StringBuilder s = new StringBuilder(Build.FINGERPRINT).append('/').append(Build.VERSION.SECURITY_PATCH);
        for (String line : env)
            if (line.startsWith("DM_VK_FD_ALIAS=") || line.startsWith("DM_VK_PLACED_PROBE=") || line.startsWith("DM_VK_HOOKDIR="))
                s.append('\n').append(line);
        return s.toString();
    }

    /** Other processes follow the compiler's actual choice when they read progress. They never run Vulkan. */
    static GpuDriver.Info forProgress(Context c, String id) {
        File dir = new File(c.getNoBackupFilesDir(), "gpu-checks");
        if (GpuDriver.pinned(id) || !new File(dir, "changed").exists()) return GpuDriver.selected(c, id);
        List<GpuDriver.Info> drivers = GpuDriver.installed(c);
        GpuDriver.Info d = GpuDriver.find(drivers, GpuDriver.selectedName(c, id));
        List<String> lines = new ArrayList<>();
        if (d != null) lines.add("DM_VK_DRIVER=" + d.dir);
        lines.addAll(RendererEnv.lines(c, id));
        DriverChoice.Result result = choose(c, id, lines.toArray(new String[0]), drivers, true, null);
        return result.driver == null ? d : find(drivers, result.driver.path);
    }

    private static DriverChoice.Result choose(Context c, String id, String[] env, List<GpuDriver.Info> drivers, boolean compiler, DriverChoice.Probe probe) {
        String path = DriverChoice.path(env);
        DriverChoice.Driver requested = driver(path, find(drivers, path));
        List<DriverChoice.Driver> installed = new ArrayList<>();
        for (GpuDriver.Info d : drivers) if (!d.dir.getPath().equals(path)) installed.add(driver(d.dir.getPath(), d));
        Profile p = id == null ? null : Profile.of(id);
        DriverChoice choice = new DriverChoice(new File(c.getNoBackupFilesDir(), "gpu-checks"), system(env));
        return choice.choose(requested, installed, Readiness.parseReqs(p == null ? null : p.reqs), compiler, probe);
    }

    public static synchronized DriverChoice.Result select(Context c, String id, String[] env, boolean compiler) {
        List<GpuDriver.Info> drivers = GpuDriver.installed(c);
        DriverChoice.Result result = choose(c, id, env, drivers, compiler, (d, marker) -> {
            List<String> lines = new ArrayList<>(Arrays.asList(env));
            DriverChoice.apply(lines, d.path);
            Native.watchDriver(marker.getPath());
            return Native.readiness(lines.toArray(new String[0]));
        });
        if (result.driver != null) {
            Native.watchDriver(result.marker.getPath());   // also for a cached compiler check
            GpuDriver.Info saved = GpuDriver.find(drivers, GpuDriver.selectedName(c, id));
            if (result.reason != null || !result.driver.path.equals(saved == null ? "" : saved.dir.getPath())) {
                try { new File(result.marker.getParentFile(), "changed").createNewFile(); }
                catch (java.io.IOException ignored) { /* progress can still be read in the running process */ }
            }
            if (id != null) GpuDriver.pin(id, find(drivers, result.driver.path), result.driver.path);
        }
        return result;
    }

    public static String notice(DriverChoice.Result result, GpuDriver.Info driver) {
        if (!result.firstNotice()) return null;
        String name = result.driver.system() ? Tx.s(R.string.game_system_the_phone_s_own)
                : driver == null ? new File(result.driver.path).getName() : driver.label();
        switch (result.reason) {
            case DEVICE: return Tx.s(R.string.game_driver_device, name);
            case STOPPED: return Tx.s(R.string.game_driver_stopped, name);
            case FEATURES: return Tx.s(R.string.game_driver_missing_feature, name);
            default: return Tx.s(R.string.game_driver_load, name);
        }
    }
}
