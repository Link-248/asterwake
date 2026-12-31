package dev.nxnative.android.formats;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.channels.FileLock;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.locks.ReentrantLock;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Unpacking a GPU driver zip (GpuDriver.install) into &lt;root&gt;/&lt;name&gt;/. No Android classes: the JVM test (DriverZipJvmTest, run by
 * app/tests/test_android_driverzip.py) runs it on the Mac. GpuDriver passes the meta.json parser (org.json on the phone).
 * <ul>
 * <li>The zip is unpacked into &lt;root&gt;/.installing first, flat (a folder in the zip is dropped, so no entry can leave it), at most 256 files and 512 MB.</li>
 * <li>Anything the zip reader throws, IOException or not (ZipInputStream throws IllegalArgumentException for an entry name that is not UTF-8), becomes an
 *     IOException with the reason: an install fails, it never crashes the app.</li>
 * <li>Only a checked copy (meta.json, the library it names) replaces an installed driver of the same name: the old folder is kept as .replaced-&lt;name&gt; until the
 *     new one has its name, and put back when that rename fails. A failed install leaves no .installing folder and the installed drivers as they were, so the
 *     picked driver (a folder name in the app's settings) stays valid. Listing restores a missing folder. Cleanup waits for the next install (recover).</li>
 * <li>One install at a time (a lock): the picker, Download… and adb may overlap.</li>
 * </ul>
 */
public final class DriverZip {
    static final int MAX_FILES = 256, MAX_META = 64 * 1024;
    static final long MAX_BYTES = 512L << 20;
    static final String INSTALLING = ".installing", REPLACED = ".replaced-";
    // Serialize threads before opening the file lock. Closing a second descriptor can release this process's lock.
    private static final ReentrantLock LOCK = new ReentrantLock();

    // The launcher and the game can both install into the same staging folder. Keep the lock outside it and its cleanup.
    private static RandomAccessFile lockFile(File root) throws IOException {
        return new RandomAccessFile(new File(root.getParentFile(), root.getName() + ".install.lock"), "rw");
    }

    private DriverZip() {}

    /** meta.json's fields: { name (may be empty), libraryName }, or null when it is not a driver's meta.json */
    public interface MetaReader { String[] read(byte[] json); }

    /** Remove only the checked installs, under the same lock as replacement. Installed zips are flat, so never follow a link or descend into a folder. */
    public static List<File> remove(File root, List<File> checked) {
        List<File> removed = new ArrayList<>();
        LOCK.lock();
        try (RandomAccessFile file = lockFile(root); FileLock held = file.getChannel().lock()) {
            for (File dir : checked) {
                if (!root.equals(dir.getParentFile()) || dir.getName().startsWith(".")) continue;
                // A stop after publication can leave a backup. Never let a later lookup undo this removal.
                File old = new File(root, REPLACED + dir.getName());
                if (!Files.notExists(old.toPath(), LinkOption.NOFOLLOW_LINKS) && (!hasMeta(dir) || !removeFlat(old))) continue;
                if (removeFlat(dir)) removed.add(dir);
            }
        } catch (IOException e) { /* the caller reports every driver left in place */ }
        finally { LOCK.unlock(); }
        return removed;
    }

    private static boolean hasMeta(File dir) {
        File meta = new File(dir, "meta.json");
        return Files.isDirectory(dir.toPath(), LinkOption.NOFOLLOW_LINKS)
                && Files.isRegularFile(meta.toPath(), LinkOption.NOFOLLOW_LINKS) && meta.length() > 0;
    }

    private static boolean removeFlat(File dir) {
        if (!Files.isDirectory(dir.toPath(), LinkOption.NOFOLLOW_LINKS)) return false;
        File[] files = dir.listFiles();
        if (files == null || Arrays.stream(files).anyMatch(File::isDirectory)) return false;
        for (File f : files) f.delete();
        return dir.delete();
    }

    public static void deleteTree(File f) {
        File[] l = Files.isDirectory(f.toPath(), LinkOption.NOFOLLOW_LINKS) ? f.listFiles() : null;
        if (l != null) for (File x : l) deleteTree(x);
        f.delete();
    }

    /** A folder name made of [A-Za-z0-9._-], never starting with "." or "_", at most 64 characters */
    static String safe(String s) {
        String t = s.replaceAll("[^A-Za-z0-9._-]+", "_").replaceAll("^[._]+", "");
        return t.length() > 64 ? t.substring(0, 64) : t;
    }

    /** A killed install's leftovers: keep the previous driver if its name cannot be restored. */
    static void recover(File root) {
        File[] entries = root.listFiles();
        if (entries != null) recover(root, entries, true);
    }

    private static void recover(File root, File[] entries, boolean cleanup) {
        for (File f : entries) {
            String n = f.getName();
            if (cleanup && n.equals(INSTALLING)) deleteTree(f);
            else if (n.startsWith(REPLACED) && Files.isDirectory(f.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                String name = n.substring(REPLACED.length());
                if (name.isEmpty() || !name.equals(safe(name))) continue;
                File dir = new File(root, name);
                if (Files.notExists(dir.toPath(), LinkOption.NOFOLLOW_LINKS)) f.renameTo(dir);
                else if (cleanup && hasMeta(dir)) deleteTree(f);
            }
        }
    }

    /** Settings and launch can read on the UI thread. Only restore missing names, never wait for extraction or clean staging here. */
    public static File[] installed(File root) {
        File[] entries = root.listFiles();
        if (entries == null) return null;
        if (Arrays.stream(entries).anyMatch(f -> f.getName().startsWith(REPLACED))) {
            if (!LOCK.isHeldByCurrentThread() && LOCK.tryLock()) {
                try (RandomAccessFile file = lockFile(root); FileLock held = file.getChannel().tryLock()) {
                    if (held != null) recover(root, entries, false);
                } catch (IOException e) { /* leave the backup for a later lookup */ }
                finally { LOCK.unlock(); }
            }
            // Another reader or the installer may have finished the rename too.
            entries = root.listFiles();
            if (entries == null) return null;
        }
        return Arrays.stream(entries).filter(d -> !d.getName().startsWith(".") && d.isDirectory()).toArray(File[]::new);
    }

    public static byte[] readMeta(File f) {
        if (!f.isFile() || f.length() > MAX_META) return null;
        try (InputStream in = new FileInputStream(f)) { return Streams.readAll(in); }
        catch (IOException | SecurityException e) { return null; }
    }

    /** Unpacks the zip into root/&lt;name from its meta.json, else fallbackName&gt;/ and returns that folder; throws with the reason, leaving root as it was */
    public static File install(File root, InputStream zin, String fallbackName, MetaReader meta) throws IOException {
        if (!root.mkdirs() && !Files.isDirectory(root.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("cannot create " + root);
        LOCK.lock();
        try (RandomAccessFile file = lockFile(root); FileLock held = file.getChannel().lock()) {
            recover(root);
            File tmp = new File(root, INSTALLING);
            if (!tmp.mkdirs()) throw new IOException("cannot create " + tmp);
            try {
                return unpack(root, tmp, zin, fallbackName, meta);
            } catch (IOException e) {
                if (e.getMessage() != null && !e.getMessage().isEmpty()) throw e;
                throw new IOException("the zip cannot be read (damaged or cut short: " + e.getClass().getSimpleName() + ")", e);   // EOFException has no message
            } catch (RuntimeException e) {   // the zip reader's IllegalArgumentException ("MALFORMED" names), a damaged zip's other surprises
                throw new IOException("the zip cannot be read (damaged, or a file name in it is not UTF-8): " + (e.getMessage() != null ? e.getMessage() : e.getClass().getSimpleName()), e);
            } finally { deleteTree(tmp); }
        } finally { LOCK.unlock(); }
    }

    /** The zip as the one folder of root, named id; what an older APK installed there goes */
    public static void installOnly(File root, InputStream zin, String id, String lib) throws IOException {
        install(root, zin, id, meta -> new String[] {id, lib});
        File[] all = root.listFiles();
        if (all != null) for (File d : all) if (!d.getName().equals(id)) deleteTree(d);
    }

    private static File unpack(File root, File tmp, InputStream zin, String fallbackName, MetaReader meta) throws IOException {
        try (ZipInputStream z = new ZipInputStream(zin)) {
            ZipEntry e; byte[] b = new byte[1 << 16]; int files = 0; long total = 0;
            while ((e = z.getNextEntry()) != null) {
                if (e.isDirectory()) continue;
                String n = new File(e.getName().replace('\\', '/')).getName();   // drivers are flat; a folder in the zip is dropped, and no entry can leave the target folder
                if (n.isEmpty() || n.startsWith(".")) continue;
                if (++files > MAX_FILES) throw new IOException("more than " + MAX_FILES + " files: not a driver zip");
                try (OutputStream out = new FileOutputStream(new File(tmp, n))) {
                    int k;
                    while ((k = z.read(b)) > 0) {
                        if ((total += k) > MAX_BYTES) throw new IOException("more than 512 MB unpacked: not a driver zip");
                        out.write(b, 0, k);
                    }
                }
            }
        }
        byte[] mj = readMeta(new File(tmp, "meta.json"));
        String[] m = mj == null ? null : meta.read(mj);
        if (m == null) throw new IOException("no meta.json in the zip: not a driver package (or not a zip)");
        String lib = m[1] == null ? "" : m[1];
        if (lib.isEmpty() || lib.contains("/") || lib.contains("\\") || !new File(tmp, lib).isFile())
            throw new IOException("meta.json names " + (lib.isEmpty() ? "no library" : lib + ", which is not in the zip"));
        String name = safe(m[0] == null ? "" : m[0]);
        if (name.isEmpty()) name = safe(fallbackName);
        if (name.isEmpty()) name = "driver";
        File dir = new File(root, name), old = new File(root, REPLACED + name);
        if (!Files.notExists(old.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("cannot restore the earlier driver " + name);
        if (!Files.notExists(dir.toPath(), LinkOption.NOFOLLOW_LINKS)
                && (!Files.isDirectory(dir.toPath(), LinkOption.NOFOLLOW_LINKS) || !dir.renameTo(old)))
            throw new IOException("cannot replace the installed " + name);
        if (!tmp.renameTo(dir)) {
            if (old.exists() && !old.renameTo(dir)) throw new IOException("cannot move the driver to " + dir + " (the earlier one is kept as " + old + ")");
            throw new IOException("cannot move the driver to " + dir);
        }
        deleteTree(old);
        return dir;
    }
}
