package dev.nxnative.android;

import dev.nxnative.android.settings.DriverChoice;
import dev.nxnative.android.settings.Readiness;

import java.io.File;
import java.io.RandomAccessFile;
import java.nio.channels.FileLock;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

public final class DriverChoiceJvmTest {
    private static final String OK = "vk.instance=1.3.1\nvk.api=1.3.0\nfeature.timelineSemaphore=1\nfeature.dynamicRendering=1\n"
            + "queue.graphicsCompute=1\next.VK_KHR_swapchain=1\nmemory.placedUsable=0\nmemory.fdAlias=1\n"
            + "feature.descriptorBindingSampledImageUpdateAfterBind=1\nfeature.descriptorBindingPartiallyBound=1\nfeature.runtimeDescriptorArray=1\n";
    private static final String CUSTOM = OK + "driver.custom=other\ndriver.customMapped=1\n";
    private static final DriverChoice.Driver CUSTOM_A = new DriverChoice.Driver("first", "a");
    private static final DriverChoice.Driver SYSTEM = new DriverChoice.Driver("", "");
    private static final DriverChoice.Driver OTHER = new DriverChoice.Driver("second", "b");
    private static final List<DriverChoice.Driver> INSTALLED = List.of(CUSTOM_A, OTHER);

    private static void check(boolean ok, String name) {
        if (!ok) throw new AssertionError(name);
    }

    private static void reject(File root, String facts, DriverChoice.Reason reason) {
        File dir = new File(root, Integer.toString(root.list().length));
        List<String> calls = new ArrayList<>();
        DriverChoice.Probe probe = (driver, file) -> {
            calls.add(driver.path);
            return driver.system() ? OK : facts;
        };
        DriverChoice choice = new DriverChoice(dir, "system one");
        DriverChoice.Result prepare = choice.choose(CUSTOM_A, INSTALLED, List.of(), true, probe);
        check(prepare.driver.system() && prepare.reason == reason, "system fallback " + facts);
        check(calls.equals(List.of("first", "")), "no duplicate driver loads");
        calls.clear();
        DriverChoice.Result play = new DriverChoice(dir, "system one").choose(CUSTOM_A, INSTALLED, List.of(), false, probe);
        check(calls.equals(List.of("")) && play.firstNotice(), "remember across launches and explain at play");
        check(!play.firstNotice() && CUSTOM_A.path.equals("first"), "one message and no change of preference");
        calls.clear();
        choice.choose(CUSTOM_A, INSTALLED, List.of(), true, probe);
        check(calls.isEmpty(), "compiler reuses working version");
        DriverChoice.Driver update = new DriverChoice.Driver("first", "new build");
        check(choice.choose(update, INSTALLED, List.of(), false, (d, f) -> CUSTOM).driver == update, "package update");
        check(new DriverChoice(dir, "system two").choose(CUSTOM_A, INSTALLED, List.of(), false, (d, f) -> CUSTOM).driver == CUSTOM_A, "system update");
    }

    private static void interrupted(File dir) throws Exception {
        DriverChoice choice = new DriverChoice(dir, "one");
        File marker = choice.marker(CUSTOM_A);
        try (RandomAccessFile f = new RandomAccessFile(marker, "rw"); FileLock lock = f.getChannel().lock()) {
            f.write('+');
            DriverChoice.Result live = choice.choose(CUSTOM_A, INSTALLED, List.of(), false, (d, m) -> CUSTOM);
            check(lock.isValid() && live.driver == CUSTOM_A, "a running check is not a crash");
        }
        DriverChoice.Result crash = new DriverChoice(dir, "one").choose(CUSTOM_A, INSTALLED, List.of(), true, (d, m) -> OK);
        check(crash.driver.system() && crash.reason == DriverChoice.Reason.STOPPED, "death at load even after successful readiness");
        Files.writeString(marker.toPath(), "!");
        check(choice.choose(CUSTOM_A, INSTALLED, List.of(), true, (d, m) -> OK).reason == DriverChoice.Reason.LOAD, "device creation failed");
        marker.setLastModified(System.currentTimeMillis() - 90_000_000L);
        check(choice.choose(CUSTOM_A, INSTALLED, List.of(), false, (d, m) -> CUSTOM).driver == CUSTOM_A, "another try a day later");
    }

    public static void main(String[] args) throws Exception {
        File dir = new File(args[0]);
        reject(dir, "error=enumeration\ndriver.failure=device", DriverChoice.Reason.DEVICE);
        reject(dir, "error=loader", DriverChoice.Reason.LOAD);
        reject(dir, OK + "driver.custom=\n", DriverChoice.Reason.LOAD);
        reject(dir, CUSTOM + "driver.customMapped=0\n", DriverChoice.Reason.LOAD);
        reject(dir, CUSTOM + "memory.fdAlias=0\n", DriverChoice.Reason.FEATURES);
        reject(dir, CUSTOM + "feature.timelineSemaphore=0\n", DriverChoice.Reason.FEATURES);
        reject(dir, "driver.failure=features\nerror=surface", DriverChoice.Reason.FEATURES);
        reject(dir, CUSTOM + "feature.runtimeDescriptorArray=0\n", DriverChoice.Reason.FEATURES);
        interrupted(dir);
        DriverChoice choice = new DriverChoice(dir, "two");
        List<String> calls = new ArrayList<>();
        DriverChoice.Result system = choice.choose(SYSTEM, INSTALLED, List.of(), false, (d, m) -> {
            calls.add(d.path);
            if (d.system()) return OK + "feature.dynamicRendering=0\n";
            return d == CUSTOM_A ? CUSTOM + "memory.fdAlias=0\n" : CUSTOM;
        });
        check(system.driver == OTHER && calls.equals(List.of("", "first", "second")), "find a working installed package");
        DriverChoice.Result none = choice.choose(SYSTEM, INSTALLED, List.of(), false, (d, m) -> "error=load");
        check(none.driver == null && !none.firstNotice(), "do not claim a switch if all failed");
        choice = new DriverChoice(dir, "three");
        DriverChoice.Result manual = choice.choose(OTHER, INSTALLED, List.of(), false, (d, m) -> CUSTOM);
        check(manual.driver == OTHER && manual.reason == null, "preserve a working manual choice");
        List<Readiness.Req> game = Readiness.parseReqs("required|feature.geometryShader|1|Geometry");
        check(choice.choose(OTHER, INSTALLED, game, false, (d, m) -> OK + "feature.geometryShader=1\n").driver.system(), "game requirements");
        check(choice.choose(OTHER, INSTALLED, List.of(), true, (d, m) -> null).driver == OTHER, "other games keep their driver");
        DriverChoice limits = new DriverChoice(dir, "four");
        DriverChoice.Result warn = limits.choose(OTHER, INSTALLED, game, false,
                (d, m) -> d == OTHER ? CUSTOM + "feature.runtimeDescriptorArray=0\n" : "error=load");
        check(warn.driver == OTHER && warn.reason == null, "preserve Try anyway for a shader limit");
        DriverChoice transientError = new DriverChoice(dir, "five");
        transientError.choose(OTHER, INSTALLED, List.of(), true, (d, m) -> "driver.transient=1\nerror=memory");
        check(transientError.choose(OTHER, INSTALLED, List.of(), true, (d, m) -> CUSTOM).driver == OTHER, "memory pressure ends");
        List<String> lines = new ArrayList<>(List.of("DM_VK_DRIVER=first", "test=1", "DM_VK_DRIVER=second"));
        check(DriverChoice.path(lines.toArray(new String[0])).equals("second"), "last override wins");
        DriverChoice.apply(lines, "");
        check(lines.equals(List.of("test=1", "DM_VK_DRIVER=system")), "remove stale overrides during fallback");
    }
}
