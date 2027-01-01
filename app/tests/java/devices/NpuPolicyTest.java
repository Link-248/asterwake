package dev.nxnative.android.devices;

import java.io.File;
import java.nio.file.*;
import java.util.ArrayList;
import static dev.nxnative.android.devices.NpuPolicy.*;

public class NpuPolicyTest {
    public static void main(String[] args) throws Exception {
        helperAndMotion();
        currentBoot();
        workloads();
    }

    static void helperAndMotion() throws Exception {
        for (int code = -1; code < 6; ++code) {
            assert NpuPolicy.request(false, code, 4, 3) == (code == 2);
            assert NpuPolicy.request(true, code, 4, -1);
            assert !NpuPolicy.request(true, code, 4, 4);
            assert !NpuPolicy.request(false, code, 4, 4);
            assert !NpuPolicy.request(true, code, -1, 0);
        }
        for (int i = 0; i < 8; ++i) {
            boolean available = NpuPolicy.canUseMotion((i&1)!=0, (i&2)!=0, (i&4)!=0);
            assert available == (i == 3);
        }
    }

    static void currentBoot() throws Exception {
        String pkg = "io.github.daniel_h_0.thornpukit";
        String cert = "18c925478d058ae1bb082029a7948365362e7649d51d30006e318190f3784b23";
        assert verifiedKit(pkg, 30, cert);
        assert manual(Access.CONFIRM, 12, 12);
        assert !manual(Access.BLOCKED, 12, 12);
        assert !manual(Access.READY, 12, 12);
        assert !manual(Access.CONFIRM, 13, 12);
        assert !manual(Access.CONFIRM, -1, -1);
        assert step(Access.READY, true, false, true, true, true, false, 12, -1) == Step.READY;
        assert step(Access.BLOCKED, true, false, true, true, true, false, 12, -1) == Step.INSTALL;
        assert step(Access.CONFIRM, true, false, true, true, false, false, 12, -1) == Step.RELEASES;
        assert step(Access.CONFIRM, true, false, true, false, true, false, 12, -1) == Step.RELEASES;
        assert step(Access.CONFIRM, true, false, false, true, true, false, 12, -1) == Step.CHOOSE;
        assert step(Access.READY, false, false, false, false, true, false, 12, -1) == Step.CHOOSE;
        assert step(Access.READY, false, true, false, false, true, true, 12, 12) == Step.READY;
        assert step(Access.CONFIRM, true, true, false, false, true, false, 12, 12) == Step.OPEN;
        assert step(Access.CONFIRM, true, true, false, false, true, true, 13, 12) == Step.OPEN;
        assert step(Access.CONFIRM, true, true, false, false, true, true, -1, -1) == Step.OPEN;
        assert step(Access.BLOCKED, true, true, false, false, true, true, 12, 12) == Step.OPEN;
        assert step(Access.CONFIRM, true, true, false, false, true, true, 12, 12) == Step.CONFIRM;
        assert !verifiedKit(pkg + ".other", 30, cert);
        assert !verifiedKit(pkg, 29, cert);
        assert !verifiedKit(pkg, 30, null);
        assert !verifiedKit(pkg, 31, cert.substring(1));
        assert supportsKit("AYN", "AYN Thor") && supportsKit("AYN", "Odin2 Portal");
        for (String m : new String[]{"AYN Thor Lite", "Thor", "Odin2", "Odin3", null})
            assert !supportsKit("AYN", m);
        assert !supportsKit("other", "AYN Thor") && !guarded("Maynard");
        for (String maker : new String[]{"AYN", "ayn", " AYN Tech ", "AYN-EM", "ayn_oem"})
            assert guarded(maker);
        assert access(State.RUNNING, -1, -1) == Access.READY;
        assert access(State.UNKNOWN, 12, 12) == Access.READY;
        assert access(State.UNKNOWN, 13, 12) == Access.CONFIRM;
        assert access(State.UNKNOWN, -1, -1) == Access.CONFIRM;
        assert access(State.STOPPED, 12, 12) == Access.BLOCKED;

        java.io.File record = Path.of(".").resolve("confirmed").toFile();
        confirm(record, -1);
        assert !record.exists();
        confirm(record, 12);
        assert check(State.UNKNOWN, 12, record) == Access.READY;
        assert check(State.UNKNOWN, 13, record) == Access.CONFIRM;
        assert check(State.STOPPED, 12, record) == Access.BLOCKED;
        assert check(State.UNKNOWN, 12, record) == Access.CONFIRM;
        Files.writeString(record.toPath(), "x");
        assert check(State.UNKNOWN, 12, record) == Access.CONFIRM;

        Path root = Path.of(".").resolve("remoteproc");
        assert readState(root.toFile()) == State.UNKNOWN;
        Path adsp = Files.createDirectories(root.resolve("remoteproc0"));
        Files.writeString(adsp.resolve("name"), "adsp\n");
        Files.writeString(adsp.resolve("state"), "running\n");
        assert readState(root.toFile()) == State.UNKNOWN;
        Path cdsp = Files.createDirectories(root.resolve("remoteproc7"));
        Files.writeString(cdsp.resolve("name"), "32300000.remoteproc-cdsp\n");
        assert readState(root.toFile()) == State.UNKNOWN;
        for (String stopped : new String[]{"offline", "crashed", "suspended"}) {
            Files.writeString(cdsp.resolve("state"), stopped);
            assert readState(root.toFile()) == State.STOPPED;
        }
        Files.writeString(cdsp.resolve("state"), "running\n");
        assert readState(root.toFile()) == State.RUNNING;
        Files.delete(cdsp.resolve("name"));
        Files.writeString(cdsp.resolve("firmware"), "qcom/device/cdsp.mdt");
        assert readState(root.toFile()) == State.RUNNING;
        Files.writeString(cdsp.resolve("firmware"), "other_cdsp.mdt");
        assert readState(root.toFile()) == State.UNKNOWN;
    }

    static void workloads() throws Exception {
        for (int bits = 0; bits < 512; bits++) for (int power = 0; power < 3; power++) {
            boolean enabled = (bits & 1) != 0, upscale = (bits & 2) != 0;
            boolean motion = (bits & 4) != 0;
            boolean dll = (bits & 8) != 0, allowed = (bits & 16) != 0, rpc = (bits & 32) != 0;
            File root = (bits & 64) != 0 ? new File("payload") : null;
            boolean mlfg = (bits & 128) != 0;
            var work = new NpuPolicy.Workloads(enabled, upscale, power, motion, mlfg);
            assert work.mlfg == (enabled && mlfg);
            assert work.upscale == upscale;
            assert work.motion == (enabled && motion && !mlfg);
            boolean support = (bits & 256) != 0;
            assert work.needsSupport() == (enabled && (mlfg || (upscale && power != 0)));
            assert work.graphics(dll, support) == ((support && work.needsSupport()) || (work.motion && dll));
            var env = new ArrayList<String>();
            work.env(root, dll, allowed, rpc, support, env);
            boolean gpuFiles = root != null;
            assert work.liteReady(root) == (upscale && gpuFiles);
            boolean graphics = enabled && allowed && gpuFiles && rpc;
            boolean fsr = graphics && support && upscale && power > 0 && !mlfg;
            boolean unavailable = enabled && upscale && power > 0 && !mlfg && !fsr;
            assert !mlfg || work.power == 0;
            assert env.contains("DM_FSR4_NPU_UNAVAILABLE=1") == unavailable;
            boolean flow = graphics && motion && dll && !mlfg;
            boolean ml = graphics && support && mlfg;
            assert env.remove("DM_FG_ENGINE=" + (ml ? "fsr4" : "unavailable")) == (enabled && mlfg);
            assert env.contains("DM_VK_FSR4_NPU=" + (fsr ? 1 : 0));
            assert env.contains("DM_LSFG_NPU=" + (flow ? 1 : 0));
            assert env.contains("DM_FSR4_DIR=payload") == gpuFiles;
            assert env.stream().anyMatch(s -> s.startsWith("ADSP_LIBRARY_PATH=")) == (fsr || flow || ml);
            assert env.stream().anyMatch(s -> s.startsWith("DSP_LIBRARY_PATH=")) == (fsr || flow || ml);
            assert env.contains("DM_VK_FSR4_POWER=burst") == (fsr && power == 2);
            assert env.contains("DM_VK_FSR4_POWER=balanced") == (fsr && power == 1);
            assert env.size() == 2 + (unavailable ? 1 : 0) + (gpuFiles ? 1 : 0) + (fsr || flow || ml ? 2 : 0) + (fsr ? 1 : 0);
        }
    }
}
