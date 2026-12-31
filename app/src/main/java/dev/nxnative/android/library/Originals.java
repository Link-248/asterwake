package dev.nxnative.android.library;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.GameInput;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.formats.PathUtil;

import android.content.Context;
import android.net.Uri;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

/**
 * What the app's own game files were made from in this run (NspImport, GameCopy), to tell the player that the original no longer has to stay on the device. Only a whole import
 * or copy is recorded here; a game read where it is never is. The app deletes nothing of it
 */
public final class Originals {
    private Originals() {}

    private static final class Original {
        final File file; final long bytes;
        Original(File f, long n) { file = f; bytes = n; }
    }

    private static final Map<String, List<Original>> MADE = new ConcurrentHashMap<>();

    /** Every byte of the folder at from is in made (GameCopy) */
    static void copied(File made, File from, long bytes) { MADE.put(made.getPath(), List.of(new Original(from, bytes))); }

    /** made holds all that these game files hold (NspImport). One whose size cannot be told, or that is in the app itself, is left out */
    static void imported(Context c, File made, List<File> from) {
        List<Original> l = new ArrayList<>();
        for (File f : from) {
            File at = place(c, f);
            if (at == null) continue;
            long n = 0;
            for (File part : parts(f)) {
                long one = size(part);
                if (one <= 0) { n = 0; break; }
                n += one;
            }
            if (n > 0) l.add(new Original(at, n));
        }
        if (!l.isEmpty()) MADE.put(made.getPath(), l);
    }

    private static List<File> parts(File f) {
        try { return GameInput.parts(f); } catch (IOException e) { return List.of(); }
    }

    private static long size(File f) {
        try (Nup.Source s = Nup.source(f)) { return s.size; } catch (IOException e) { return 0; }
    }

    /** Where a file is on the device, also one picked without All files access; null when that cannot be told */
    private static File place(Context c, File f) {
        String u = PickedNup.uriOf(c, f);
        if (u == null) return f.getAbsoluteFile();
        String p = u.startsWith("file:") ? Uri.parse(u).getPath() : PathUtil.documentToPath(Uri.parse(u));
        return p == null ? null : new File(p);
    }

    /** What to tell the player about the originals of these games, once; null when there is nothing to say. Reads files: off the main thread */
    public static String notice(Context c, List<File> games) {
        List<Original> all = new ArrayList<>();
        for (File g : games) {
            List<Original> l = MADE.remove(g.getPath());
            if (l != null) all.addAll(l);
        }
        if (all.isEmpty()) return null;
        StorageScan.Roots r = AppStorage.roots(c, Game.load(c));
        for (File f : List.copyOf(r.parts)) { File at = place(c, f); if (at != null) r.parts.add(at); }
        StringBuilder names = new StringBuilder();
        long bytes = 0;
        for (Original o : all) {
            if (StorageScan.needed(r, o.file)) continue;
            names.append(names.length() > 0 ? "\n" : "").append(o.file.getName());
            bytes += o.bytes;
        }
        return bytes == 0 ? null : Tx.s(R.string.home_original_not_needed, names, StorageScan.bytes(bytes));
    }
}
