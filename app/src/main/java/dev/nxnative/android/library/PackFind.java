package dev.nxnative.android.library;

import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.formats.GameInput;
import dev.nxnative.android.formats.Nup;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/**
 * Add game's two searches, with no Android classes (the JVM test, app/src/jvmtest, runs them on the Mac):
 * <ul>
 * <li>{@link #candidates} and {@link #best}: the pack folders that may hold a game's pack, and the best of them. The candidates, in this order: the picked pack
 *     folder (Folders), the app's packs/&lt;id&gt; (AppStorage), the places beside and inside the game as before (Pack.find), then, for the folder holding the game
 *     (the game folder itself for a dump folder, the .nup's folder for a .nup) and its ancestors up to {@link #LEVELS} levels and never above the storage volume's
 *     root: every &lt;dir&gt;/&lt;id&gt;-work/&lt;any name&gt;/ with a pack.tsv (a pack copied as xlate2-pack, android-pack-1.8.0, …) and
 *     &lt;dir&gt;/android-pack. Only a stat per folder; at most {@link #MAX_PACKS} pack.tsv are read. {@link #best} keeps the packs of this title whose code runs
 *     with the game (the Judge: PackCheck.blocking on the phone), and of those one with this APK's shader library ({@link #READY}) before one
 *     whose shaders are built as it runs ({@link #ON_DEMAND}); within a tier the first candidate wins (the picked folder, then the app's, then the nearest).
 *     A pack whose code is of another game build is never chosen.</li>
 * <li>{@link #gamesIn}: the games a picked folder holds (Add game on a folder adds all of them): each .nup in it and each dump subfolder (base/exefs/main.npdm
 *     or exefs/main.npdm) one level deep, not work or pack folders.</li>
 * </ul>
 */
public final class PackFind {
    static final int LEVELS = 3;        // ancestors of the game's folder searched (the folder itself, then up to three above it)
    static final int MAX_PACKS = 48;    // pack.tsv files read for one game at most
    public static final int READY = 0, ON_DEMAND = 1;

    private PackFind() {}

    /** Whether a pack's code runs with the game: null when it does, else why not (PackCheck.blocking: unfinished, being rewritten, another game build) */
    interface Judge { String code(Pack p); }

    /** The chosen pack folder, its pack, and its tier (READY: plays now; ON_DEMAND: plays now, its shaders are built as it runs) */
    public static final class Found {
        public final File dir;
        public final Pack pack;
        public final int tier;

        Found(File dir, Pack pack, int tier) { this.dir = dir; this.pack = pack; this.tier = tier; }
    }

    /**
     * The folders that may hold the game's pack, in the order best() prefers them, each once; only those with a pack.tsv (a stat each), at most MAX_PACKS.
     * picked, app: the picked pack folder and the app's packs/&lt;id&gt; (null: none). root: the storage volume's root (volumeRoot), never searched above
     */
    static List<File> candidates(File picked, File app, File game, String id, File root) {
        Set<File> c = new LinkedHashSet<>();
        if (picked != null) c.add(picked.getAbsoluteFile());
        if (app != null) c.add(app.getAbsoluteFile());
        game = game.getAbsoluteFile();
        File old = Pack.find(game, id);   // the places of before (beside and inside the game) keep their place in the order
        if (old != null) c.add(old.getAbsoluteFile());
        if (game.isDirectory()) {
            c.add(new File(game, "android-pack"));
            addWork(c, new File(game, id + "-work"));
        }
        File dir = game.isDirectory() ? game : game.getParentFile();
        File top = root == null ? null : root.getAbsoluteFile();
        for (int level = 0; dir != null && level <= LEVELS; level++) {
            addWork(c, new File(dir, id + "-work"));
            c.add(new File(dir, "android-pack"));
            if (dir.equals(top)) break;
            dir = dir.getParentFile();
        }
        List<File> out = new ArrayList<>();
        for (File f : c) {
            if (out.size() >= MAX_PACKS) break;
            if (new File(f, "pack.tsv").isFile()) out.add(f);
        }
        return out;
    }

    /** Every subfolder of an &lt;id&gt;-work folder, sorted by name (a pack there may have any name); not the half-written ones (.partial, .replaced, …) */
    private static void addWork(Set<File> c, File work) {
        File[] subs = work.listFiles(f -> f.isDirectory() && !f.getName().startsWith("."));
        if (subs == null) return;
        Arrays.sort(subs);
        for (File s : subs) c.add(s);
    }

    /**
     * The best pack of the candidates for the game of title id, null when none plays. layer: the shader layer covers the game (ShaderLibs.layerCovers), so a pack with no
     * library of this version still plays (ON_DEMAND) and is chosen when no better one is there
     */
    static Found best(List<File> candidates, String id, Judge judge, boolean layer) {
        Found demand = null;
        for (File d : candidates) {
            Pack p;
            try { p = Pack.read(d); } catch (IOException e) { continue; }
            if (p.simulated || !p.titleId.equals(id)) continue;
            int tier = shaderTier(d, id, layer);
            if (tier < 0 || tier == ON_DEMAND && demand != null) continue;
            if (judge.code(p) != null) continue;   // its code would not run with this game (another build, unfinished): never chosen
            if (tier == READY) return new Found(d, p, READY);
            demand = new Found(d, p, ON_DEMAND);
        }
        return demand;
    }

    /**
     * READY when the pack has this APK's shader library (Pack.libraryProblem null). ON_DEMAND when it has none of this version at all (one of other tables is not a gap the
     * layer fills) and the layer covers the game: it plays, with the shaders it has and the ones the layer builds as the game runs. Else -1
     */
    static int shaderTier(File packDir, String id, boolean layer) {
        if (Pack.libraryProblem(packDir, id) == null) return READY;
        return layer && new File(packDir, "pack.tsv").isFile() && Pack.libraryOf(packDir) == null && Profile.of(id) != null ? ON_DEMAND : -1;
    }

    /** The root of the storage volume a path is on: /storage/emulated/&lt;user&gt; or /storage/&lt;volume ID&gt;; null for a path elsewhere (then only LEVELS bounds the search) */
    static File volumeRoot(File f) {
        for (File d = f.getAbsoluteFile(); d != null; d = d.getParentFile()) {
            File p = d.getParentFile();
            if (p == null) return null;
            String pp = p.getPath();
            if (pp.equals("/storage/emulated") || pp.equals("/storage") && !d.getName().equals("emulated") && !d.getName().equals("self")) return d;
        }
        return null;
    }

    /**
     * The games a picked folder holds, sorted by name: its game files, known by their content whatever they are called, a split one once (GameInput), and its subfolders
     * with base/exefs/main.npdm or exefs/main.npdm, one level deep; not an &lt;id&gt;-work folder (extraction and work files) and not a pack folder (pack.tsv)
     */
    public static List<File> gamesIn(File dir) {
        List<File> out = new ArrayList<>();
        File[] l = dir.listFiles();
        if (l == null) return out;
        Arrays.sort(l);
        for (File f : l) {
            if (f.getName().startsWith(".")) continue;
            if (f.isFile() && (Nup.isNup(f) || Nup.wrongCase(f))) {
                if (!companion(f, l)) out.add(f);
            }
            else if (GameInput.listed(f)) out.add(f);
            else if (f.isDirectory() && !f.getName().matches("(?i)[0-9a-f]{16}-work") && !new File(f, "pack.tsv").isFile() && (Pack.npdmOf(f) != null || DumpLayout.Split.from(f) != null)) out.add(f);
        }
        return out;
    }

    /**
     * A file picked inside a dump folder (Add game opens the file picker) → that dump folder: the outermost folder above it with a main.npdm (Pack.npdmOf: base/,
     * updates/&lt;v&gt;/ or exefs/), not above its volume's root; else the file itself, which Add game then says holds no game (a photo in Download is not a wish to search Download)
     */
    public static File dumpOf(File picked) {
        File dump = picked, stop = volumeRoot(picked);
        for (File d = picked.getParentFile(); d != null; d = d.getParentFile()) {
            if ((Pack.npdmOf(d) != null || DumpLayout.Split.from(d) != null)) dump = d;
            if (d.equals(stop)) break;
        }
        return dump;
    }

    /**
     * Whether a file of the list is a part of a game that another file of the list stands for, so that Add game lists that one only and it finds the rest beside
     * it (Nup.companions): a DLC NSP; an NSP of a version that a newer NSP of the game outranks, or of a game with a .nup beside it that has its base; a .nup with no
     * base package (an update or DLC of its own) beside a .nup of its game that has one. A .nup with a base package stands for itself, whatever else is beside it
     */
    private static boolean companion(File f, File[] folder) {
        boolean nup = f.getName().endsWith(Nup.EXT);
        if (!nup && !f.getName().endsWith(Nup.EXT_NSP)) return false;
        try {
            Nup me = Nup.peek(f);
            if (nup && me.base() != null) return false;
            Nup.Pkg mine = me.newest();
            if (mine == null && !nup) return true;   // a DLC NSP: it belongs to a game beside it, or to none (then nothing is lost: it is no game)
            for (File g : folder) {
                if (g.equals(f) || g.getName().startsWith(".") || !g.isFile()) continue;
                boolean gnup = g.getName().endsWith(Nup.EXT);
                if (!gnup && !g.getName().endsWith(Nup.EXT_NSP)) continue;
                Nup o;
                try { o = Nup.peek(g); } catch (IOException | RuntimeException e) { continue; }
                Nup.Pkg p = o.newest();
                if (p == null) continue;
                if (mine == null) {   // a .nup of DLC only: hidden when a game beside it has that DLC, else listed (Add game says why it is no game)
                    for (Nup.Pkg a : me.packages) {
                        long idx = a.titleId - p.titleId - 0x1000;
                        if (a.kind == Nup.ADDON && idx > 0 && idx <= 2000) return true;
                    }
                    continue;
                }
                if (p.titleId != mine.titleId) continue;   // another game
                if (gnup || nup) { if (gnup && o.base() != null) return true; continue; }
                if (p.version > mine.version || p.version == mine.version && g.getName().compareTo(f.getName()) < 0) return true;
            }
        } catch (IOException | RuntimeException e) {
            return false;   // unreadable: listed, so that Add game says why
        }
        return false;
    }
}
