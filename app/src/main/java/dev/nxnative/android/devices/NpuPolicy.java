package dev.nxnative.android.devices;

import java.io.BufferedReader;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;
import java.util.List;
import java.util.Locale;

/** Decisions made before any code that could wake the compute DSP. */
public final class NpuPolicy {
    static final String KIT = "io.github.daniel_h_0.thornpukit";
    static final String KIT_LAUNCHER = "thornpu.app.MainActivity";
    private static final String KIT_SHA256 = "18c925478d058ae1bb082029a7948365362e7649d51d30006e318190f3784b23";

    // Match the Kit's own device gate. Other AYN devices share the probe risk.
    static boolean supportsKit(String maker, String model) {
        return "AYN".equals(maker) && ("AYN Thor".equals(model) || "Odin2 Portal".equals(model));
    }

    static boolean verifiedKit(String pkg, long version, String cert) {
        return KIT.equals(pkg) && version >= 30 && KIT_SHA256.equals(cert);
    }

    static boolean guarded(String maker) {
        if (maker == null) return false;
        String m = maker.trim().toLowerCase(Locale.ROOT);
        return m.equals("ayn") || m.startsWith("ayn ") || m.startsWith("ayn-") || m.startsWith("ayn_");
    }

    enum State { UNKNOWN, RUNNING, STOPPED }
    public enum Access { READY, CONFIRM, BLOCKED }

    static Access access(State state, int boot, int confirmed) {
        if (state == State.STOPPED) return Access.BLOCKED;
        if (state == State.RUNNING || (boot >= 0 && confirmed == boot)) return Access.READY;
        return Access.CONFIRM;
    }

    // Keep user confirmation out of backups. A restored boot number can coincide on another device.
    static Access check(State state, int boot, File record) {
        if (state == State.STOPPED) record.delete();
        int confirmed = -1;
        if (state == State.UNKNOWN && boot >= 0) {
            try (DataInputStream in = new DataInputStream(new FileInputStream(record))) {
                confirmed = in.readInt();
            } catch (IOException ignored) {}
        }
        return access(state, boot, confirmed);
    }

    static void confirm(File record, int boot) throws IOException {
        if (boot < 0) return;
        try (DataOutputStream out = new DataOutputStream(new FileOutputStream(record))) {
            out.writeInt(boot);
        }
    }

    private static String field(File node, String key) {
        try (BufferedReader in = new BufferedReader(new FileReader(new File(node, key)))) {
            String s = in.readLine();
            return s == null ? "" : s.trim().toLowerCase(Locale.ROOT);
        } catch (IOException | SecurityException e) {
            return "";
        }
    }

    // Read existing kernel reports only. Do not open a FastRPC session to discover state.
    static State readState(File dir) {
        File[] nodes;
        try { nodes = dir.listFiles(); } catch (SecurityException e) { return State.UNKNOWN; }
        if (nodes == null) return State.UNKNOWN;
        State result = State.UNKNOWN;
        for (File node : nodes) {
            if (!node.getName().matches("remoteproc[0-9]+")) continue;
            String name = field(node, "name");
            if (!name.matches("(?:[0-9a-f]+[.])?(?:remoteproc-)?cdsp0?") &&
                    !new File(field(node, "firmware")).getName().matches("cdsp0?[.](mdt|mbn)")) continue;
            String state = field(node, "state");
            if (state.isEmpty()) continue;
            if (!"running".equals(state)) return State.STOPPED;
            result = State.RUNNING;
        }
        return result;
    }

    // Only a user who independently verified this boot may vouch for a hidden DSP.
    static boolean manual(Access access, int boot, int shownBoot) {
        return access == Access.CONFIRM && boot >= 0 && boot == shownBoot;
    }

    enum Step { READY, INSTALL, RELEASES, OPEN, CHOOSE, CONFIRM }
    static Step step(Access access, boolean guarded, boolean hasHelper, boolean kitSelected,
                     boolean absent, boolean bundled, boolean sameHelper, int boot, int openedBoot) {
        if (guarded && access == Access.READY) return Step.READY;
        if (hasHelper) {
            if (sameHelper && boot >= 0 && boot == openedBoot) {
                if (!guarded) return Step.READY; // proceed to the actual driver test
                if (access == Access.CONFIRM) return Step.CONFIRM;
            }
            return Step.OPEN;
        }
        if (!kitSelected) return Step.CHOOSE;
        return absent && bundled ? Step.INSTALL : Step.RELEASES;
    }

    static boolean request(boolean beforeGame, int probe, int boot, int previous) {
        return boot >= 0 && boot != previous && (beforeGame || probe == 2);
    }

    // Take one snapshot per launch. GPU upscaling still needs the shader payload with the NPU off.
    public static final class Workloads {
        public final boolean upscale, motion, mlfg;
        final int power;

        Workloads(boolean enabled, boolean upscale, int power, boolean motion, boolean mlfg) {
            this.upscale = upscale;
            // ML interpolation needs the same frame's colour, depth and motion.
            // Lite's HTP path presents the preceding frame. Keep Lite on the GPU here.
            this.power = enabled && upscale && !mlfg ? power : 0;
            this.mlfg = enabled && mlfg;
            this.motion = enabled && motion && !mlfg;
        }

        public boolean needsSupport() { return mlfg || power != 0; }

        // Other workloads may have unpacked files without preparing the Lite processor.
        public boolean liteReady(File root) { return upscale && root != null; }

        public boolean graphics(boolean hasDll, boolean support) {
            return (support && needsSupport()) || (motion && hasDll);
        }

        public void env(File root, boolean hasDll, boolean allowed, boolean transport, boolean support, List<String> env) {
            boolean graphics = allowed && root != null && transport && graphics(hasDll, support);
            boolean inference = graphics && support;
            if (mlfg) env.add("DM_FG_ENGINE=" + (inference ? "fsr4" : "unavailable"));
            env.add("DM_LSFG_NPU=" + (graphics && motion && hasDll ? 1 : 0));
            env.add("DM_VK_FSR4_NPU=" + (inference && power != 0 ? 1 : 0));
            // A refused request must not look like a graph waiting for compilation.
            if (!inference && power != 0) env.add("DM_FSR4_NPU_UNAVAILABLE=1");
            if (root != null) env.add("DM_FSR4_DIR=" + root);
            if (!graphics) return;
            String path = new File(root, "adsp") + ";/vendor/dsp/cdsp;/vendor/lib/rfsa/adsp;/dsp";
            env.add("ADSP_LIBRARY_PATH=" + path);
            env.add("DSP_LIBRARY_PATH=" + path);
            if (support && power != 0) env.add("DM_VK_FSR4_POWER=" + (power == 2 ? "burst" : "balanced"));
        }
    }

    static boolean canUseMotion(boolean installed, boolean enabled, boolean quality) {
        return installed && enabled && !quality;
    }
}
