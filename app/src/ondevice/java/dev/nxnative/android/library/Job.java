package dev.nxnative.android.library;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.settings.Profile;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.CopyPlan;
import dev.nxnative.android.settings.Prefs;

import android.content.Context;
import android.os.SystemClock;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.Locale;

/**
 * One on-device job (ONDEVICE.md "The job model"): <work>/ondevice/job.json, the manifest the service writes as it goes and the launcher reads when the service is
 * not running. Every write goes to job.json.tmp, is synced, and is renamed over job.json (FUSE has no RENAME_EXCHANGE; a plain rename of a file is atomic), so a
 * reader or a killed process sees the old or the new file, never half of one.
 *
 * <pre>
 * { "format": 1, "title_id", "name", "version", "dump", "work", "pack": the pack folder the job writes,
 *   "apk": { "engine", "dmsh_vk_chain", "version_code" }: what the outputs depend on (a change restarts the translation, unless the pack's library was kept for the new Vulkan chain: settleKeptChain, "kept_from"),
 *   "state": "pending" | "running" | "paused" | "done" | "failed", "reason": why paused (user, battery, play, charger, timeout) or "", "error": why failed,
 *   "step": the current step, "steps": { "&lt;step&gt;": { "state": "pending" | "running" | "done", "done", "total", "stage" } }, "code_only": true for a job with no shader translation (create / adopt codeOnly), "redo_code": an adopted job that rewrites the code (adopt; redoesCode), "updated": ms,
 *   "program": n &gt; 0 for a job of program n of the dump instead of the game (a Switch 2 Edition's program 1 without a profile: DumpCheck, pack_android.py --program; absent for the game) }
 * </pre>
 * A "running" job whose service is gone (the process was killed, the phone rebooted) is resumed by the service (START_STICKY) or the launcher's Resume.
 */
public final class Job {
    static final int FORMAT = 2;   // 2: the shaders step writes the library too (vk_android_build.py's result cache); 1 had a library step of its own
    public static final String[] STEPS = {"identify", "rewrite", "split", "shaders", "pack"};
    public static String stepText(int i) {
        String[] t = {Tx.s(R.string.prepare_step_checking_the_dump), Tx.s(R.string.prepare_step_rewriting_the_game_s_code),
                      Tx.s(R.string.prepare_step_finding_the_shaders), Tx.s(R.string.prepare_step_translating_shaders),
                      Tx.s(R.string.prepare_step_finishing_the_pack)};   // read at each use: the language can change while the process lives
        return t[i];
    }
    /** Each step's share of the progress bar, roughly its time on the phone (ONDEVICE.md "Time and power"); the shaders' share is counted by shader */
    private static final int[] WEIGHT = {1, 5, 12, 78, 4};
    public static final int REWRITE = 1, SHADERS = 3, PACK = 4;
    private static final double ARCHIVE_SHARE = 0.9;
    /** The steps whose outputs depend on the APK's shader chain: a job made by another APK starts them over */
    static final int FIRST_CHAIN_STEP = SHADERS;
    /**
     * Which steps use each step's checked outputs (Outputs.redo): the pack step takes the rewrite's code from the pack folder (--keep-code) and the shaders step's
     * library (--shader-cache). The split's outputs are the shaders step's own check (PackService.step); identify writes nothing.
     */
    private static final int[][] USES = {null, {PACK}, null, {PACK}, null};

    public final File file;
    private JSONObject o;
    private PrepareProgress.Rate rate = new PrepareProgress.Rate();

    private Job(File file, JSONObject o) {
        this.file = file;
        this.o = o;
    }

    public static File fileOf(File work) { return new File(new File(work, "ondevice"), "job.json"); }

    /**
     * A new job for a checked dump; not written yet. pack: where its pack goes, the app's packs/&lt;title ID&gt; (AppStorage.pack); the working files stay in the
     * dump's work folder (&lt;dump&gt;/../&lt;id&gt;-work/ondevice)
     */
    public static Job create(DumpCheck.Result r, File appPack) throws JSONException { return create(r, appPack, false); }

    /**
     * codeOnly: a Prepare with no shader translation (the default for a game the shader layer covers, ShaderLibs.layerCovers): identify, rewrite and pack, with the shader
     * steps (split, shaders) recorded done as not wanted and the pack made without a library (pack_android.py --optional-shaders). The job ends "done" and the game plays,
     * building its shaders while it runs; the translation of the whole set is a later job the player starts (adopt with shaders). Job.json "code_only"
     */
    public static Job create(DumpCheck.Result r, File appPack, boolean codeOnly) throws JSONException {
        JSONObject o = new JSONObject().put("format", FORMAT).put("title_id", r.titleId).put("name", Profile.of(r.titleId) != null ? Profile.of(r.titleId).name : r.titleId).put("version", r.version)
                .put("dump", r.dump.getPath()).put("work", r.work.getPath()).put("apk", apk()).put("state", "pending").put("reason", "").put("error", "")
                .put("step", STEPS[0]).put("created", System.currentTimeMillis()).put("try_anyway", r.untested);
        String main = r.buildIds.get("main");
        if (main != null && main.matches("[0-9a-fA-F]{16,64}")) o.put("main_build", main.substring(0, 16));
        o.put("dlc_count", r.dlc);
        if (r.buildKey != null) o.put("generated_build", r.buildKey);
        if (r.program > 0) o.put("program", r.program);   // kept in job.json: a resumed job checks and packs the same program
        // the fake engine never writes over a real pack: its pack is a placeholder in ondevice/
        File pack = "fake".equals(BuildConfig.NX_PACK_ENGINE) ? new File(r.work, "ondevice/fake-pack") : appPack;
        o.put("pack", pack.getPath());
        o.put("own_pack", isNew(pack));
        JSONObject steps = new JSONObject();
        for (String s : STEPS) steps.put(s, new JSONObject().put("state", "pending").put("done", 0).put("total", 0).put("stage", ""));
        o.put("steps", steps);
        Job j = new Job(fileOf(r.work), o);
        if (codeOnly && DumpLayout.Split.from(r.dump) == null) j.codeOnly(true);
        return j;
    }

    /** A shader update can reuse the code without a current library. A lost pack needs all steps. */
    public synchronized Job forTurn(boolean checkLibrary) {
        try {
            if (pack().canRead() && (checkLibrary ? !lostPack() : Pack.read(pack()).unfinishedModule() == null)) return this;
        } catch (IOException | SecurityException e) { /* unreadable */ }
        return restartPreparation();
    }

    private Job restartPreparation() {
        DumpCheck.Result r = new DumpCheck.Result();
        r.dump = dump(); r.work = work(); r.titleId = titleId(); r.version = version();
        r.buildKey = buildKey(); r.program = program(); r.untested = tryAnyway();
        try {
            Job fresh = create(r, pack());
            // A restart has no new dump inspection. Keep its original identity, including unknown fields on older jobs.
            fresh.o.put("main_build", o.opt("main_build")).put("dlc_count", o.opt("dlc_count"));
            fresh.o.put("created", created()).put("own_pack", ownsPack()).put("automatic", automatic());
            return fresh;
        } catch (JSONException e) { throw new IllegalStateException(e); }
    }

    /**
     * A job for a pack that is already there (PackCheck): ready (every step done, its pack that folder), or with what does not fit redone in that folder: the code
     * (rewrite and pack; the shader library in the pack is kept), the shaders (split, shaders, pack; the code is kept), or both. pairs: the list of shader pairs is of an
     * older rule (Ondevice.pairsOld): split and pack, the library is kept. The simulated engine never writes
     * into a real pack: its rebuild goes to ondevice/fake-pack.
     */
    public static Job adopt(DumpCheck.Result r, File packDir, boolean code, boolean shaders, boolean pairs) throws JSONException {
        Job j = create(r, packDir);
        boolean fake = "fake".equals(BuildConfig.NX_PACK_ENGINE);
        // split volumes: a code update keeps the pack's current library, as for any game (pack_android.py checks that it was made from these volumes); a pack without one needs both
        if ((shaders || code && Pack.libraryProblem(packDir, r.titleId) != null) && DumpLayout.Split.from(r.dump) != null) code = shaders = true;
        pairs &= !shaders;
        boolean ready = !code && !shaders && !pairs;
        if (ready || !fake) j.o.put("pack", packDir.getPath());
        for (String s : STEPS) {
            boolean shaderStep = s.equals("split") || s.equals("shaders");
            if (ready || s.equals("identify") || !code && s.equals("rewrite") || !shaders && shaderStep && !(pairs && s.equals("split"))) j.stepState(s, "done");
        }
        // the code only: the pack step takes the library already in the pack (pack_android.py --shader-cache <pack>/shaders: current there, so it stays as it is)
        if (!shaders && !ready && !fake) j.o.put("shader_cache", new File(packDir, "shaders").getPath());
        // the code only, and the pack has no library of this APK's version: nothing to take (the pack step packs without, --optional-shaders), the shader steps are not wanted
        if (!shaders && !ready && Pack.libraryOf(packDir) == null) j.codeOnly(true);
        if (ready) j.o.put("state", "done");
        j.o.put("adopted", packDir.getPath());
        j.o.put("redo_code", code);
        if (pairs) j.o.put("redo_pairs", true);
        return j;
    }

    /**
     * Two installed apps share the job.json beside a game file in Download. One whose pack lies in the other app's storage is not this app's job: it is read as a damaged one is
     * (a new job for this app's own pack replaces it) and never written, so that no update changes another app's files
     */
    private static void notAnotherApps(File f, JSONObject o) throws IOException {
        for (String path : new String[] {f.getPath(), o.optString("pack"), o.optString("shader_cache"), o.optString("adopted")}) {
            String app = path.isEmpty() ? null : CopyPlan.otherApp(path, BuildConfig.APPLICATION_ID);
            if (app != null) throw new IOException(path + " is in the folder of another app (" + app + "), which this app does not change. "
                    + (path.equals(f.getPath()) ? "Copy the game file to a folder of yours, such as Download, and add it from there." : "Prepare the game again to make this app's own copy."));
        }
    }

    public static boolean unfinished(File f) {
        try { return f.isFile() && !"done".equals(read(f).state()); } catch (IOException e) { return false; }
    }

    public static Job read(File f) throws IOException {
        return parse(f, new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8));
    }

    private static Job parse(File f, String text) throws IOException {
        try {
            JSONObject o = new JSONObject(text);
            notAnotherApps(f, o);
            if (!o.has("format")) throw new java.io.StreamCorruptedException(f + ": missing job format");
            if (o.optInt("format") != FORMAT) throw new IOException(f + ": job format " + o.optInt("format") + ", this app writes " + FORMAT);
            return new Job(f, o);
        } catch (JSONException | java.nio.file.InvalidPathException e) {
            throw new java.io.StreamCorruptedException(f + ": " + e.getMessage());
        }
    }

    private boolean locatedAt(File f) {
        return fileOf(work()).equals(f) && dump().isAbsolute() && pack().isAbsolute() && !titleId().isEmpty()
                && o.has("version") && created() > 0 && !state().isEmpty() && o.optJSONObject("apk") != null && o.optJSONObject("steps") != null;
    }

    /** A current checkpoint wins, including completion before the service cleared the queue.
     * Never take another request in the same work folder for this one. */
    public static Job queued(File file, String request) throws IOException {
        if (request == null) return read(file);
        Job original = parse(file, request);
        if (!original.locatedAt(file)) throw new IOException(file + ": invalid queued preparation");
        Job saved;
        try {
            saved = read(file);
            if (!saved.locatedAt(file)) throw new java.io.StreamCorruptedException(file + ": misplaced job");
        } catch (java.nio.file.NoSuchFileException | java.io.StreamCorruptedException e) {
            // A missing checkpoint leaves no evidence that a different version of the pack can be reused.
            if (!original.adopted().isEmpty() || original.next() < 0) {
                Pack p;
                try { p = Pack.read(original.pack()); }
                catch (IOException missing) { return original.restartPreparation(); }
                if (!original.titleId().equals(p.titleId)) throw new IOException(file + ": another game now uses this pack");
                if (p.unfinishedModule() != null || original.program() != p.program
                        || p.program == 0 && !p.version.equals(String.valueOf(original.version()))
                        || original.buildKey() != null && !original.buildKey().equals(p.generatedKey())) return original.restartPreparation();
            }
            // Recheck the source before using an adopted pack, even for a short code update.
            if (original.next() >= 0) original.stepState("identify", "pending");
            return original;
        }
        if (!saved.sameRequest(original)) throw new IOException(file + ": a different preparation now uses this folder");
        return saved;
    }

    public boolean sameRequest(Job original) {
        return file.equals(original.file) && created() == original.created() && titleId().equals(original.titleId())
                && dump().equals(original.dump()) && pack().equals(original.pack()) && version() == original.version()
                && program() == original.program() && java.util.Objects.equals(buildKey(), original.buildKey());
    }

    /** A job as the service sends it (the same JSON) */
    public static Job of(File f, String json) {
        try {
            return new Job(f, new JSONObject(json));
        } catch (JSONException e) {
            return null;
        }
    }

    /** What this APK's outputs depend on (ONDEVICE.md "Versions") */
    static JSONObject apk() {
        try {
            return new JSONObject().put("engine", BuildConfig.NX_PACK_ENGINE).put("dmsh_vk_chain", BuildConfig.NX_DMSH_VK_CHAIN)
                    .put("version_code", BuildConfig.VERSION_CODE);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    /** Whether another engine made the job (an old build's simulated one): its files are placeholders, and nothing of it can be continued */
    private boolean otherEngine() {
        JSONObject a = o.optJSONObject("apk");
        return a != null && !a.optString("engine").isEmpty() && !apk().optString("engine").equals(a.optString("engine"));
    }

    /** Whether the job's translated shaders came from another chain (or engine) than this APK's: then they are translated again */
    public synchronized boolean apkChanged() {
        if (codeOnly()) return otherEngine() && next() >= 0;   // no translated shaders in it, and a finished one's code is judged by its pack
        JSONObject a = o.optJSONObject("apk"), b = apk();
        if (a == null) return true;
        return !b.optString("engine").equals(a.optString("engine")) || !b.optString("dmsh_vk_chain").equals(a.optString("dmsh_vk_chain"));
    }

    /**
     * Whether the pack's library settles the job's shader step although apkChanged says otherwise: the job finished every step (its pack is published), the APK's versions
     * differ from the job's only in dmsh_vk_chain, and the library the host plays from the pack is this version's and was kept for it (a sampled keep: ShaderLibs.keptFor). The game plays that library and the layer verifies what is played (platform/android/SHADERS.md "Sampled keep"), so translating the whole set again
     * would only rebuild what the keep took over. A library that was not kept, or none, does not settle it: that job still translates
     */
    synchronized boolean keptLibrarySettles() {
        if (codeOnly() || next() >= 0) return false;
        JSONObject a = o.optJSONObject("apk"), b = apk();
        if (a == null || b.optString("dmsh_vk_chain").equals(a.optString("dmsh_vk_chain"))) return false;
        return b.optString("engine").equals(a.optString("engine")) && ShaderLibs.keptFor(pack(), titleId(), BuildConfig.NX_DMSH_VK_CHAIN);
    }

    /**
     * Records this APK in the job when the pack's kept library settles its shader step (keptLibrarySettles), so apkChanged no longer asks for a translation; "kept_from" keeps
     * the Vulkan chain it was made with. The caller saves the job. → that older chain, null when nothing changed
     */
    public synchronized String settleKeptChain() {
        if (!keptLibrarySettles()) return null;
        String old = o.optJSONObject("apk").optString("dmsh_vk_chain");
        try {
            o.put("apk", apk()).put("kept_from", old);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
        return old;
    }

    /**
     * Whether a job sent back to its shader step by a chain move (resetChainSteps: a run of a finished job whose Vulkan chain was older, before settleKeptChain existed, or one
     * that stopped in its steps under the older APK) is to end with what its pack already holds: the pack plays a library kept for this chain. job.json does not keep the apk
     * it had before the reset, so the narrowest signs that are safe stand in for it: the job records this APK (apkChanged false) and is not code-only, its next step is the
     * split, the shaders or the pack (identify and rewrite done), its pack's library of this version passes ShaderLibs.keptFor, the job was created before that library was
     * kept, and its pack is complete as Play judges it (publishedPack). A keep cannot settle a generated scan, a code update or a new pair list. For a full Prepare,
     * pack.tsv must also have been published after the job started. An older playable pack can still be there while the new one is being made.
     */
    public boolean keptLibraryEndsReset() {
        synchronized (this) {
            int n = next();
            if (codeOnly() || apkChanged() || n < SHADERS - 1) return false;
            if (buildKey() != null || o.optBoolean("redo_code") || redoesPairs()) return false;
        }
        File keep = new File(pack(), "shaders/v-" + BuildConfig.NX_DMSH_VK_CHAIN + "/" + ShaderLibs.KEEP_FILE);
        if (!keep.isFile() || keep.lastModified() <= created()) return false;
        // redoesCode() also covers a full Prepare. Its rewrite leaves pack.tsv untouched until the pack step.
        if (redoesCode() && new File(pack(), "pack.tsv").lastModified() <= created()) return false;
        return ShaderLibs.keptFor(pack(), titleId(), BuildConfig.NX_DMSH_VK_CHAIN) && publishedPack();
    }

    /** Records the remaining steps done (keptLibraryEndsReset: the pack already holds their result); the shader results of the reset run stay until the job ends done */
    public synchronized void endWithKeptLibrary() {
        for (int i = Math.max(next(), 0); i < STEPS.length; i++) stepState(STEPS[i], "done");
    }

    /** Starts the chain's steps over with this APK's versions; the caller deletes their outputs */
    public synchronized void resetChainSteps() throws JSONException {
        o.remove("gpu_complete");
        o.remove("gpu_recheck");
        o.remove("old_built");
        boolean code = otherEngine();
        if (codeOnly()) {   // no shader step to start over: nothing of the job depends on the chain
            if (code) for (String s : new String[] {"rewrite", "pack"}) stepState(s, "pending");
            o.put("apk", apk());
            return;
        }
        resetProgress();
        // Generated maps depend on the scanner shipped with the app. An older completed split may omit
        // entire mounts. Keep a curated split when its outputs are still present.
        int from = code ? REWRITE : buildKey() == null && Outputs.complete(new File(dir(), "split")) ? FIRST_CHAIN_STEP : FIRST_CHAIN_STEP - 1;
        for (int i = 0; i < from; i++) if ("done".equals(stepState(STEPS[i]))) step(STEPS[i]).remove("started");   // kept, as in adopt
        for (int i = from; i < STEPS.length; i++) o.getJSONObject("steps").put(STEPS[i], new JSONObject().put("state", "pending").put("done", 0).put("total", 0).put("stage", ""));
        o.remove("shader_cache");
        o.remove("took_library");
        o.put("translate", true);
        o.put("apk", apk());
        if ("done".equals(state())) o.put("state", "paused").put("reason", "apk");
    }

    public synchronized void save() throws IOException {
        notAnotherApps(file, o);
        try {
            o.put("updated", System.currentTimeMillis());
        } catch (JSONException e) {
            throw new IOException(e);
        }
        File dir = file.getParentFile();
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot make " + dir);
        File tmp = new File(dir, file.getName() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(o.toString(1).getBytes(StandardCharsets.UTF_8));
            out.getFD().sync();
        } catch (JSONException e) {
            throw new IOException(e);
        }
        Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
    }

    public synchronized String json() { return o.toString(); }

    public synchronized String state() { return o.optString("state"); }
    public synchronized String reason() { return o.optString("reason"); }
    synchronized String error() { return o.optString("error"); }
    public synchronized String name() { return o.optString("name"); }
    public synchronized String titleId() { return o.optString("title_id"); }
    public synchronized long version() { return o.optLong("version"); }
    public synchronized long updated() { return o.optLong("updated"); }
    public synchronized long created() { return o.optLong("created"); }
    public synchronized File dump() { return new File(o.optString("dump")); }
    public synchronized File work() { return new File(o.optString("work")); }
    public synchronized File pack() { return new File(o.optString("pack")); }
    /** The dump's program the job prepares: 0 the game, n &gt; 0 program n (create; DumpCheck.Result.program) */
    public synchronized int program() { return o.optInt("program"); }

    /** pack_android.py's arguments with --program n for a job of program n &gt; 0 (it then packs that program's own version, whatever --version says); as they are for the game's */
    public String[] programArgs(String[] argv) {
        int n = program();
        if (n == 0) return argv;
        String[] out = java.util.Arrays.copyOf(argv, argv.length + 2);
        out[argv.length] = "--program";
        out[argv.length + 1] = String.valueOf(n);
        return out;
    }
    // Only the private variant build supplies extra arguments. Ordinary job manifests can never redirect a rewrite.
    public String[] modArgs = {};
    public String[] modArgs() { return modArgs; }

    public void reuseShaders(File normalPack) throws JSONException {
        o.put("shader_cache", new File(normalPack, "shaders").getPath());
    }

    public String[] rewriteArgs() {
        String[] args = modArgs();
        String[] base = programArgs(new String[] {dump().getPath(), "--version", String.valueOf(version()), "--out", pack().getPath(),
                args.length == 0 ? "--code-only" : "--optional-shaders", "-j", "1", "--in-process"});
        if (args.length == 0) return base;
        // Finish the variant in the same invocation, with a read-only shader cache.
        java.util.List<String> all = new java.util.ArrayList<>(java.util.Arrays.asList(base));
        all.add("--shader-cache");
        all.add(shaderCache().getPath());
        java.util.Collections.addAll(all, args);
        return all.toArray(new String[0]);
    }

    /** A job with no shader translation (create / adopt codeOnly): its split and shaders steps are done as not wanted, and its pack step packs without a library when none is current */
    public synchronized boolean codeOnly() { return o.optBoolean("code_only"); }

    /** The search was repeated for the list of shader pairs alone (adopt's pairs), with the pack's library kept */
    public synchronized boolean redoesPairs() { return o.optBoolean("redo_pairs"); }

    /** The repeated search found other shader tables than the pack's library was made from (a changed dump, a changed search): the shaders are made after all */
    public synchronized void pairsNeedShaders() {
        o.remove("redo_pairs");
        o.remove("shader_cache");
        stepState("shaders", "pending");
    }

    /** Whether the job makes the game's code: a whole Prepare, or an adopted pack's code update (adopt's redo_code; an adopted job from before that field: no) */
    public synchronized boolean redoesCode() { return o.optBoolean("redo_code", !o.has("adopted")); }

    public synchronized void retryRewrite(boolean staleSurvey) {
        try { o.put("redo_code", true); }
        catch (JSONException e) { throw new IllegalStateException(e); }
        stepState("rewrite", "pending");
        if (staleSurvey) {
            stepState("split", "pending");
            stepState("shaders", "pending");
            o.remove("shader_cache");   // pack the library built from the new survey
            try { o.put("translate", true); }   // (keepLibrary: the pack step has refused the pack's own)
            catch (JSONException e) { throw new IllegalStateException(e); }
        }
        stepState("pack", "pending");
    }

    public synchronized void codeOnly(boolean on) {
        try {
            o.put("code_only", on);
            if (on) for (String s : STEPS) if (s.equals("split") || s.equals("shaders")) stepState(s, "done");
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    /**
     * A code update without shaders of a game whose shader search never finished under this build's profile, or whose library does not fit the new code: the game could not be
     * played with it, so the job makes the whole preparation instead of stopping at each start
     */
    public synchronized void needsSearch() {
        o.remove("code_only");
        o.remove("shader_cache");
        stepState("split", "pending");
        stepState("shaders", "pending");
    }

    /** The folder of shader libraries (v-<V>/) the pack step copies from: the job's own build (ondevice/lib), or the pack's shaders/ when only the code is redone */
    public synchronized File shaderCache() { String s = o.optString("shader_cache", ""); return s.isEmpty() ? new File(dir(), "lib") : new File(s); }

    /** A folder the job may call its own (and so offer to delete): one that does not exist yet, or is empty, when the job is made */
    static boolean isNew(File dir) {
        String[] l = dir.list();
        return !dir.exists() || l != null && l.length == 0;
    }

    /** Whether the job made its pack folder (own_pack): a folder that was there before is the user's and is never deleted by the app */
    public synchronized boolean ownsPack() { return o.optBoolean("own_pack", false) && adopted().isEmpty(); }

    /** Another pack folder for a new job (Ondevice's ondevice_pack: agents' test runs, never the app's packs/&lt;id&gt; or a pack beside the dump) */
    public synchronized void pack(File dir) {
        try {
            o.put("own_pack", isNew(dir));
            o.put("pack", dir.getPath());
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }
    public File dir() { return file.getParentFile(); }
    /** The pack folder this job took over as it was (Job.adopt), "" when the job makes its own */
    public synchronized String adopted() { return o.optString("adopted", ""); }

    public synchronized void state(String state, String reason, String error) {
        try {
            if ("done".equals(state)) resetProgress();   // a later driver pass can reuse this job
            else if (!"running".equals(state)) clearGpuStarts();
            if (!state.equals(state()) || reason != null && !reason.equals(reason())) JobHistory.add(o, "job " + state + (reason == null ? "" : " " + reason));
            o.put("state", state).put("reason", reason == null ? "" : reason).put("error", error == null ? "" : error);
            for (String old : new String[]{"reason_detail", "go_on", "error_detail", "fix", "fail_apk"}) o.remove(old);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    /** Failed, with the card's short text, the technical part for Details and what the card offers (PrepareText.Failure) */
    public synchronized void fail(PrepareText.Failure f) {
        state("failed", null, f.text);
        try {
            o.put("error_detail", f.detail).put("fix", f.fix);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    /**
     * The install of this app a FIX_UPDATE failure happened under (PackService: the package's lastUpdateTime). The card offers no Retry while the same install is
     * there; after another (a fixed build may keep every chain version apkChanged compares) it offers Retry again
     */
    public synchronized void failApk(long installed) {
        try {
            o.put("fail_apk", installed);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    /** Whether this job failed because this very app build is broken (PrepareText.FIX_UPDATE) and the app has not been installed again since */
    public synchronized boolean brokenApk(long installed) { return "failed".equals(state()) && PrepareText.FIX_UPDATE.equals(fix()) && o.optLong("fail_apk", -1) == installed; }

    /** The app's install time (lastUpdateTime: a new one at every install, even of the same version), -1 when it cannot be read */
    public static long installed(android.content.Context c) {
        try {
            return c.getPackageManager().getPackageInfo(c.getPackageName(), 0).lastUpdateTime;
        } catch (Exception e) {
            return -1;
        }
    }

    /** What a failed job's card offers (PrepareText.FIX_*): an older job, which had no "fix", gets Retry */
    public synchronized String fix() { return o.optString("fix", PrepareText.FIX_RETRY); }

    /** Checkpoint the log boundary before preflight or binding. Neither is guaranteed to start a tool. */
    public synchronized void beginLogs(String stage) {
        File logs = new File(dir(), "logs");
        File tool = new File(logs, LogWindow.tool(stage) + ".log");
        String compiler = LogWindow.compiler(stage);
        long modified = compiler == null ? 0 : new File(logs, compiler + ".log").lastModified();
        try {
            boolean gpu = "gpu".equals(stage);
            JSONObject checkpoint = gpu ? o : step0(stage);
            if (gpu) o.remove("gpu_error");
            checkpoint.put("log_offset", tool.length()).put("previous_compiler", modified);
        } catch (JSONException e) { throw new IllegalStateException(e); }
    }

    public synchronized LogWindow logWindow() {
        JSONObject jobStep = step(STEPS[current()]);
        long at = jobStep.optLong("attempt_at", created());
        boolean gpu = gpuPhase();
        JSONObject checkpoint = gpu ? o : jobStep;
        return new LogWindow(gpu ? o.optLong("gpu_attempt_at", at) : at,
                checkpoint.optLong("log_offset"), checkpoint.optLong("previous_compiler"));
    }

    /** Allowlisted checkpoint fields only. A report must never include the job file or its paths. */
    public synchronized String diagnostics() {
        String main = o.optString("main_build");
        StringBuilder out = new StringBuilder("version=" + version() + " program=" + program()
                + " main=" + (main.matches("[0-9a-fA-F]{16}") ? main : "unknown") + " generated=" + (buildKey() != null)
                + (o.has("dlc_count") ? " dlc=" + o.optInt("dlc_count") : "")
                + " codeOnly=" + codeOnly() + " tryAnyway=" + tryAnyway() + " automatic=" + automatic()
                + " progress=" + percent() + "% gpuStarts=" + gpuStarts() + " apkChanged=" + apkChanged());
        progressDiagnostics(out, System.currentTimeMillis());
        JSONObject apk = o.optJSONObject("apk");
        if (apk != null) out.append("\njob code=").append(apk.optInt("version_code"))
                .append(" engine=").append(apk.optString("engine")).append(" vk=").append(apk.optString("dmsh_vk_chain"));
        for (int i = 0; i < STEPS.length; i++) {
            String s = STEPS[i];
            out.append('\n').append(s).append(' ').append(stepState(s)).append(' ').append(stepDone(i))
                    .append('/').append(stepTotal(i)).append(" unfinishedStarts=").append(starts(s));
            if (i == current() && !gpuPhase()) {
                String stage = step(s).optString("stage");
                if (!stage.isEmpty()) out.append(" stage=").append(stage);
                if (crash(s) != null) out.append(" crash=").append(crash(s));
            }
        }
        out.append(JobHistory.lines(o));
        if (!reason().isEmpty()) out.append("\nreason=").append(reason()).append(' ').append(reasonDetail());
        if ("failed".equals(state())) out.append("\nfix=").append(fix()).append("\n").append(error()).append('\n').append(failureDetail());
        return out.toString();
    }

    private String failureDetail() {
        return "failed".equals(state()) ? PrepareText.failedDetail(error(), o.optString("error_detail"), o.has("fix")) : "";
    }

    /** Details of a failed job: the technical part of why (an older job's whole message), and the game, version and folders */
    public synchronized String errorDetail() {
        String d = failureDetail();
        return (d.isEmpty() ? "" : d + "\n\n") + "Game: " + name() + " (" + titleId() + "), " + Profile.versionName(version()) + (tryAnyway() ? ", Try anyway" : "")
                + "\nDump: " + dump() + "\nPack: " + pack() + "\nWorking files: " + dir() + "\nLogs: " + new File(dir(), "logs");
    }

    /**
     * Try anyway (the player's choice, after a warning): a dump of a build the profile does not list is prepared from its newest version, the split's shaders need
     * not be the profile's list byte for byte (vk_android_build.py still finds each shader by its key), and the library may lack shaders that did not translate
     */
    public synchronized boolean tryAnyway() { return o.optBoolean("try_anyway", false); }

    public synchronized void tryAnyway(boolean on) {
        try {
            o.put("try_anyway", on);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    /** Try anyway: {shaders the dump's game version lacks, shaders to build} from the shaders step (PrepareText.missingShaders), {0, 0} when none */
    public synchronized long[] shadersMissing() {
        JSONArray a = o.optJSONArray("shaders_missing");
        return a == null ? new long[] {0, 0} : new long[] {a.optLong(0), a.optLong(1)};
    }

    public synchronized void shadersMissing(long n, long of) {
        try {
            o.put("shaders_missing", new JSONArray().put(n).put(of));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    /** What the service read when it paused by itself (PackPolicy.readings); cleared by the next state */
    public synchronized void reasonDetail(String readings) {
        try {
            o.put("reason_detail", readings);
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    public synchronized String reasonDetail() { return o.optString("reason_detail"); }

    private JSONObject step(String s) {
        JSONObject steps = o.optJSONObject("steps");
        JSONObject j = steps == null ? null : steps.optJSONObject(s);
        return j != null ? j : new JSONObject();
    }

    public synchronized String stepState(String s) { return step(s).optString("state", "pending"); }

    public synchronized void stepState(String s, String state) {
        try {
            if (!state.equals(stepState(s))) JobHistory.add(o, s + " " + stepState(s) + " to " + state);
            JSONObject j = step0(s).put("state", state);
            if ("done".equals(state)) j.remove("low_memory");
            if ("pack".equals(s) && !"done".equals(state)) o.remove("gpu_complete");
            if (state.equals("running")) {   // a step that starts again: what an earlier run of it last said is not what this one does
                o.put("step", s);
                j.remove("note"); j.remove("note_at"); j.put("seen", System.currentTimeMillis());
                j.put("attempt_at", j.getLong("seen"));
                j.remove("progress_at"); j.remove("progress_detail"); j.remove("rewrite_phase");
                j.put("started", SystemClock.elapsedRealtime()).put("stage", "").put("done", 0)
                        .put("total", s.equals("identify") ? 1 : 0).put("eta", -1);
                rate = new PrepareProgress.Rate();
            }
        } catch (JSONException e) { throw new IllegalStateException(e); }
    }

    /**
     * One more start of step s (its "starts" in job.json, saved with the step's running state): a start the process did not live through to the step's end
     * (Android ended it, most likely for memory: the rewrite peaks at 2.7 GB) stays counted, so a sticky restart cannot loop on it. → the starts so far
     */
    public synchronized int start(String s) {
        try {
            JSONObject j = step0(s);
            int n = j.optInt("starts", 0) + 1;
            j.put("starts", n);
            return n;
        } catch (JSONException e) { throw new IllegalStateException(e); }
    }

    public synchronized int starts(String s) { return step(s).optInt("starts", 0); }
    /** Unlike the attempt count, a memory limit survives progress and Retry until this step completes. */
    public synchronized boolean memoryLimited(String s) { return step(s).optInt("low_memory") != 0; }
    public synchronized void lowMemory(String s) { try { step0(s).put("low_memory", 1); } catch (JSONException e) { throw new IllegalStateException(e); } }

    /** The last crash inside the step, "" for an Android stop, null without a matching exit record (reportPackExit). */
    public synchronized String crash(String s) { return step(s).optString("crash", null); }
    public synchronized void crash(String s, String how) { try { step0(s).put("crash", how); } catch (JSONException e) { throw new IllegalStateException(e); } }

    /** The step ended in this process (done, failed, paused): its unfinished starts are forgotten. All steps' when the user starts the job again (Retry, Resume) */
    public synchronized void ended(String s) { try { step0(s).put("starts", 0).remove("crash"); } catch (JSONException e) { throw new IllegalStateException(e); } }

    public synchronized void endedAll() { for (String s : STEPS) ended(s); }

    /** A step's count from the tool's progress lines */
    public synchronized void stepProgress(String s, long done, long total, String stage) {
        stepProgress(s, new PrepareProgress.Line(done, total, stage == null ? "" : stage, ""));
    }

    public synchronized void stepProgress(String s, PrepareProgress.Line progress) {
        try {
            long now = System.currentTimeMillis();
            String kind = progress.kind;
            JSONObject j = step0(s).put("done", progress.done).put("total", progress.total).put("stage", kind)
                    .put("progress_detail", progress.detail).put("note_current", false).put("seen", now);
            if ((s.equals("split") || s.equals("shaders")) && !kind.endsWith("%") && !kind.equals("keep")) {
                JSONObject left = j.optJSONObject("left");
                if (left == null) j.put("left", left = new JSONObject());
                String count = kind + ":" + progress.total;
                if (PackPolicy.further(left.optLong(count, -1), progress.done, progress.total)) {
                    left.put(count, progress.total - progress.done);
                    if (j.optInt("starts") > 1) { j.put("starts", 1); j.remove("crash"); }
                }
            }
            boolean timed = s.equals("split") || kind.equals("code") || kind.equals("translate") || kind.equals("keep") || kind.equals("pack-mb");
            long eta = timed ? rate.update(SystemClock.elapsedRealtime(), progress.done, progress.total, kind.endsWith("%") ? "" : kind) : -1;
            j.put("eta", eta).put("moved", rate.moved).put("stall", rate.stall());
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    public synchronized void rewritePhase(String phase) {
        try { step0(STEPS[REWRITE]).put("rewrite_phase", phase); }
        catch (JSONException e) { throw new IllegalStateException(e); }
    }

    /**
     * What the step's tool says it is doing now: its "stage: <text>" lines (the tools print one at each phase, and a count in it at most twice a second during a long
     * one), shown on the card with the step's name so a long phase does not look stalled (PrepareText.withNote)
     */
    public synchronized void stepNote(String s, String text) {
        try {
            long now = System.currentTimeMillis();
            JSONObject j = step0(s).put("note", text).put("note_current", true).put("seen", now);
            if (s.equals(STEPS[REWRITE])) j.remove("rewrite_phase");
            if (s.equals(STEPS[PACK])) {
                PrepareProgress.Line progress = PrepareProgress.pack(text);
                if (progress != null) stepProgress(s, progress);
                else j.put("eta", -1);
            }
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    /** The current step's last stage line, "" when it has none or a progress line came after it (the count then says more) */
    private String note(int i) {
        JSONObject j = step(STEPS[i]);
        String n = j.optString("note");
        return j.optBoolean("note_current", j.optLong("progress_at") <= j.optLong("note_at")) ? n : "";
    }

    /** " · still working, last update 3 min ago" when the running step's tool has printed nothing for a minute or more (PrepareText.quietText), else "" */
    public synchronized String quietText() {
        if (!"running".equals(state())) return "";
        long seen = lastProgressAt();
        return seen <= 0 ? "" : PrepareText.quietText((System.currentTimeMillis() - seen) / 1000);
    }

    private JSONObject step0(String s) throws JSONException {
        JSONObject steps = o.optJSONObject("steps");
        if (steps == null) o.put("steps", steps = new JSONObject());
        JSONObject j = steps.optJSONObject(s);
        if (j == null) steps.put(s, j = new JSONObject().put("state", "pending").put("done", 0).put("total", 0).put("stage", ""));
        return j;
    }

    /** The modules the rewrite step wrote into the pack (recorded when it is done); a job from before the record, or one that took over a pack's code, has main */
    public synchronized java.util.List<String> codeModules() {
        JSONArray a = o.optJSONArray("code_modules");
        java.util.List<String> out = new java.util.ArrayList<>();
        if (a != null) for (int i = 0; i < a.length(); i++) if (!a.optString(i).isEmpty()) out.add(a.optString(i));
        if (out.isEmpty()) out.add("main");   // every game has one
        return out;
    }

    /** Records the modules the rewrite step wrote (Outputs.codeModules of the pack after the step) */
    public synchronized void codeModules(java.util.List<String> modules) {
        try {
            o.put("code_modules", new JSONArray(modules));
        } catch (JSONException e) {
            throw new IllegalStateException(e);
        }
    }

    /**
     * Steps recorded done whose outputs went while a later step still needs them (Outputs.redo) are set pending again, with the steps made from them: the
     * rewrite when the pack folder lost its code (job.json is on shared storage beside the dump; the app's packs/&lt;id&gt; goes when the app is uninstalled, BananaNative
     * issue #3), the shaders step when its library is not in the folder the pack step copies from. Finished shader results (xlate/) stay: the shaders step rebuilds
     * the library from them. → the steps set pending, empty when every output is there
     */
    public synchronized java.util.List<String> dropMissing(boolean verifyLibrary) {
        int n = STEPS.length;
        boolean[] done = new boolean[n], present = new boolean[n];
        for (int i = 0; i < n; i++) { done[i] = "done".equals(stepState(STEPS[i])); present[i] = true; }
        present[REWRITE] = Outputs.codeComplete(pack(), codeModules());
        if (done[SHADERS] && !done[PACK] && !codeOnly())
            present[SHADERS] = Outputs.libraryComplete(shaderCache(), BuildConfig.NX_DMSH_VK_CHAIN, titleId(), BuildConfig.NX_DMSH_VK_ABI, verifyLibrary) || noShaders();
        boolean[] r = Outputs.redo(done, present, USES);
        java.util.List<String> out = new java.util.ArrayList<>();
        try {
            for (int i = 0; i < n; i++) {
                if (!r[i]) continue;
                o.getJSONObject("steps").put(STEPS[i], new JSONObject().put("state", "pending").put("done", 0).put("total", 0).put("stage", ""));
                // a library taken from the pack (Job.adopt, code only) that went with it: the shaders step builds its own in ondevice/lib
                if (i == SHADERS) o.remove("shader_cache");
                out.add(STEPS[i]);
            }
        } catch (JSONException e) { throw new IllegalStateException(e); }
        return out;
    }

    /**
     * Whether the job translates the whole shader set and stopped in it (paused or failed, its next step the split or the shaders): for a game the shader layer covers it
     * can finish without them (codeOnly: the pack step packs with no library), so a translation that keeps failing or waiting never keeps the game from playing
     */
    public synchronized boolean canSkipShaders() {
        if (codeOnly() || !("paused".equals(state()) || "failed".equals(state()))) return false;
        int n = next();
        return n >= 0 && (STEPS[n].equals("split") || STEPS[n].equals("shaders"));
    }

    /** The first step not done, -1 when all are */
    public synchronized int next() {
        for (int i = 0; i < STEPS.length; i++) if (!"done".equals(stepState(STEPS[i]))) return i;
        return -1;
    }

    /** The game brings its own shaders (Profile.noShaders): nothing to translate or to compile ahead */
    boolean noShaders() { Profile p = profile(); return p != null && p.noShaders; }

    /** Pack publication is durable across a paused or interrupted GPU pass. */
    public synchronized boolean preparesGpu() { return !codeOnly() && !noShaders() && !"fake".equals(BuildConfig.NX_PACK_ENGINE); }
    public synchronized boolean gpuPhase() { return preparesGpu() && next() < 0 && !"done".equals(state()); }
    public boolean publishedPack() {
        try {
            Pack p = Pack.read(pack());
            if (!titleId().equals(p.titleId) || p.unfinishedModule() != null) return false;
            if (buildKey() != null && (p.simulated || !buildKey().equals(p.generatedKey()))) return false;
            return codeOnly() || Pack.libraryProblem(pack(), titleId()) == null;
        } catch (IOException e) { return false; }
    }

    /** A finished job whose pack no longer reads (a sudden restart can leave its lists as zeros), or whose shader library is gone with no older one to play: not ready, whatever the job says */
    public boolean lostPack() {
        if (!"done".equals(state())) return false;
        try {
            if (Pack.read(pack()).unfinishedModule() != null) return true;
            return !codeOnly() && Pack.libraryProblem(pack(), titleId()) != null
                    && Pack.playableLibrary(pack(), titleId()) == null;
        } catch (IOException e) { return true; }
    }

    public synchronized String gpuStepText() {
        String message = note(PACK);
        return message.isEmpty() ? Tx.s(R.string.prepare_gpu) : message;
    }

    public boolean needsPublishedGpuPass(Context context) {
        if (!preparesGpu() || next() >= 0 || apkChanged()) return false;
        if (gpuCompleteFor(context)) return false;
        return publishedPack();
    }

    public boolean gpuCompleteFor(Context context) {
        if (!gpuComplete() || !gpuPassOf(installed(context))) return false;
        ComputeProgress progress = ComputeProgress.forBuild(context, titleId(), buildKey());
        // A pass with skips has ended. Report the skips in its details without queuing the same pass again, unless they were for want of storage and there is room now.
        return progress != null && progress.finished() && !ComputeProgress.partsFitNow(context, titleId(), buildKey());
    }

    /** Whether the pass ended under this install of the app. An app update can change what the stored shader parts must contain, which only the native pass can tell: one pass runs
     *  after each update (it compiles nothing when all still fit), so that the first play does not find them old */
    synchronized boolean gpuPassOf(long installed) { return o.optLong("gpu_app", 0) == installed; }
    public synchronized boolean gpuComplete() { return o.optBoolean("gpu_complete"); }
    public synchronized boolean gpuRecheck() { return o.optBoolean("gpu_recheck"); }
    public synchronized boolean interruptedGpuPass() {
        return gpuPhase() && !gpuUserPaused() && ("running".equals(state()) || "paused".equals(state())
                && ("game".equals(reason()) || "battery".equals(reason()) || "thermal".equals(reason()) || "charger".equals(reason())));
    }
    /** Stopped until the player acts on it (Resume, Retry) or, after the time limit, the phone charges: other games' updates do not wait for it */
    public synchronized boolean stopped() {
        return "failed".equals(state()) || "paused".equals(state())
                && (gpuUserPaused() || "user".equals(reason()) || "storage".equals(reason()) || "timeout".equals(reason()) || "refused".equals(reason()));
    }
    public boolean homeGpuPass(Context c) {
        if (gpuUserPaused()) return false;
        if (!"done".equals(state()) && !interruptedGpuPass()) return false;
        if (interruptedGpuPass() && gpuCompleteFor(c))
            return preparesGpu() && next() < 0 && !apkChanged() && publishedPack();
        return needsPublishedGpuPass(c);
    }
    public synchronized void startGpuRecheck() {
        try { o.put("gpu_recheck", true); }
        catch (JSONException e) { throw new IllegalStateException(e); }
        state("running", null, null);
    }
    public synchronized void deferGpuForPlay() {
        state("paused", "game", null);
    }
    public synchronized boolean gpuUserPaused() { return o.optBoolean("gpu_user_pause"); }
    public synchronized void pauseGpuByUser() {
        try { o.put("gpu_user_pause", true); }
        catch (JSONException e) { throw new IllegalStateException(e); }
        state("paused", "user", null);
    }
    public synchronized void resumeGpuByUser() { o.remove("gpu_user_pause"); clearGpuStarts(); }
    /** The older shader library (its folder's name) whose driver shaders were all built when the pass for the new one began, else null: it plays until that pass is done */
    /** An update Home started by itself: games the player asks for go before it in the line */
    public synchronized boolean automatic() { return o.optBoolean("automatic"); }
    public synchronized void automatic(boolean automatic) {
        try { o.put("automatic", automatic); } catch (JSONException e) { throw new IllegalStateException(e); }
    }
    /** An app update's new game code for a prepared game, without its shaders: a matter of minutes */
    public synchronized boolean renewsCode() { return automatic() && o.optBoolean("redo_code") && "done".equals(stepState("shaders")); }
    /** Whether it leaves the pack's shaders as they are (adopt): what the driver built is of that library, never of an older one */
    public synchronized boolean keepsShaders() { return !o.optString("shader_cache").isEmpty(); }
    /** Whether the pack already had this version's library when the job was made: the job makes no newer one, and what the driver built is of that library */
    public boolean hadLibrary() {
        File lib = Pack.libraryOf(pack());
        return lib != null && lib.lastModified() <= created();
    }
    /**
     * A code update of a game in split volumes that an app before Dev 790 made translate every shader again, although the pack's library is this version's: it goes on with the
     * code alone. False when there is nothing to change, or the pack step has refused that library (translate)
     */
    public boolean keepLibrary() {
        int n = next();
        if (n < 0 || n > SHADERS || keepsShaders() || codeOnly() || apkChanged() || !redoesCode() || !o.has("adopted") || o.optBoolean("translate") || !hadLibrary()
                || DumpLayout.Split.from(dump()) == null || Pack.libraryProblem(pack(), titleId()) != null) return false;
        synchronized (this) {
            try { o.put("shader_cache", new File(pack(), "shaders").getPath()); }
            catch (JSONException e) { throw new IllegalStateException(e); }
            stepState("split", "done");
            stepState("shaders", "done");
        }
        return true;
    }
    /** Try a matching pack library once until resetChainSteps. If the pack step refuses it, a retry translates the shaders. */
    public synchronized boolean takeLibrary() {
        if (o.optBoolean("took_library")) return false;
        try { o.put("took_library", true).put("shader_cache", new File(pack(), "shaders").getPath()); }
        catch (JSONException e) { throw new IllegalStateException(e); }
        return true;
    }
    public synchronized String oldBuilt() { return o.has("old_built") ? o.optString("old_built") : null; }
    public synchronized void oldBuilt(String library) {
        try { o.put("old_built", library); }
        catch (JSONException e) { throw new IllegalStateException(e); }
    }
    public synchronized void finishGpu(Context context) {
        o.remove("gpu_recheck");
        o.remove("old_built");
        try { o.put("gpu_complete", true).put("gpu_app", installed(context)); }
        catch (JSONException e) { throw new IllegalStateException(e); }
    }

    /** The step to show: the running one, else the next to run, else the last */
    /** The step the job is at (or ended at): "rewrite", "shaders", "pack", ... */
    synchronized String currentStep() { return o.optString("step"); }

    public synchronized int current() {
        int i = java.util.Arrays.asList(STEPS).indexOf(o.optString("step"));
        int n = next();
        if (n < 0) return STEPS.length - 1;
        return i >= 0 && "running".equals(stepState(STEPS[i])) ? i : n;
    }

    /** Only show a percentage saved with the job. Step counts can start over and the driver's list of parts can grow. */
    public synchronized int percent() {
        if ("done".equals(state())) return 100;
        int saved = o.optInt("percent", (int) ((preparesGpu() ? 50 : 100) * packShare()));   // a job left by an app that saved none
        return Math.min(99, Math.max(0, saved));
    }

    /** Count starts of the driver's pass across service restarts, independently of child processes the service can replace. */
    public synchronized int gpuStarts() { return o.optInt("gpu_starts"); }
    public synchronized void clearGpuStarts() { o.remove("gpu_starts"); }
    public synchronized int startGpuAttempt() {
        int n = gpuStarts() + 1;
        resetGpuReport();
        try { o.put("gpu_starts", n).put("gpu_attempt_at", System.currentTimeMillis()).put("gpu_seen", 0).put("gpu_retries", 0); }
        catch (JSONException e) { throw new IllegalStateException(e); }
        return n;
    }

    /** A replacement GPU process within one pass. Independent of the interrupted-job counter. */
    public synchronized void gpuRetry() {
        try { o.put("gpu_retries", o.optInt("gpu_retries") + 1); }
        catch (JSONException e) { throw new IllegalStateException(e); }
    }

    /** Stops include the terminal one, even if no replacement can start. */
    public synchronized void gpuNoProgress() {
        try { o.put("gpu_no_progress", o.optInt("gpu_no_progress") + 1); }
        catch (JSONException e) { throw new IllegalStateException(e); }
    }

    /** Keep just the last unexpected compiler disconnect during this pass, across child retries. */
    public synchronized void gpuDisconnected(long from, long to) {
        try { o.put("gpu_loss_start", from).put("gpu_loss_end", to).put("gpu_disconnects", o.optInt("gpu_disconnects") + 1); }
        catch (JSONException e) { throw new IllegalStateException(e); }
    }
    public synchronized long gpuLossStart() { return o.optLong("gpu_loss_start"); }
    public synchronized long gpuLossEnd() { return o.optLong("gpu_loss_end"); }

    public synchronized void gpuError(int code) {
        try { o.put("gpu_error", code); }
        catch (JSONException e) { throw new IllegalStateException(e); }
    }

    private static final String[] GPU_SAMPLE = {"gpu_done", "gpu_total", "gpu_seen"};
    private void resetGpuReport() {
        o.remove("log_offset");
        o.remove("previous_compiler");
        o.remove("gpu_retries");
        o.remove("gpu_no_progress");
        o.remove("gpu_disconnects");
        o.remove("gpu_loss_start");
        o.remove("gpu_loss_end");
        o.remove("gpu_error");
        o.remove("gpu_seen");
        for (String key : GPU_SAMPLE) {
            o.remove(key + "_1");
            o.remove(key + "_2");
        }
    }

    private ComputeProgress.Pass pass;
    public synchronized void beginGpu(Context c) { pass = new ComputeProgress.Pass(c, titleId(), buildKey()); }

    public synchronized ComputeProgress driverProgress() {
        return !gpuPhase() || !o.has("gpu_total") ? null
                : new ComputeProgress(o.optInt("gpu_done"), o.optInt("gpu_total"), o.optInt("gpu_skipped"), o.optInt("gpu_left", o.optInt("gpu_skipped") == 0 ? 0 : -1), o.optInt("gpu_later"), o.optBoolean("gpu_counting"), null);
    }

    private void resetProgress() {
        pass = null;
        resetGpuReport();
        for (String key : new String[]{"percent", "gpu_from", "gpu_at", "gpu_done", "gpu_total", "gpu_skipped", "gpu_left", "gpu_later", "gpu_counting", "gpu_starts", "gpu_attempt_at"}) o.remove(key);
    }

    public synchronized long gpuSeen() { return o.optLong("gpu_seen"); }

    private long lastProgressAt() {
        if (!gpuPhase()) return step(STEPS[current()]).optLong("seen");
        long seen = o.optLong("gpu_seen");
        return seen > 0 ? seen : o.optLong("gpu_attempt_at");
    }

    private void progressDiagnostics(StringBuilder out, long now) {
        if (gpuPhase()) {
            out.append("\ngpu");
            // Percentages can carry over from a previous pass. Wait for this pass's own counts.
            ComputeProgress gpu = driverProgress();
            if (gpu != null && (!o.has("gpu_seen") || o.optLong("gpu_seen") > 0))
                out.append(' ').append(gpu.done).append('/').append(gpu.total)
                        .append(" skipped=").append(gpu.skipped).append(" leftOut=").append(gpu.left < 0 ? "unknown" : gpu.left).append(" noRoom=").append(gpu.later).append(" stillCounting=").append(gpu.uncounted);
            if (o.has("gpu_retries")) out.append(" gpuRetries=").append(o.optInt("gpu_retries"));
            if (o.has("gpu_no_progress")) out.append(" gpuNoProgress=").append(o.optInt("gpu_no_progress"));
            if (o.has("gpu_disconnects")) out.append(" gpuDisconnects=").append(o.optInt("gpu_disconnects"));
            if (o.has("gpu_error")) out.append(" gpuStatus=").append(o.optInt("gpu_error"));
            for (int i = 1; i <= 2; i++) {
                long at = o.optLong("gpu_seen_" + i);
                if (at > 0 && at <= now) out.append(" previous").append(i).append('=').append(o.optInt("gpu_done_" + i)).append('/')
                        .append(o.optInt("gpu_total_" + i)).append(" (").append((now - at) / 1000).append("s ago)");
            }
        } else if (current() == SHADERS) {
            // The profile includes reusable shaders. The tool may process only a subset or fail before counting it.
            Profile p = profile();
            if (p != null && p.shaderTotal > 0) out.append(" profileShaders=").append(p.shaderTotal);
        }
        long seen = lastProgressAt();
        if ("running".equals(state()) && seen > 0 && seen <= now) out.append(" quietSeconds=").append((now - seen) / 1000);
    }

    /** Only save a driver sample when the scale or percentage changes. Forced saves also carry state changes. */
    public synchronized void saveProgress(Context c, boolean force) throws IOException {
        try {
            int before = percent(), next = before;
            if (!gpuPhase()) next = (int)((preparesGpu() ? 50 : 100) * packShare());
            else if (!force) {
                if (pass == null || !"running".equals(state())) return;
                ComputeProgress p = pass.sample(c, titleId(), buildKey()), old = driverProgress();
                if (p == null || p.finished() || old != null && p.uncounted && !old.uncounted) return;
                // At a recount, spread the remaining percentage over the work still to do.
                boolean recount = old != null && (old.total != p.total || old.uncounted != p.uncounted);
                int from = recount ? before : o.optInt("gpu_from", before), at = recount ? Math.min(old.done, p.done) : o.optInt("gpu_at");
                int end = p.uncounted ? from + (100 - from) / 5 : 100, total = p.uncounted ? p.total - 1 : p.total;
                if (total <= at || p.done < at) return;
                next = from + (int)((long)(end - from) * (p.done - at) / (total - at));
                // Publish changed counts even within a percentage point. Persist at the usual checkpoints only.
                long seen = o.optLong("gpu_seen");
                if (seen == 0 || old == null || recount || old.done != p.done || old.skipped != p.skipped) {
                    if (seen > 0) for (String key : GPU_SAMPLE)
                        o.put(key + "_2", o.optLong(key + "_1")).put(key + "_1", o.optLong(key));
                    o.put("gpu_seen", System.currentTimeMillis());
                }
                o.put("gpu_from", from).put("gpu_at", at).put("gpu_done", p.done).put("gpu_total", p.total)
                        .put("gpu_skipped", p.skipped).put("gpu_left", p.left).put("gpu_later", p.later).put("gpu_counting", p.uncounted);
                if (old != null && !recount && next <= before) return;
                if (next > before && gpuStarts() > 1) o.put("gpu_starts", 1);   // the resumed pass made progress
            }
            if (!"done".equals(state())) o.put("percent", Math.max(before, Math.min(99, next)));
            save();
        } catch (JSONException e) { throw new IOException(e); }
    }

    /** 0..1 over all steps, each by its weight and its own count */
    private double packShare() {
        double sum = 0, all = 0;
        for (int i = 0; i < STEPS.length; i++) {
            if (codeOnly() && (i == SHADERS || STEPS[i].equals("split"))) continue;   // not part of this job
            JSONObject j = step(STEPS[i]);
            if ("done".equals(j.optString("state")) && !j.has("started")) continue;   // kept before this update
            all += WEIGHT[i];
            if ("done".equals(j.optString("state"))) sum += WEIGHT[i];
            else if ("running".equals(j.optString("state")) && j.optLong("total") > 0 && !(i == SHADERS && keeping())) {
                double fraction = Math.min(1.0, (double) j.optLong("done") / j.optLong("total"));
                switch (j.optString("stage")) {
                    case "archives": fraction *= ARCHIVE_SHARE; break;
                    case "archive-files": fraction = ARCHIVE_SHARE + (1 - ARCHIVE_SHARE) * fraction; break;
                    case "pack-mb": fraction = (1 + fraction) / 3; break;
                    default: break;
                }
                sum += WEIGHT[i] * fraction;
            }
        }
        return all == 0 ? 0 : sum / all;
    }

    synchronized long stepDone(int i) { return step(STEPS[i]).optLong("done"); }
    public synchronized long stepTotal(int i) { return step(STEPS[i]).optLong("total"); }

    /** The shaders translated so far and their total (the game's profile's shader map, Profile.shaderTotal, until the tool says its own) */
    synchronized long shadersDone() { return "done".equals(stepState(STEPS[SHADERS])) ? shadersTotal() : stepDone(SHADERS); }
    // the tool's total once it reported one: the shaders it translates (a delta update keeps the others, platform/android/SHADERS.md#delta-updates), else the profile's count
    synchronized long shadersTotal() { long t = stepTotal(SHADERS); Profile p = profile(); return t > 1 || !step(STEPS[SHADERS]).optString("stage").isEmpty() ? t : p != null ? p.shaderTotal : 0; }

    /**
     * Whether the shaders step is writing out the shaders a delta update keeps from the older library (vk_android_build.py's "progress <n> <of> keep" lines, before
     * the translation's own count): its count is of those, not of the shaders to translate
     */
    synchronized boolean keeping() { return "keep".equals(step(STEPS[SHADERS]).optString("stage")) && !"done".equals(stepState(STEPS[SHADERS])); }

    /** Shaders still to translate */
    synchronized long shadersLeft() { return Math.max(0, shadersTotal() - shadersDone()); }

    /** Shaders a delta update keeps unchanged from the older library (the profile's count less the tool's total), 0 for a full build or before the tool reports */
    synchronized long shadersKept() {
        if (keeping()) return 0;
        Profile p = profile();
        long t = stepTotal(SHADERS);
        return p == null || step(STEPS[SHADERS]).optString("stage").isEmpty() ? 0 : Math.max(0, p.shaderTotal - t);
    }

    /** Seconds left for the shaders step, -1 while unknown */
    public synchronized long shadersEta() { return eta(SHADERS); }

    private long eta(int i) {
        JSONObject j = step(STEPS[i]);
        if (!"running".equals(state()) || current() != i || i != PACK && !note(i).isEmpty()) return -1;
        return PrepareProgress.freshEta(SystemClock.elapsedRealtime(), j.optLong("moved"), j.optLong("eta", -1), j.optLong("stall", PrepareProgress.STALL_MS));
    }

    /** "about 12 min left", "about 1 h 05 min left", "under a minute left"; "" while unknown */
    public static String etaText(long s) { return PrepareProgress.etaText(s); }

    /** The shaders step's main text: delta update reuse, up-to-date state, or count during translation */
    synchronized String shadersStepText() {
        long done = shadersDone(), total = shadersTotal(), kept = shadersKept(), left = shadersLeft();
        if (total == 0 && (kept > 0 || "done".equals(stepState(STEPS[SHADERS])))) {
            return Tx.s(R.string.prepare_shaders_up_to_date_nothing_3);
        }
        if (kept > 0) {
            String base = String.format(Locale.getDefault(), "Translating %,d new shaders (the other %,d are reused)", total, kept);
            if (done > 0) {
                base += String.format(Locale.getDefault(), ": %,d of %,d · %,d left", done, total, left);
            }
            return base;
        }
        return stepText(SHADERS) + " · " + PrepareProgress.of(PrepareProgress.number(done), PrepareProgress.number(total));
    }

    /** The card's line under the bar: total progress, the current step's elapsed time and its estimate when available. */
    public synchronized String detailText(boolean alive) {
        int i = current();
        boolean keep = keeping();
        boolean during = i == SHADERS && !keep && !"done".equals(stepState(STEPS[SHADERS])) && !step(STEPS[SHADERS]).optString("stage").isEmpty();
        String line = PrepareText.progressLine(percent(), during, keep ? 0 : shadersDone(), keep ? 0 : shadersTotal(), "", keep ? 0 : shadersKept());
        long started = step(STEPS[i]).optLong("started");
        long now = SystemClock.elapsedRealtime();
        return alive && "running".equals(state()) && started > 0 && now >= started
                ? line + " · " + PrepareProgress.timeText((now - started) / 1000, eta(i)) : line;
    }

    /** "Translating shaders: 12,345 of 22,852" during the shaders step ("Writing the shader library" at its end), else the step and its count when it has one */
    public synchronized String stepText() {
        if (gpuPhase()) return gpuStepText();   // the pack's last task count belongs to a finished step
        int i = current();
        String note = note(i);
        if (PackLock.WAITING.equals(note)) return Tx.s(R.string.groups_waiting);
        if (i == SHADERS) {
            String stage = step(STEPS[i]).optString("stage");
            if (!note.isEmpty())   // after the translation the step's own name would mislead: "Writing the shader library: 120 of 720 MB"
                return stage.equals("library") || stage.equals("check") || stage.equals("done") ? PrepareText.capital(note) : PrepareText.withNote(stepText(i), note, "");
            if (stage.equals("library") || stage.equals("done")) return Tx.s(R.string.prepare_save_graphics);
            if (stage.equals("check")) return Tx.s(R.string.prepare_check_graphics);
            if (keeping()) return PrepareText.keepText(stepDone(i), stepTotal(i));
            return shadersStepText();
        }
        long d = stepDone(i), t = stepTotal(i);
        JSONObject j = step(STEPS[i]);
        String part = j.optString("stage"), what = j.optString("note");
        if (i == REWRITE) {
            if (!"running".equals(j.optString("state"))) return stepText(i);
            String phase = PrepareProgress.rewriteText(j.optString("rewrite_phase"));
            String text = append(stepText(i), PrepareProgress.moduleText(what));
            text = append(text, phase);
            return part.equals("code") && t > 0 ? append(text, PrepareProgress.of(PrepareProgress.number(d), PrepareProgress.number(t))) : text;
        }
        if (i == PACK && part.equals("pack-mb") && note.isEmpty())
            return append(append(stepText(i), Tx.s(R.string.prepare_progress_copy_library)),
                    Tx.s(R.string.prepare_progress_mb, PrepareProgress.number(d), PrepareProgress.number(t)));
        if (i == PACK && part.equals("pack-tasks")) {
            String text = note.isEmpty() && j.optString("progress_detail").equals("copy")
                    ? append(stepText(i), Tx.s(R.string.prepare_progress_copy_library)) : PrepareText.withNote(stepText(i), what, "");
            return append(text, Tx.s(R.string.prepare_progress_tasks, PrepareProgress.number(d), PrepareProgress.number(t)));
        }
        if (i == 0 && t > 0) return append(stepText(i), PrepareProgress.of(PrepareProgress.number(d), PrepareProgress.number(t)));
        if (!note.isEmpty()) return PrepareText.withNote(stepText(i), note, "");
        if (part.equals("archives")) return append(append(stepText(i), PrepareProgress.archiveText(j.optString("progress_detail"))), PrepareProgress.byteText(d, t));
        if (part.equals("archive-files")) return append(stepText(i), Tx.s(R.string.prepare_progress_files, PrepareProgress.number(d), PrepareProgress.number(t)));
        if (!what.isEmpty()) return PrepareText.withNote(stepText(i), what, PrepareText.countText(STEPS[i].equals("split"), d, t, part));
        return PrepareText.stepCountText(stepText(i), STEPS[i].equals("split"), d, t, part);   // the split counts files: "Finding the shaders: 1,203 of 1,890 files"
    }

    private static String append(String text, String part) { return part.isEmpty() ? text : text + " · " + part; }

    /** A finished job of an earlier app version whose shaders this version makes again: "done" is about the old ones, so no screen may call it ready or finished */
    public synchronized boolean outdated() { return "done".equals(state()) && apkChanged() && !keptLibrarySettles(); }

    /** No tool notes, counts or percentage here. The sheet adds those separately. */
    public synchronized String summary(boolean compact) {
        switch (state()) {
            case "failed": return compact ? Tx.s(R.string.prepare_could_not_prepare) : failureText();
            case "done": return Tx.s(outdated() ? R.string.home_shaders_need_one_update : R.string.groups_ready_to_play);
            case "queued": return Tx.s(R.string.groups_turn);
            case "pending": return Tx.s(R.string.job_not_started);
            case "paused":
                if (!compact) return reasonText(reason());
                return switch (reason()) {
                    case "user" -> Tx.s(R.string.prepare_paused);
                    case "timeout", "refused", "apk" -> Tx.s(R.string.job_resume);
                    case "battery" -> Tx.s(R.string.job_low);
                    case "storage" -> Tx.s(R.string.job_storage);
                    default -> reasonText(reason());
                };
        }
        int i = current();
        if (PackLock.WAITING.equals(note(i))) return Tx.s(R.string.groups_waiting);
        if (gpuPhase()) return Tx.s(R.string.prepare_gpu);
        if (i == SHADERS) {
            if (keeping()) return Tx.s(R.string.prepare_keeping_the_shaders_already_transl);
            String stage = step(STEPS[i]).optString("stage");
            if (stage.equals("library") || stage.equals("done")) return Tx.s(R.string.prepare_save_graphics);
            if (stage.equals("check")) return Tx.s(R.string.prepare_check_graphics);
        }
        if (i == PACK && (step(STEPS[i]).optString("stage").equals("pack-mb") || step(STEPS[i]).optString("progress_detail").equals("copy")))
            return Tx.s(R.string.prepare_progress_copy_library);
        return stepText(i);
    }

    synchronized String failureText() { return PrepareText.failedText(stepText(current()), error(), o.has("fix")); }

    /** Full progress in the scrollable job sheet. */
    public synchronized String statusText(boolean serviceAlive) {
        String s = state();
        String step = Tx.s(R.string.prepare_progress_step, current() + 1, STEPS.length);
        switch (s) {
            case "done":
                if (outdated()) return Tx.s(R.string.home_shaders_need_one_update);
                if (lostPack()) return Tx.s(R.string.home_needs_preparing);
                String lacks = Pack.incomplete(pack(), titleId());
                long[] miss = shadersMissing();
                Profile prof = miss[0] > 0 ? Profile.of(titleId()) : null;
                if (prof != null) lacks = (lacks == null ? "" : lacks + "\n") + PrepareText.missingShadersText(miss[0], miss[1], prof.supportedShort());
                return (Pack.filesMissing(pack(), titleId()) ? Tx.s(R.string.home_ready_lacks) + "." : codeOnly() ? PrepareText.READY_CODE_ONLY() : Tx.s(R.string.prepare_ready_to_play_2)) + (lacks == null ? "" : "\n" + lacks);
            case "failed": return failureText();
            case "pending": return Tx.s(R.string.job_not_started);
            case "paused": return reasonText(reason()) + "\n" + stepText() + (reasonDetail().isEmpty() ? "" : "\n" + reasonDetail());
            case "running": if (gpuPhase()) return gpuStepText();   // Home runs this pass and goes on with it by itself: never "Interrupted"
                return serviceAlive ? stepText() + " (" + step + ")" + quietText()
                    : Tx.s(R.string.job_interrupted, stepText()) + Tx.s(R.string.prepare_tap_resume_to_go_on);
            case "queued": return Tx.s(R.string.groups_turn);
            default: return s;
        }
    }

    public static String reasonText(String r) {
        switch (r) {
            case "user": return Tx.s(R.string.job_by_you);
            case "storage": return Tx.s(R.string.job_storage_help);
            case "game": return Tx.s(R.string.prepare_gpu_wait_game);
            case "play": return Tx.s(R.string.prepare_wait_play);
            case "battery": return Tx.s(R.string.job_battery);
            case "charger": return Tx.s(R.string.job_charger);
            case "timeout": return Tx.s(R.string.job_limit);
            case "refused": return Tx.s(R.string.job_refused);
            case "apk": return Tx.s(R.string.job_tools);
            default: return Tx.s(R.string.prepare_paused);
        }
    }

    public synchronized String buildKey() { return o.has("generated_build") ? o.optString("generated_build") : null; }

    public Profile profile() {
        String key = buildKey();
        return key == null ? Profile.of(titleId()) : Profile.forBuild(titleId(), key);
    }

    private String cacheKey() {
        String key = buildKey();
        if (key == null) return titleId();
        if (Profile.gamesDir(titleId(), key) == null) throw new IllegalStateException("Invalid generated build in job");
        return titleId() + "-" + key;
    }

    /**
     * The split's kept scan results (shader_split.py DM_SPLIT_RESUME), kept across pauses, kills and reboots until the job records the split done. In the app's
     * own storage, not beside the job on shared storage: no other app can put files there for the split to read, and its syncs do not go through FUSE.
     * One folder a game; the files carry a digest of their inputs, so another job of the same game starts it over.
     */
    public synchronized File splitScan(Context c) {
        return new File(c.getNoBackupFilesDir(), "split.scan/" + cacheKey());
    }

    /** The shaders step's results (Outputs.results): in the app's own storage, one folder a game */
    public synchronized File results(Context c) {
        return Outputs.results(dir(), c.getNoBackupFilesDir(), cacheKey());
    }

    /** Deletes the shaders step's results, wherever results() kept them */
    public synchronized void deleteResults(Context c) {
        for (File f : Outputs.resultFolders(dir(), c.getNoBackupFilesDir(), cacheKey())) deleteTree(f);
    }

    /** Deletes a folder of the job's own outputs: ondevice/ paths, and the pack the job made itself (Ondevice's Manage, asked first; never the dump or the saves) */
    public static void deleteTree(File f) { Outputs.deleteTree(f); }

    /** The job the launcher shows (the last started), remembered across processes */
    public static File remembered(Context c) {
        String p = Prefs.open(c, "ondevice").getString("job", null);
        return p == null ? null : new File(p);
    }

    /** An unfinished job whose place another game's takes leaves a receipt: Home puts its game into the list (Ondevice collectCompleted), where it can go on */
    public static void remember(Context c, File jobFile) {
        File left = remembered(c);
        if (jobFile != null && left != null && !left.equals(jobFile) && unfinished(left)) try { receipt(c, read(left)); }
            catch (IOException e) { android.util.Log.w("nxpack", "no receipt of " + left + ": " + e.getMessage()); }
        Prefs.open(c, "ondevice").edit().putString("job", jobFile == null ? null : jobFile.getPath()).commit();
    }

    public static File completedDir(Context c) { return new File(c.getFilesDir(), "prepare-completed"); }

    /** Keep the finished pack discoverable when the next job takes over before Home sees it. */
    public static void rememberCompleted(Context c, Job job) {
        if (("done".equals(job.state()) || job.gpuPhase()) && !job.apkChanged() && job.publishedPack()) receipt(c, job);
    }

    private static void receipt(Context c, Job job) {
        String entry = job.created() + "\n" + job.file.getPath();
        byte[] bytes = entry.getBytes(StandardCharsets.UTF_8);
        android.util.AtomicFile receipt = new android.util.AtomicFile(
                new File(completedDir(c), java.util.UUID.nameUUIDFromBytes(bytes) + ".job"));
        FileOutputStream out = null;
        try {
            out = receipt.startWrite();
            out.write(bytes);
            receipt.finishWrite(out);
        } catch (IOException e) {
            receipt.failWrite(out);
            android.util.Log.e("nxpack", "Could not record a Prepare for Home", e);
        }
    }

    /** The jobs whose receipts Home has not collected yet: until then nothing else names them */
    public static java.util.List<String> receipts(Context c) {
        java.util.List<String> jobs = new java.util.ArrayList<>();
        File[] all = completedDir(c).listFiles((dir, name) -> name.endsWith(".job"));
        if (all != null) for (File f : all) try { jobs.add(new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8).split("\n", 2)[1]); }
            catch (IOException | ArrayIndexOutOfBoundsException e) { android.util.Log.w("nxpack", "receipt " + f.getName() + ": " + e.getMessage()); }
        return jobs;
    }

    public static boolean completedAway(Context c, File receipt) throws IOException {
        String[] entry = new String(Files.readAllBytes(receipt.toPath()), StandardCharsets.UTF_8).split("\n", 2);
        return entry.length == 2 && entry[1].startsWith("/") && !new File(entry[1]).isFile() && AppStorage.away(c, new File(entry[1]));
    }

    public static Job readCompleted(File receipt) throws IOException {
        String[] entry = new String(Files.readAllBytes(receipt.toPath()), StandardCharsets.UTF_8).split("\n", 2);
        if (entry.length != 2) return null;
        File file = new File(entry[1]);
        if (!file.isFile()) return null;
        Job job = read(file);
        return Long.toString(job.created()).equals(entry[0]) ? job : null;
    }
}
