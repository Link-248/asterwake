package dev.nxnative.android.settings;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.UUID;

/** Selection before any game work. Each candidate is checked at most once. A package update or a system update
 * gives it a new record. A game's own requirements are evaluated afresh and never disqualify a driver for other games. */
public final class DriverChoice {
    public enum Reason { LOAD, DEVICE, STOPPED, FEATURES, LIMITED }

    public static final class Driver {
        public final String path, revision;
        public Driver(String path, String revision) {
            this.path = path;
            this.revision = revision;
        }
        public boolean system() { return path.isEmpty(); }
    }

    public interface Probe {
        String check(Driver driver, File marker);
    }

    public static final class Result {
        public final Driver driver;
        public final String facts;
        public final Reason reason;
        final File marker;
        private final File notice;

        Result(Driver driver, String facts, Reason reason, File notice, File marker) {
            this.driver = driver;
            this.facts = facts;
            this.reason = reason;
            this.notice = notice;
            this.marker = marker;
        }

        /** Called only for a visible launch. A background compiler cannot consume the player's explanation. */
        public boolean firstNotice() {
            if (reason == null || driver == null) return false;
            try { return notice.createNewFile(); }
            catch (IOException e) { return true; }
        }
    }

    private final File directory;
    private final String system;
    public DriverChoice(File directory, String systemRevision) {
        this.directory = directory;
        this.system = systemRevision;
    }

    private File record(Driver d, String suffix) {
        String key = system + "\n" + d.path + "\n" + d.revision;
        return new File(directory, UUID.nameUUIDFromBytes(key.getBytes(StandardCharsets.UTF_8)) + suffix);
    }

    public File marker(Driver d) { return record(d, ".loading"); }

    // The native loader writes the marker under a process lock and removes it on success. A dead process loses
    // the lock, even after a native crash. A simultaneous live check in another process is not a crash.
    private Reason interrupted(Driver d) {
        File file = marker(d);
        // Android can also kill a healthy start for memory. A day later the driver gets another try.
        if (!file.isFile() || System.currentTimeMillis() - file.lastModified() > 86_400_000L) return null;
        try (RandomAccessFile in = new RandomAccessFile(file, "rw"); FileLock held = in.getChannel().tryLock()) {
            if (held == null) return null;
            int c = in.read();
            return c == '!' ? Reason.LOAD : c == '+' ? Reason.STOPPED : null;
        } catch (IOException | OverlappingFileLockException e) { return null; }
    }

    private String read(Driver d) {
        File file = record(d, ".check");
        try { return file.isFile() ? new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8) : null; }
        catch (IOException e) { return null; }
    }

    private void remember(Driver d, String facts) {
        if (facts == null || facts.equals(read(d))) return;
        File temp = null;
        try {
            temp = File.createTempFile("check", ".tmp", directory);
            Files.write(temp.toPath(), facts.getBytes(StandardCharsets.UTF_8));
            Files.move(temp.toPath(), record(d, ".check").toPath(), java.nio.file.StandardCopyOption.ATOMIC_MOVE,
                    java.nio.file.StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException ignored) { /* A full volume cannot keep a decision. It can still use it this time. */ }
        finally { if (temp != null) temp.delete(); }
    }

    private static Reason failure(Driver d, String answer, List<Readiness.Req> game) {
        if (answer == null) return null;   // no check in an older host, or a progress lookup before the first check
        Map<String, String> facts = Readiness.facts(answer);
        if ("device".equals(facts.get("driver.failure"))) return Reason.DEVICE;
        if ("features".equals(facts.get("driver.failure"))) return Reason.FEATURES;
        if (facts.containsKey("error")) return Reason.LOAD;
        if (facts.containsKey("unchecked")) return null;
        if (!d.system() && (facts.getOrDefault("driver.custom", "").isEmpty() || "0".equals(facts.get("driver.customMapped"))))
            return Reason.LOAD;   // the loader quietly substituted the phone's driver
        // Missing texture tables affect bindless shaders. A game that never uses one can still play.
        Reason limited = null;
        for (Readiness.Req r : Readiness.HOST) {
            if (!r.required || r.fact.startsWith("android.") || Readiness.meets(facts, r)) continue;
            if (r.fact.startsWith("feature.descriptorBinding") || r.fact.equals("feature.runtimeDescriptorArray"))
                limited = Reason.LIMITED;
            else return Reason.FEATURES;
        }
        for (Readiness.Req r : game)
            if (r.required && !r.fact.startsWith("android.") && !r.fact.equals("ram_gib") && !Readiness.meets(facts, r)) return Reason.LIMITED;
        return limited;
    }

    /** The selected driver first, then the phone's driver, then installed alternatives. Reuse a successful check
     * for subsequent compiler passes. Play does its usual live check on the actual device. */
    public Result choose(Driver requested, List<Driver> installed, List<Readiness.Req> game, boolean compiler, Probe probe) {
        if (probe != null) directory.mkdirs();
        Map<String, Driver> order = new LinkedHashMap<>();
        order.put(requested.path, requested);
        order.putIfAbsent("", new Driver("", ""));
        for (Driver d : installed) order.putIfAbsent(d.path, d);
        Reason reason = null;
        Result limited = null;
        String failed = null;
        File notice = record(requested, ".shown");
        for (Driver d : order.values()) {
            Reason bad = interrupted(d);
            String facts = read(d);
            if (bad == null) {
                bad = failure(d, facts, game);
                if (probe != null && bad == null && (facts == null || !compiler)) {
                    facts = probe.check(d, marker(d));
                    bad = failure(d, facts, game);
                    if (facts != null && !facts.startsWith("unchecked=") && !facts.contains("driver.transient=1")) remember(d, facts);
                }
            }
            if (bad == null) return new Result(d, facts, reason, notice, marker(d));
            if (bad == Reason.LIMITED && limited == null) limited = new Result(d, facts, reason, notice, marker(d));
            if (reason == null) {
                reason = bad == Reason.LIMITED ? Reason.FEATURES : bad;
                failed = facts;
            }
        }
        // If nothing meets every shader requirement, preserve the existing warning and Try anyway.
        return limited != null ? limited : new Result(null, failed, reason, notice, null);
    }

    /** Interpret the last override exactly as the loader does. The empty path is the system driver. */
    public static String path(String[] env) {
        String path = "";
        for (String s : env) if (s.startsWith("DM_VK_DRIVER=")) path = s.substring("DM_VK_DRIVER=".length());
        return path.equals("system") ? "" : path;
    }

    public static void apply(List<String> env, String path) {
        env.removeIf(s -> s.startsWith("DM_VK_DRIVER="));
        env.add("DM_VK_DRIVER=" + (path.isEmpty() ? "system" : path));
    }
}
