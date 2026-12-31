package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.NxPlayback;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.base.Verdict;
import dev.nxnative.android.base.Words;
import dev.nxnative.android.formats.Streams;
import dev.nxnative.android.library.BuildCheck;
import dev.nxnative.android.library.ComputeProgress;
import dev.nxnative.android.library.DumpCheck;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.library.PackZip;
import dev.nxnative.android.library.PrepareLine;
import dev.nxnative.android.library.PrepareText;
import dev.nxnative.android.library.RewriteKey;
import dev.nxnative.android.settings.Prefs;

import android.content.Context;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Whether a pack folder fits the picked game folder and this APK, in three parts, each with a sentence the user can act on:
 * <ul>
 * <li>{@link #build}: the pack is of the game build in the folder. pack.tsv's version and its build rows (main=…, sdk=…: the NSO build IDs the code was rewritten
 *     from) against the folder's update of that version, and that build against the builds this APK's host of that game supports (game.tsv build rows, Profile.buildMap).
 *     A mismatch means the rewritten code is of another game version: the game would crash, so the launcher does not start it and offers Prepare again.</li>
 * <li>{@link #shaders}: the pack has this APK's shader library (Pack.libraryProblem).</li>
 * <li>{@link #code} (slower: hashes the modules, so it runs off the main thread): the pack's code was rewritten by this APK's rewriter. The key
 *     prepare/pack/pack_android.py writes as &lt;module&gt;.android.key (rewrite_key: the code version, the module, the profile's patches.py and game.tsv's build rows) is
 *     computed here (RewriteKey) from the APK's profiles (assets/pack/tools.zip) and the folder's module. Another key is not an error: a pack made by an earlier commit
 *     usually runs; the card says so and Prepare again brings the code up to date (the shaders are kept).</li>
 * </ul>
 */
public final class PackCheck {
    private PackCheck() {}

    /** A module of the pack's version in a game (BuildCheck.mod) */
    static BuildCheck.Mod mod(File game, String version, String m) { return BuildCheck.mod(game, version, m); }

    /**
     * null when the pack's code can be started with the game folder, else why not: code that is being replaced now or was cut short in it (Pack.unfinishedModule),
     * or code of another game build (build). An update that is still making the new code does not block: the old code plays until the new one is complete
     */
    public static String blocking(Context c, Pack p, File game) {
        Job now = updating(c, p.dir, game, p.titleId);
        if (now != null) return Words.s("err_being_updated", "%1$s is being updated. Wait for the update to finish.", now.name());
        if (p.unfinishedModule() != null || PackZip.withoutLayout(p) != null) return PrepareText.needsPreparing(true, true, false);
        return NxPlayback.build(c, p, game).message;
    }

    /** The job with which the service replaces this pack folder's code at this moment, so it cannot start (rewriting), else null */
    public static Job updating(Context c, File packDir, File game, String titleId) {
        Job j = rewriting(c, packDir, game, titleId);
        String active = j == null || !"running".equals(j.state()) ? null : PrepareLine.active(c);
        return active != null && new File(active).getParentFile().getAbsolutePath().equals(j.dir().getAbsolutePath()) ? j : null;
    }

    /** The job whose rewrite step (running in job.json, or stopped in it) left this pack folder without whole code: the first one, or the moment the new code goes in. Else null */
    public static Job rewriting(Context c, File packDir, File game, String titleId) {
        try { if (Pack.read(packDir).unfinishedModule() == null) return null; } catch (IOException e) { /* no pack yet */ }
        Job j = jobOf(c, packDir, game, titleId);
        return j != null && "running".equals(j.stepState("rewrite")) ? j : null;
    }

    /**
     * The older shader library to play while an update builds the graphics driver's shaders of the new one (PackService.finishGpu): those of the older one are built, those
     * of the new one would be compiled as the game draws. null when the new library is the one to play: its shaders are built, their build failed, or the older one's never were
     */
    public static File olderWhileBuilding(Context c, File packDir, File game, String titleId) {
        if (Pack.libraryProblem(packDir, titleId) != null) return null;   // the new one is not in the pack yet: the host plays the older one by itself
        Job j = jobOf(c, packDir, game, titleId);
        if (j == null || !j.preparesGpu() || j.gpuComplete() || j.gpuRecheck() || "failed".equals(j.state())) return null;
        // no older one is the built one: the pack's own library was there before the update, or the update has not put its new one in yet (before the pack step it still is the old)
        if (j.oldBuilt() == null && (j.keepsShaders() || j.hadLibrary() || j.next() >= 0)) return null;
        File older = Pack.olderLibrary(packDir, titleId);
        if (older == null) return null;
        String built = j.oldBuilt();   // before that pass begins the driver's record is still the older library's
        return built != null ? built.equals(older.getParentFile().getName()) ? older : null : ComputeProgress.builtOnce(c, packDir, titleId) ? older : null;
    }

    /** The unfinished job of this pack folder (the job beside the dump, or the one the launcher shows), else null */
    private static Job jobOf(Context c, File packDir, File game, String titleId) {
        File[] cands = {Job.remembered(c), Job.fileOf(DumpCheck.workOf(game, titleId))};
        for (File f : cands) {
            if (f == null || !f.isFile()) continue;
            try {
                Job j = Job.read(f);
                if (j.pack().getAbsolutePath().equals(packDir.getAbsolutePath()) && !"done".equals(j.state())) return j;
            } catch (IOException e) {
                // not a job of this app's format: it changes nothing
            }
        }
        return null;
    }

    /** null when the pack's code is of the game build in the folder and of a build this APK supports, else why not (BuildCheck.build; the build IDs that differ are in the message) */
    static String build(Pack p, File game) { return BuildCheck.build(p, game).message; }

    /** null when the pack has this APK's shader library, else why not */
    public static String shaders(File packDir, String titleId) { return Pack.libraryProblem(packDir, titleId); }

    // ---- The rewriter's key (slow: off the main thread) ----

    private static final Map<String, Boolean> codeCache = new HashMap<>();
    private static final Object CODE_LOCK = new Object();
    private static Map<String, byte[]> tools;   // the profiles' files the rewriter reads, from the APK's tools.zip, by repository path

    /**
     * True when every module's &lt;module&gt;.android.key in the pack is the key this APK's rewriter makes from the folder's module, false when one differs,
     * null when it cannot be told (no tools in this APK, or no key file). Cached by the files' sizes and times, in memory and across launches (Verdict, stored per pack with the APK's install time; only true or false).
     */
    public static Boolean code(Context c, Pack p, File game) {
        // A matching rewrite key (even a cached one) cannot vouch for missing output files.
        if (p.unfinishedModule() == null && PackZip.withoutLayout(p) != null) return false;
        String[] mods = p.modules;
        String gv = p.gameVersion(game);   // the dump's version with the pack's build (BuildCheck.build)
        StringBuilder id = new StringBuilder(p.dir.getPath()).append('|').append(game.getPath());
        Profile profile = Pack.profileFor(p.dir, p.titleId);
        if (profile != null && profile.generated) {
            File dir = new File(profile.gamesDir, p.titleId);
            for (String name : new String[] {"game.tsv", "patches.py"}) {
                File input = new File(dir, name);
                id.append('|').append(input.length()).append(':').append(input.lastModified());
            }
        }
        for (String m : mods) {
            File k = new File(p.dir, m + ".android.key");
            id.append('|').append(k.length()).append(':').append(k.lastModified()).append(':').append(mod(game, gv, m).stamp());
            if (profile != null) for (String v : profile.variants.split(",")) {   // a variant's key (<pack>/<variant>/<module>.android.key) made since
                int eq = v.indexOf('='); if (eq <= 0) continue;
                File vk = new File(new File(p.dir, v.substring(0, eq)), m + ".android.key");
                id.append('|').append(vk.length()).append(':').append(vk.lastModified());
            }
        }
        synchronized (codeCache) {
            if (codeCache.containsKey(id.toString())) return codeCache.get(id.toString());
        }
        // The verdict of an earlier launch for the same files and the same APK: no decode at all (a normal start). Unknown (null) is never stored; a store that cannot
        // be read is no store (Forgejo #214: the check ran again at every start, and a crash in it kept the app from starting)
        String apk = apkStamp(c);
        String stamp = Verdict.stamp(id.toString(), apk);
        String slot = Verdict.stamp(p.dir.getPath() + "|" + game.getPath(), "slot").substring(0, 24);
        Boolean stored = apk == null ? null : Verdict.read(k -> Prefs.open(c, "packcheck").getString(k, null), slot, stamp);
        if (stored != null) { synchronized (codeCache) { codeCache.put(id.toString(), stored); } return stored; }
        // One check at a time: every game card checks on its own thread, and each hashes whole modules (streamed, but a ~33 MiB compressed extent and the zstd window
        // are in the heap per check). An out-of-memory is "cannot judge" (null), not a crash: a last net for a heap too small even for one streamed module, not the fix
        // (the fix is Nup.hashTo, which keeps no whole module); it is not cached or stored, so a later launch tries again
        Boolean r;
        synchronized (CODE_LOCK) {
            synchronized (codeCache) { if (codeCache.containsKey(id.toString())) return codeCache.get(id.toString()); }   // another card made it while this one waited
            try { r = codeNow(c, p, game, profile); } catch (OutOfMemoryError e) { android.util.Log.w("nxnative", p.titleId + ": the code check ran out of memory; its result is left unknown"); return null; }
        }
        if (apk != null) Verdict.keep((k, v) -> Prefs.open(c, "packcheck").edit().putString(k, v).commit(), slot, stamp, r);
        synchronized (codeCache) { codeCache.put(id.toString(), r); }
        return r;
    }

    /** What changes with the APK (its rewriter and tools): its version and install/update time */
    private static String apkStamp(Context c) {
        try {
            android.content.pm.PackageInfo i = c.getPackageManager().getPackageInfo(c.getPackageName(), 0);
            return i.versionName + ":" + i.lastUpdateTime;
        } catch (Exception e) { return null; }   // unknown APK: nothing is read from or kept in the store
    }

    private static Boolean codeNow(Context c, Pack p, File game, Profile profile) {
        Map<String, byte[]> t = tools(c);
        if (t == null) return null;
        String gd = "titles/" + p.titleId + "/";
        if (profile != null && profile.generated) {
            try { t = RewriteKey.withProfile(t, gd, new File(profile.gamesDir, p.titleId)); }   // its folder's game.tsv and patches.py, not the APK's of that title
            catch (IOException e) { return false; }
        }
        if (!t.containsKey(gd + "game.tsv")) return null;   // the APK carries the profiles of its own games only: another game's pack is not this APK's to judge
        for (String m : p.modules) {
            File kf = new File(p.dir, m + ".android.key");
            BuildCheck.Mod nso = mod(game, p.gameVersion(game), m);
            if (!kf.isFile()) { android.util.Log.w("nxnative", p.titleId + ": the pack has no " + kf.getName() + ": its rewrite did not finish (or the pack is from before keys); ⋯ › Prepare again remakes it"); return null; }
            if (!nso.exists()) return null;
            try {
                String have = new String(Files.readAllBytes(kf.toPath()), StandardCharsets.UTF_8).trim();
                String key = RewriteKey.key(t, BuildConfig.NX_CODE_VERSION, gd, m, nso::hash);
                if (!key.equals(have)) return false;
                // The profile's variants of this module (game.tsv variant rows: a native 4:3 mod), rewritten into <pack>/<variant>/ and keyed "<module key> variant=<name>"
                // (pack_android.py rewrite_variants): a pack from before the variant, or with a stale one, is out of date too (Prepare again adds it)
                if (profile != null) for (String v : profile.variants.split(",")) {
                    int eq = v.indexOf('='); if (eq <= 0) continue;
                    String name = v.substring(0, eq);
                    if (!variantModules(t.get(gd + "game.tsv"), name).contains(m)) continue;
                    File vk = new File(new File(p.dir, name), m + ".android.key");
                    if (!vk.isFile()) return false;
                    String vh = new String(Files.readAllBytes(vk.toPath()), StandardCharsets.UTF_8).trim();
                    if (!vh.equals(key + " variant=" + name)) return false;
                }
            } catch (IOException e) {
                return null;
            }
        }
        return true;
    }

    /** The modules game.tsv's variant row of that name rewrites (pack_android.py variants: its second cell, main when empty) */
    static List<String> variantModules(byte[] gameTsv, String name) {
        List<String> out = new java.util.ArrayList<>();
        if (gameTsv == null) return out;
        for (String row : new String(gameTsv, StandardCharsets.UTF_8).split("\n")) {
            String[] c = row.split("\t", -1);
            if (c.length > 1 && c[0].trim().equals("variant") && c[1].trim().equals(name)) {
                String mods = c.length > 2 && !c[2].trim().isEmpty() ? c[2].trim() : "main";
                for (String m : mods.replace(',', ' ').split(" +")) if (!m.isEmpty()) out.add(m);
            }
        }
        return out;
    }

    /** titles/&lt;id&gt;/{patches.py,game.tsv} from assets/pack/tools.zip; null without it (-PnxPackEngine=fake) */
    private static synchronized Map<String, byte[]> tools(Context c) {
        if (tools != null) return tools;
        Map<String, byte[]> out = new HashMap<>();
        try (InputStream in = c.getAssets().open("pack/tools.zip"); ZipInputStream z = new ZipInputStream(in)) {
            ZipEntry e;
            while ((e = z.getNextEntry()) != null) {
                String n = e.getName();
                boolean want = n.startsWith("titles/") && (n.endsWith("/patches.py") || n.endsWith("/game.tsv"));
                if (want && !e.isDirectory()) out.put(n, Streams.readAll(z));
            }
        } catch (IOException e) {
            return null;
        }
        tools = out;
        return tools;
    }
}
