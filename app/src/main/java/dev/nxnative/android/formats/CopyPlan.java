package dev.nxnative.android.formats;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.util.function.BooleanSupplier;
import java.util.function.LongConsumer;

/**
 * The pure part of Copy into the app (GameCopy): where a picked dump or .nup goes in app storage, which names may be written there, and whether it fits.
 * No Android classes, so the JVM test (CopyPlanJvmTest) checks it.
 */
public final class CopyPlan {
    // One worker copies the whole selection, including files reopened after a short read.
    private final Pace pace;
    private final byte[] buf;
    private byte[] kept;

    public CopyPlan() {
        pace = new Pace();
        buf = new byte[1 << 20];
    }

    /** Space kept free on the volume after a copy (the packer's work files, the pack, the saves and the system need room too) */
    static final long RESERVE = 2L << 30;

    /** The folder copies go to: &lt;app storage&gt;/games */
    public static File games(File appRoot) { return new File(appRoot, "games"); }

    /** Whether path lies inside app storage's games folder (a copy: no All files access needed to read it, and Remove can delete it) */
    public static boolean isCopy(File appRoot, String path) {
        if (path == null) return false;
        String g = games(appRoot).getAbsolutePath() + File.separator, p = new File(path).getAbsolutePath();
        return p.startsWith(g) && p.length() > g.length();
    }

    /** Whether path lies inside app storage at all (the app reads it without All files access) */
    public static boolean inApp(File appRoot, String path) {
        if (path == null) return false;
        String r = appRoot.getAbsolutePath() + File.separator, p = new File(path).getAbsolutePath();
        return p.startsWith(r);
    }

    /**
     * Whether nothing can be said about a listed folder now: its storage is not there (an SD card not mounted yet), or this app may not look (mayLook false: a shared folder without All
     * files access). A choice that depends on what it holds waits for a later start (AppStorage.ownPack)
     */
    public static boolean unseen(File dir, boolean mayLook) {
        if (!mayLook) return true;
        File at = dir.getAbsoluteFile();
        while (at != null && !at.exists()) at = at.getParentFile();
        return at == null || at.getPath().matches("/|/storage|/storage/emulated|/mnt|/mnt/media_rw");
    }

    private static final java.util.regex.Pattern APP_FOLDER = java.util.regex.Pattern.compile(
            "(?i)^/(?:(?:sdcard|storage/(?:emulated/\\d+|self/primary|[^/]+)|data/media/\\d+)/Android/(?:data|obb)|data/(?:data|user(?:_de)?/\\d+))/([^/]+)");

    /** The other app whose own storage holds path, null when none does (this app's own, or a shared folder such as Download). own: this app's package. Such a folder is never written to */
    public static String otherApp(String path, String own) {
        java.util.regex.Matcher m = path == null ? null : APP_FOLDER.matcher(new File(path).toPath().toAbsolutePath().normalize().toString());   // (Download/../Android/data/x is x's too)
        return m != null && m.find() && !m.group(1).equals(own) ? m.group(1) : null;
    }

    /** Whether path lies in this app's own storage (own: its package) and that folder can't be seen now: it is there as long as the app is, so nothing in it is known to be gone */
    public static boolean ownHidden(String path, String own) {
        java.util.regex.Matcher m = APP_FOLDER.matcher(path);
        return m.find() && m.group(1).equals(own) && !new File(m.group()).exists();
    }

    /** A provider's display name as one safe file name: null for none, ".", "..", ".import" (its .part is ImportLine's folder), or one with a path separator or a NUL in it (refused, not repaired) */
    public static String safeName(String name) {
        if (name == null) return null;
        String n = name.trim();
        if (n.isEmpty() || n.equals(".") || n.equals("..") || n.equalsIgnoreCase(".import") || n.indexOf('/') >= 0 || n.indexOf('\\') >= 0 || n.indexOf('\0') >= 0) return null;
        return n;
    }

    /** A free name for a new copy. A player's folder can itself be named &lt;name&gt;.part. The caller creates the file or folder exclusively. */
    public static File partOf(File dest) {
        File part = new File(dest.getParentFile(), dest.getName() + ".part");
        for (int i = 1; Files.exists(part.toPath(), LinkOption.NOFOLLOW_LINKS); i++)
            part = new File(dest.getParentFile(), dest.getName() + "." + i + ".part");
        return part;
    }

    /** Only a direct child named by the interrupted copy's record can be resumed or cleaned up. */
    public static File recordedPart(File games, String path) {
        if (path == null) return null;
        File f = new File(path);
        String n = f.getName();
        if (!games.equals(f.getParentFile()) || !n.endsWith(".part") || safeName(n.substring(0, n.length() - 5)) == null
                || Files.isSymbolicLink(games.toPath()) || Files.isSymbolicLink(f.toPath())) return null;
        return f;
    }

    /** null when total bytes fit in usable with RESERVE left, else what to tell the user */
    public static String fits(long total, long usable) {
        if (usable >= RESERVE && total >= 0 && total <= usable - RESERVE) return null;
        return "Not enough free space: the copy needs " + gib(total) + " GiB and " + gib(RESERVE) + " GiB stay free for Prepare and the saves; " + gib(usable) + " GiB are free.";
    }

    /**
     * null when a copied file has the size its provider reported (or the provider reported none: expected of 0 or less), else what to tell the user. A stream that
     * ends early (a provider that drops the connection, a cloud file not fully local) reads as end of file, so without this check a cut copy was renamed to a game
     * and a game file with a hole is only found when the host reads it (zero-filled textures, Forgejo #290 #291 #342).
     */
    public static String shortBy(long expected, long written, String what) {
        if (expected <= 0 || written == expected) return null;
        return what + " came out " + (written < expected ? (expected - written) + " bytes short" : (written - expected) + " bytes long") + " (" + written + " of " + expected + "): the provider ended the file early or changed it while it was copied";
    }

    public interface Source { InputStream open() throws IOException; }

    private static void checkStop(BooleanSupplier stop) throws IOException {
        if (stop.getAsBoolean()) throw new IOException("stopped");
    }

    /**
     * Copies from (size bytes, 0 when its provider does not say) to out, going on after what an earlier copy left in out. sure: the phone has not restarted since, so
     * what out holds is what was written; else it is compared with the source first, because a file can keep its length and lose its bytes. A source that ends early is
     * opened again as long as that gets further. written: the bytes that out has more. Returns out's length
     */
    public long copy(Source from, File out, long size, boolean sure, BooleanSupplier stop, LongConsumer written) throws IOException {
        checkStop(stop);
        if (Files.isSymbolicLink(out.toPath())) throw new IOException("cannot copy through a link: " + out);
        if (size > 0 && out.length() > size && !out.delete()) throw new IOException("cannot write " + out);
        long[] told = {0};
        for (long before = out.length();; before = out.length(), sure = true) {
            try {
                if (!(sure && size > 0 && out.length() == size)) once(from, out, sure, stop, n -> { if (n > told[0]) { written.accept(n - told[0]); told[0] = n; } });
                else {
                    // The previous copy may have stopped between its last write and the final sync.
                    try (java.nio.channels.FileChannel ch = java.nio.channels.FileChannel.open(out.toPath(), java.nio.file.StandardOpenOption.WRITE, LinkOption.NOFOLLOW_LINKS)) {
                        ch.force(true);
                    }
                    if (size > told[0]) written.accept(size - told[0]);
                }
                checkStop(stop);
                if (size <= 0 || out.length() >= size || out.length() <= before) return out.length();
            } catch (IOException e) {
                if (stop.getAsBoolean() || size <= 0 || out.length() <= before) throw e;
            }
        }
    }

    // A file seek only moves the cursor. A pipe or generic stream may read and discard the prefix.
    private static boolean seekable(InputStream in) {
        if (!(in instanceof FileInputStream)) return false;
        try { ((FileInputStream) in).getChannel().position(); return true; }
        catch (IOException e) { return false; }
    }

    private void once(Source from, File out, boolean sure, BooleanSupplier stop, LongConsumer reached) throws IOException {
        try (InputStream in = from.open(); RandomAccessFile o = new RandomAccessFile(out, "rw")) {
            if (in == null) throw new IOException("cannot open the original of " + out.getName());
            long have = o.length(), at = 0;
            boolean seek = sure && have > 0 && seekable(in);
            boolean skip = sure && (seek || !(in instanceof FileInputStream));
            while (at < have) {
                checkStop(stop);
                long left = have - at, n = skip ? in.skip(Math.min(left, buf.length)) : 0;
                if (n > 0) {
                    if (!seek) pace.did(n);
                } else {
                    checkStop(stop);
                    int k = in.read(buf, 0, (int) Math.min(buf.length, left));
                    if (k <= 0) break;
                    checkStop(stop);
                    pace.did(k);
                    if (!sure) {
                        if (kept == null) kept = new byte[buf.length];
                        o.seek(at);
                        o.readFully(kept, 0, k);
                        if (!same(buf, kept, k)) {
                            o.seek(at);
                            checkSpace(out, k);
                            o.write(buf, 0, k);
                            have = at + k;
                        }
                    }
                    n = k;
                }
                at += n;
                if (!seek || at == have) reached.accept(at);   // a fast seek only needs one progress update
            }
            checkStop(stop);
            o.setLength(at);
            o.seek(at);
            while (true) {
                checkStop(stop);
                int n = in.read(buf);
                checkStop(stop);
                if (n <= 0) break;
                checkSpace(out, n);
                o.write(buf, 0, n);
                pace.did(n);
                reached.accept(at += n);
            }
            o.getFD().sync();   // on the storage before its copy counts as made
        }
    }

    /** Sizes from the provider may be missing or stale, and another writer can use the space while we copy. */
    private static void checkSpace(File out, int bytes) throws IOException {
        String why = fits(bytes, out.getUsableSpace());
        if (why != null) throw new IOException(why);
    }

    private static boolean same(byte[] a, byte[] b, int n) {
        for (int i = 0; i < n; i++) if (a[i] != b[i]) return false;
        return true;
    }

    public static String gib(long b) { return String.format(java.util.Locale.ROOT, "%.1f", b / (double) (1L << 30)); }
}
