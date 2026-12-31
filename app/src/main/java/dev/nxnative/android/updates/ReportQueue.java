package dev.nxnative.android.updates;

import java.io.File;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.Arrays;
import java.util.Comparator;

/** The only persistent payloads are the exact bytes approved for this endpoint. No log paths or URIs. */
public final class ReportQueue {
    public static final int MAX_REPORTS = 8, MAX_BYTES = 800 * 1024;
    private static final String ID = "[A-Z2-9]{4}-[A-Z2-9]{4}";
    private final File dir;
    private final File consent;

    public ReportQueue(File dir) {
        this.dir = dir;
        consent = new File(dir, "automatic");
    }

    private void write(File target, byte[] data) throws IOException {
        Files.createDirectories(dir.toPath());
        File tmp = File.createTempFile("pending-", ".tmp", dir);
        try {
            Files.write(tmp.toPath(), data);
            Files.move(tmp.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE);
        } finally {
            tmp.delete();
        }
    }

    public synchronized File[] pending() {
        File[] entries = dir.listFiles((d, n) -> n.matches(ID + "(?:-auto)?\\.json"));
        if (entries == null) return new File[0];
        Arrays.sort(entries, Comparator.comparingLong(File::lastModified).thenComparing(File::getName));
        return entries;
    }

    public static String id(File f) { return f.getName().substring(0, 9); }
    public static boolean automatic(File f) { return f.getName().endsWith("-auto.json"); }
    public boolean optedIn(long start) {
        long since = consent.lastModified();   // zero if removed while checking consent
        return since > 0 && since <= start && consent.isFile();
    }

    synchronized void optIn(boolean on) throws IOException {
        if (on) write(consent, new byte[0]);
        else {
            Files.deleteIfExists(consent.toPath());
            for (File f : pending()) if (automatic(f)) Files.deleteIfExists(f.toPath());
        }
    }

    synchronized void clear() throws IOException {
        for (File f : pending()) Files.deleteIfExists(f.toPath());
    }

    public synchronized void add(String id, byte[] data, boolean auto, long started) throws IOException {
        if (!id.matches(ID) || data.length == 0 || data.length > MAX_BYTES || auto && !optedIn(started)) throw new IOException();
        File[] files = pending();
        if (files.length >= MAX_REPORTS) throw new IOException();
        for (File f : files) if (id.equals(id(f))) throw new IOException();
        write(new File(dir, id + (auto ? "-auto.json" : ".json")), data);
        if (auto && !optedIn(started)) Files.deleteIfExists(new File(dir, id + "-auto.json").toPath());
    }

    // Opening the connection may have taken seconds. Recheck just before writing,
    // without holding the queue lock across network I/O.
    public boolean writeIfPending(File file, byte[] body, OutputStream out) throws IOException {
        if (!file.isFile() || automatic(file) && !optedIn(file.lastModified())) return false;
        out.write(body);
        return true;
    }

    public synchronized void finish(File file, boolean delivered) throws IOException {
        if (!file.isFile()) return;
        write(new File(dir, delivered ? "sent" : "failed"), id(file).getBytes(StandardCharsets.US_ASCII));
        Files.deleteIfExists(file.toPath());
    }

    String last(boolean delivered) {
        String s = read(delivered ? "sent" : "failed");
        return s.matches(ID) ? s : "";
    }

    private String read(String name) {
        try { return new String(Files.readAllBytes(new File(dir, name).toPath()), StandardCharsets.US_ASCII); }
        catch (IOException e) { return ""; }
    }

    public long delay(long now) {
        try { return Math.max(0, Math.min(86400000L, Long.parseLong(read("retry")) - now)); }
        catch (NumberFormatException e) { return 0; }
    }

    public synchronized void defer(long now, String retryAfter) throws IOException {
        long seconds;
        try { seconds = Long.parseLong(retryAfter); }
        catch (NumberFormatException e) { seconds = 900; }
        long at = now + Math.min(86400, Math.max(60, seconds)) * 1000;
        write(new File(dir, "retry"), Long.toString(at).getBytes(StandardCharsets.US_ASCII));
    }

    public static boolean permanent(int status) {
        return status == 400 || status == 409 || status == 413 || status == 415 || status == 422;
    }
}
