"""The copy and preparation boundaries, with temporary files and independently full volumes."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

APP = launcher_src.APP
MAIN = APP / 'main/java/dev/nxnative/android'
OD = APP / 'ondevice/java/dev/nxnative/android'


def part(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


@unittest.skipUnless(shutil.which('java') and shutil.which('javac'), 'no JDK')
class Storage(unittest.TestCase):
    def run_java(self, body, *sources):
        with tempfile.TemporaryDirectory() as d:
            test = Path(d) / 'Check.java'
            test.write_text('package dev.nxnative.android;\nimport java.io.*;\nimport java.nio.file.*;\nimport java.util.*;\n' + body)
            for cmd in (['javac', '-d', d, str(test), *map(str, sources)], ['java', '-ea', '-cp', d, 'dev.nxnative.android.Check', d]):
                r = subprocess.run(cmd, text=True, capture_output=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_copy(self):
        s = (MAIN / 'GameCopy.java').read_text()
        self.run_java('''
class Check {
    static class R { static class string { static int prepare_copying_progress = 1, prepare_copy_into_the_app; } }
    static class Tx { static String s(int key, Object... args) { return key == 1 ? args[3] + "%" : "Copy"; } }
    static class Uri {}
    ''' + part(s, 'private static final class Item', 'private static void start(') + part(s, 'private static String progress(', '/** The tree') + '''
    static String label(File games, long done, long... sizes) throws IOException {
        List<Item> items = new ArrayList<>();
        for (long n : sizes) items.add(new Item(null, "" + items.size(), n, 0));
        File part = new File(games, "partial");
        boolean tree = true;
        java.util.concurrent.atomic.AtomicBoolean cancel = new java.util.concurrent.atomic.AtomicBoolean();
        ''' + part(s, 'long total =', 'if (Files.isSymbolicLink(games') + part(s, 'long there =', 'for (Item i : items) {\n                    File out') + '''
        return progress("game", done, all, "file");
    }
    static class Volume extends File {
        long room;
        Volume(File root, String name, long bytes) { super(root, name); room = bytes; }
        public long getUsableSpace() { return CopyPlan.RESERVE + room - length(); }
    }
    public static void main(String[] args) throws Exception {
        File root = new File(args[0]);
        List<String> bad = new ArrayList<>();
        String mixed = label(root, 150, 100, 0), unknown = label(root, 50, 0), longer = label(root, 101, 100);
        assert label(root, 50, 100).equals("50%");
        for (String s : List.of(mixed, unknown, longer)) if (s.contains("%")) bad.add(s);
        if (CopyPlan.fits(Long.MAX_VALUE, CopyPlan.RESERVE) == null) bad.add("size overflow");
        int chunk = 1 << 20;
        byte[] data = new byte[chunk + 1];
        for (long size : new long[]{0, data.length}) {
            Volume f = new Volume(root, "game-" + size, chunk);
            try { new CopyPlan().copy(() -> new ByteArrayInputStream(data), f, size, true, () -> false, n -> {}); bad.add("copied " + size); }
            catch (IOException expected) { assert expected.getMessage().contains("space"); }
            if (f.length() != chunk) bad.add("at reserve wrote " + f.length());
            f.room++;
            long n = new CopyPlan().copy(() -> new ByteArrayInputStream(data), f, size, true, () -> false, wrote -> {});
            assert n == data.length && Arrays.equals(data, Files.readAllBytes(f.toPath()));
        }
        assert bad.isEmpty() : bad;
    }
}
''', MAIN / 'CopyPlan.java', MAIN / 'Pace.java')


    def test_each_destination(self):
        d = (OD / 'DumpCheck.java').read_text()
        o = (OD / 'Ondevice.java').read_text()
        s = (OD / 'PackService.java').read_text()
        self.run_java('''
class Check {
    static File root, low;
    static class StatFs {
        File path;
        StatFs(String p) { path = new File(p); }
        long getAvailableBytes() {
            return low != null && path.toPath().startsWith(low.toPath()) ? (2L << 30) - 1 : path.getName().equals("cache") ? 3L << 30 : 5L << 30;
        }
    }
    static class DumpCheck {
        ''' + part(d, 'static final long NEED_BYTES', 'private DumpCheck()') + part(d, 'private static String space(', '/** An NSO') + '''
        static Result check(File dump, boolean needFree, boolean any, int program) {
            Result r = new Result(); r.titleId = "game"; r.work = new File(root, "work"); r.dump = dump;
            r.error = space(r, needFree);
            return r;
        }
    }
    static class Profile { static void back(String id) {} }
    static class AppStorage {
        static File root(Check a) { return new File(root, "external"); }
        static File pack(Check a, File dump, String title) { return new File(root, "pack/new/title"); }
    }
    static class Found { DumpCheck.Result r; Object existing, pack; }
    File getCacheDir() { return new File(root, "cache"); }
    File getNoBackupFilesDir() { return new File(root, "private"); }
    DumpCheck.Result picked(File packOverride) {
        Check a = this;
        Found f = new Found();
        boolean any = false; int program = 0; File dump = root;
        ''' + part(o, 'f.r = DumpCheck.check(dump,', 'if (f.r.ok() && f.r.buildKey') + '''
        ''' + part(o, '// no usable pack: the whole job', 'h.post(() -> {').split('\n                }\n', 1)[1] + '''
        return f.r;
    }
    static class Job {
        File dir() { return new File(root, "work/ondevice"); }
        File pack() { return new File(root, "pack/new/title"); }
        String state = "running", detail = "";
        int next; boolean code;
        int next() { return next; } boolean codeOnly() { return code; }
        void state(String s, String reason, String error) { state = s; }
        void reasonDetail(String text) { detail = text; }
    }
    boolean started, saved;
    String stopReason;
    void save(Job j, boolean force) { saved = force; }
    void resume(Job j) {
        ''' + part(s, 'if (ownsPython) PackLock.beginJob();', 'recordPackProcess(j);').split('try {', 1)[1] + '''
        started = true;
    }
    public static void main(String[] args) {
        root = new File(args[0]);
        for (String dir : List.of("work", "pack", "external", "private", "cache", "override")) assert new File(root, dir).mkdir();
        List<String> bad = new ArrayList<>();
        for (String dir : List.of("work", "pack", "external", "private", "cache", "override")) {
            Check c = new Check(); low = new File(root, dir);
            DumpCheck.Result r = c.picked(dir.equals("override") ? new File(low, "game") : null);
            if (r.ok() || !r.error.contains(dir)) bad.add("pick " + dir);
            if (dir.equals("override")) continue;
            Job j = new Job(); c.resume(j);
            if (c.started || !c.saved || !"paused".equals(j.state) || !j.detail.contains(dir)) bad.add("resume " + dir);
            for (int under = 0; under < 2; under++) {   // under way, or the code alone: goes on in less room
                c = new Check(); j = new Job(); j.next = 1 - under; j.code = under == 1; c.resume(j);
                if (!c.started || !"running".equals(j.state)) bad.add("stopped under way " + dir);
            }
        }
        Check c = new Check(); low = null;
        DumpCheck.Result r = c.picked(null);
        assert r.ok();
        if (r.free != 3L << 30) bad.add("sheet shows " + (r.free >> 30));
        c.resume(new Job());
        assert c.started && bad.isEmpty() : bad;
    }
}
''')

    def test_queue_update(self):
        """Promote the actual saved line after the game folders change. Stop at the first tool."""
        s = (OD / 'PackService.java').read_text()
        j = (OD / 'Job.java').read_text()
        d = (OD / 'DumpCheck.java').read_text()
        cache = (MAIN / 'GpuCacheLease.java').read_text()
        progress = (MAIN / 'ComputeProgress.java').read_text()
        panel = (OD / 'Ondevice.java').read_text()
        pack = (MAIN / 'Pack.java').read_text()
        self.run_java('''
import java.nio.charset.StandardCharsets;
class Check {
    static class JSONException extends RuntimeException {}
    static class JSONObject extends HashMap<String, Object> {
        public JSONObject put(String k, Object v) { if (v == null) remove(k); else super.put(k, v); return this; }
        Object opt(String k) { return get(k); }
        JSONObject optJSONObject(String k) { return (JSONObject)get(k); }
        String optString(String k, String d) { return getOrDefault(k, d).toString(); }
        String optString(String k) { return optString(k, ""); }
        boolean optBoolean(String k, boolean d) { return (boolean)getOrDefault(k, d); }
        boolean optBoolean(String k) { return optBoolean(k, false); }
        long optLong(String k) { return ((Number)getOrDefault(k, 0)).longValue(); }
        long optLong(String k, long d) { return ((Number)getOrDefault(k, d)).longValue(); }
        int optInt(String k) { return (int)optLong(k); }
        boolean has(String k) { return containsKey(k); }
    }
    static class BuildConfig {
        static String NX_PACK_ENGINE="real", NX_DMSH_VK_CHAIN="two";
        static int VERSION_CODE = 2;
    }
    static class Profile { String name; static Profile of(String id) { return null; } }
    static class DumpLayout { static class Split { static Split from(File f) { return null; } } }
    static class DumpCheck {
        ''' + part(d, 'static final class Result', 'private DumpCheck()') + '''
        static File workOf(File dump, String id) { return new File(root, id + "-work"); }
    }
    static class GpuCacheLease {
        ''' + part(cache, 'static File cacheDirectory(', 'private static File priority(') + '''
    }
    static class Prefs {
        static String driverChoice(Check c, String id) { return "system"; }
    }
    ''' + launcher_src.settings('static class', FP16='Boolean false') + '''    static class ComputeProgress {
        ''' + part(progress, 'final int done, total, skipped;', '/** Only the service filters').replace('Context', 'Check') + '''
        static boolean partsWanted(Check c, String id) { return false; }
        static boolean partsFitNow(Check c, String id, String build) { return false; }
    }
    static class AppStorage {
        static boolean away(Check c, File f) { return f.equals(c.away); }
        static File pack(Check c, File dump, String id) { return new File(root, "packs/" + id); }
    }
    static class GameList { static boolean samePath(String a, String b) { return a.equals(b); } }
    ''' + part(panel, 'static boolean appMade(', '/**').replace('Context', 'Check') + '''
    static class Pack {
        ''' + part(pack, 'static final int FORMAT', '/** A program pack') + '''
        ''' + part(pack, 'private static String one(', '/**') + '''
        ''' + part(pack, 'static final String SWAPPING', '/** Whether the pack\'s code is a 32-bit') + '''
        static String libraryProblem(File dir, String title) { return new File(dir, "missing-library").exists() ? "missing" : null; }
        static File playableLibrary(File dir, String title) { return new File(dir, "playable").isFile() ? dir : null; }
        String generatedKey() { return "build"; }
    }
    static class JobHistory { static void add(JSONObject o, String change) {} static String lines(JSONObject o) { return ""; } }
    static class Job {
        ''' + part(j, 'static final int FORMAT', 'static String stepText(') + '''
        final File file;
        private JSONObject o;
        ''' + part(j, 'private Job(File file,', 'A job for a pack that is already there').rsplit('/**', 1)[0] + '''
        ''' + part(j, 'static JSONObject apk()', 'Whether the pack\'s library settles').rsplit('/**', 1)[0] + '''
        ''' + part(j, 'synchronized String state()', '/** pack_android.py') + '''
        ''' + part(j, 'static boolean isNew(', '/** Another pack folder') + '''
        ''' + part(j, 'private JSONObject step(String s)', 'synchronized void stepState(') + '''
        ''' + part(j, 'synchronized int next()', '/** The game brings') + '''
        ''' + part(j, 'synchronized boolean automatic()', '/** An app update') + '''
        ''' + part(j, 'boolean needsPublishedGpuPass(', 'synchronized boolean gpuRecheck()').replace('Context', 'Check') + '''
        boolean preparesGpu() { return !codeOnly(); }
        ''' + part(j, 'boolean publishedPack()', 'synchronized String gpuStepText()') + '''
        static long installed(Check c) { return 42; }
        ''' + part(j, 'synchronized boolean gpuUserPaused()', '/** The older shader library') + '''
        void endedAll() {}
        boolean codeOnly() { return o.optBoolean("code_only"); }
        void codeOnly(boolean on) { o.put("code_only", on); }
        String adopted() { return o.optString("adopted"); }
        boolean tryAnyway() { return o.optBoolean("try_anyway"); }
        String buildKey() { return o.has("generated_build") ? o.optString("generated_build") : null; }
        ''' + part(j, 'synchronized void state(String state,', '/** Failed, with') + '''
        void resetProgress() {}
        void clearGpuStarts() {}
        void save() throws IOException { jobs.put(file.getPath(), this); }
        static Job read(File f) throws IOException {
            Job j = jobs.get(f.getPath());
            if (j == null && jobs.containsKey(f.getPath())) throw new StreamCorruptedException();
            if (j == null) throw new NoSuchFileException(f.getPath());
            return j;
        }
        static Job parse(File f, String key) { return originals.get(key); }
        void stepState(String step, String state) { step(step).put("state", state); }
        ''' + part(j, 'private boolean locatedAt(', '/** A job as the service sends') + '''
    }
    static Map<String, Job> jobs = new HashMap<>(), originals = new HashMap<>();
    static Job readJob(String path) { return jobs.get(path); }
    Job readJob(List<String> line, String path) {
        try { return Job.queued(new File(path), PrepareQueue.request(line, path)); }
        catch (IOException e) { return null; }
    }
    static File root;
    File away;
    boolean unmounted;
    File getExternalFilesDir(String kind) { return unmounted ? null : root; }
    final File queue = new File(root, "queue");
    static class PrepareLine {
        static String active(Check c) { return null; }
        static List<String> queued(Check c) {
            try { List<String> l = PrepareQueue.read(c.queue); l.remove(0); return l; }
            catch (IOException e) { throw new AssertionError(e); }
        }
    }
    boolean storeQueue(List<String> l, String path) {
        try {
            PrepareQueue.write(queue, l, path, p -> {
                if (!jobs.containsKey(p)) return null;
                String key = UUID.randomUUID().toString();
                originals.put(key, jobs.get(p));
                return key;
            });
            return true;
        }
        catch (IOException e) { throw new AssertionError(e); }
    }
    String writeError;
    void writeFailed(File f, Exception e) { throw new AssertionError(e); }
    void showWritePause(Job j) { throw new AssertionError(); }
    boolean startForeground(Job j) { return true; }
    static class Intent { String getIdentifier() { return null; } }
    boolean matches(Intent i, Job selected) { return selected != null; }
    void cancel(String path) {
        Intent intent = new Intent();
        ''' + part(s, 'if (ACTION_CANCEL_QUEUED.equals(action)) {', 'if (worker == null) stopSelf(startId);').split('{', 1)[1] + '''
    }
    Job started;
    void settleKept(Job j) {} void publish(Job j, boolean force) {}
    void prepareWorker(Job j, boolean user, boolean receipt, Object reply) {
        assert activePath().equals(j.file.getPath());
        started = j;
    }
    String activePath() {
        try { return PrepareQueue.read(queue).get(0); }
        catch (IOException e) { throw new AssertionError(e); }
    }
    static class Worker { void start() {} }
    Worker worker = new Worker();
    ''' + part(s, 'private boolean startNext()', '// A waiting queue') + '''
    static Job done(String name) throws Exception {
        DumpCheck.Result r = new DumpCheck.Result();
        r.titleId = name.toUpperCase(Locale.ROOT); r.version = 42; r.program = 1; r.untested = true;
        r.buildKey = name.equals("computer") ? null : "build";
        r.buildIds.put("main", "0123456789abcdef1234567890abcdef");
        r.dlc = 2;
        r.dump = new File(root, name + ".nup"); r.work = new File(root, name + "-work");
        assert r.dump.createNewFile();
        Job j = Job.create(r, new File(root, "packs/" + name));
        j.o.optJSONObject("apk").put("version_code", 1);
        for (String step : Job.STEPS) j.step(step).put("state", "done");
        j.o.put("gpu_complete", true).put("gpu_app", 42L).put("gpu_recheck", true);
        j.state("done", null, null); j.save();
        return j;
    }
    static File keep(File dir) throws IOException {
        assert dir.mkdirs();
        return Files.writeString(new File(dir, "keep.txt").toPath(), "keep").toFile();
    }
    static File pack(Job j) throws IOException {
        File dir = j.pack(), marker = keep(dir);
        Files.writeString(new File(dir, "pack.tsv").toPath(), "format\\t1\\ntarget\\tandroid\\ntitle_id\\t" + j.titleId()
                + "\\nname\\tgame\\nversion\\t42\\nromfs\\tromfs\\nmodules\\tmain\\n");
        assert new File(dir, "main.patched.bin").createNewFile() && new File(dir, "main.android.key").createNewFile();
        assert j.publishedPack();
        return marker;
    }
    public static void main(String[] args) throws Exception {
        root = new File(args[0]);
        List<String> bad = new ArrayList<>();
        Job deleted = done("deleted");
        assert !appMade(new Check(), deleted.dump(), deleted.pack(), deleted.titleId());
        assert !"running".equals(deleted.state());
        // The only job is on absent storage. Keep it even when there is no next job to promote.
        Check wait = new Check();
        Job absent = done("absent");
        wait.away = absent.pack();
        List<String> justOne = List.of(absent.file.getPath());
        wait.storeQueue(justOne, null);
        assert !wait.startNext() && wait.started == null && PrepareLine.queued(wait).equals(justOne) && "done".equals(absent.state());
        wait.away = null;
        assert wait.startNext() && wait.started.next() == 0 && PrepareLine.queued(wait).isEmpty() : "mounted but missing";
        wait.storeQueue(List.of(), null);   // old queue with only paths and no saved request
        jobs.remove(absent.file.getPath());
        wait.storeQueue(justOne, null);
        wait.unmounted = true;
        assert !wait.startNext() && PrepareLine.queued(wait).equals(justOne) : "job and app storage both absent";
        wait.unmounted = false;
        assert !wait.startNext() && PrepareLine.queued(wait).equals(justOne) : "a job file that cannot be read now keeps its place";
        for (String name : List.of("pack", "temp", "computer", "both", "changed", "badPack", "badTemp", "lostLibrary", "ready", "current", "chain", "oldLibrary",
                "code", "adopted", "away", "unmounted", "jobAway", "cancelled", "missingKey", "missingModule", "folder", "completeButGone", "playable", "codeGone")) {
            Check c = new Check();
            Job j = done(name), later = done(name + "-later");
            // Jobs queued before report metadata was recorded have neither field.
            if (name.equals("both")) { j.o.remove("main_build"); j.o.remove("dlc_count"); }
            later.state("pending", null, null); later.step("identify").put("state", "pending");
            List<File> kept = new ArrayList<>();
            File temp = GpuCacheLease.cacheDirectory(root, j.titleId(), j.buildKey());
            boolean out = Set.of("away", "unmounted", "jobAway").contains(name);
            boolean intact = out || Set.of("ready", "current", "code", "chain", "oldLibrary", "lostLibrary", "playable").contains(name);
            if (intact || Set.of("temp", "computer", "badTemp", "missingKey", "missingModule").contains(name)) kept.add(pack(j));
            if (intact || Set.of("pack", "badPack").contains(name)) kept.add(keep(temp));
            if (Set.of("lostLibrary", "oldLibrary", "playable").contains(name)) assert new File(j.pack(), "missing-library").createNewFile();
            if (name.equals("playable")) assert new File(j.pack(), "playable").createNewFile();
            if (name.equals("codeGone")) j.codeOnly(true);
            if (name.equals("badPack")) {
                kept.add(keep(j.pack()));
                kept.add(Files.writeString(new File(j.pack(), "pack.tsv").toPath(), "keep").toFile());
            }
            if (name.equals("badTemp")) {
                assert temp.getParentFile().mkdirs();
                kept.add(Files.writeString(temp.toPath(), "keep").toFile());
            }
            boolean changed = Set.of("changed", "chain", "oldLibrary").contains(name);
            if (changed) j.o.optJSONObject("apk").put("dmsh_vk_chain", "old");
            if (Set.of("current", "completeButGone", "temp").contains(name)) {
                Files.createDirectories(temp.toPath());
                File receipt = ComputeProgress.file(c, temp, j.titleId());
                Files.writeString(receipt.toPath(), "1 0123456789abcdef 3 3 0");
                assert j.gpuCompleteFor(c);
                if (name.equals("temp")) assert receipt.delete() && temp.delete() && !j.gpuCompleteFor(c);
            }
            if (name.equals("computer")) assert !temp.exists() && !j.gpuCompleteFor(c);
            if (name.equals("missingKey")) assert new File(j.pack(), "main.android.key").delete();
            if (name.equals("missingModule")) assert new File(j.pack(), "main.patched.bin").delete();
            if (name.equals("folder")) kept.add(keep(j.pack()));
            if (name.equals("adopted") || name.equals("code")) {
                j.state("pending", null, null); j.step("pack").put("state", "pending");
                j.o.put("adopted", j.pack().getPath()).put("redo_code", true).put("shader_cache", "old").put("code_only", true);
                if (name.equals("code")) j.step("rewrite").put("state", "pending");
            }
            if (name.equals("away")) c.away = j.pack();
            if (name.equals("unmounted")) c.unmounted = true;
            if (name.equals("jobAway")) { c.away = j.file; jobs.remove(j.file.getPath()); }
            List<String> line = new ArrayList<>(List.of(later.file.getPath(), j.file.getPath()));
            assert PrepareQueue.first(line, j.file.getPath());
            j.automatic(!name.equals("pack"));
            if (name.equals("adopted")) j.o.put("own_pack", false);
            c.storeQueue(line, null);
            if (name.equals("cancelled")) {
                c.cancel(j.file.getPath());
                assert "done".equals(j.state()) && !j.gpuUserPaused() && PrepareLine.queued(c).equals(List.of(later.file.getPath()));
            }
            assert c.startNext();
            Job actual = c.started;
            if (out) {
                if (actual != later || !PrepareLine.queued(c).equals(List.of(j.file.getPath())) || !"done".equals(j.state())) bad.add(name + " lost its place");
                c.away = null; c.unmounted = false; j.save();
                if (!c.startNext() || c.started != j || j.next() != -1 || !PrepareLine.queued(c).isEmpty()) bad.add(name + " failed to resume");
            } else if (name.equals("cancelled")) {
                if (actual != later || !"done".equals(j.state())) bad.add(name + " started");
            } else if (Set.of("ready", "chain", "oldLibrary", "temp", "computer", "badTemp").contains(name)) {
                if (actual != j || actual.next() != -1 || actual.apkChanged() != changed) bad.add(name + " lost reuse");
                if (!changed && !actual.needsPublishedGpuPass(c)) bad.add(name + " not a driver pass");
            } else if (name.equals("current") || name.equals("playable")) {
                if (actual != later || !"done".equals(j.state())) bad.add("redid completed job");
            } else if (name.equals("code")) {
                if (actual != j || actual.next() != 1 || !actual.codeOnly() || !"old".equals(actual.o.optString("shader_cache"))) bad.add("lost kept shaders");
            } else if (!actual.file.equals(j.file) || actual.automatic() != j.automatic() || actual.next() != 0 || actual.codeOnly() || !actual.adopted().isEmpty()
                    || actual.o.has("gpu_complete") || actual.o.has("gpu_recheck") || actual.o.has("shader_cache")
                    || actual.o.has("redo_code") || actual.apkChanged() || actual.o.optJSONObject("apk").optInt("version_code") != 2
                    || actual.program() != 1 || actual.version() != 42 || !actual.tryAnyway() || !Objects.equals(j.buildKey(), actual.buildKey())
                    || actual.ownsPack() != j.ownsPack() || !actual.titleId().equals(j.titleId())
                    || !actual.work().equals(j.work()) || !actual.pack().equals(j.pack()) || !actual.dump().equals(j.dump()) || !PrepareLine.queued(c).equals(List.of(later.file.getPath())))
                bad.add(name + " started " + actual.titleId() + " at " + actual.next());
            for (File f : kept) assert Files.readString(f.toPath()).equals("keep");
            if (Set.of("pack", "adopted", "both", "badPack", "changed").contains(name)) {
                for (String step : Job.STEPS) if (!"pending".equals(actual.stepState(step))) bad.add("still done " + step);
                if (readJob(j.file.getPath()) != actual || !"running".equals(actual.state())) bad.add("no restart checkpoint " + name);
                if (name.equals("both")) {
                    assert !actual.o.has("main_build") && !actual.o.has("dlc_count");
                } else {
                    assert actual.o.optString("main_build").equals("0123456789abcdef") && actual.o.optInt("dlc_count") == 2;
                }
            }
        }
        // First setup and a short update both keep their source after a second interruption.
        for (String name : List.of("first", "Dread", "Prime4")) {
            Check c = new Check();
            Job j = done(name);
            String path = j.file.getPath();
            j.o.put("program", 0);
            if (!name.equals("first")) {
                pack(j);
                j.o.put("adopted", j.pack().getPath()).put("redo_code", true);
            }
            boolean old = name.equals("Dread");
            if (old) j.o.put("version", 43);
            j.state("pending", null, null);
            j.step("rewrite").put("state", "pending");
            j.step("pack").put("state", "pending");
            c.storeQueue(List.of(path), null);
            if (name.equals("Prime4")) jobs.put(path, null);   // unreadable checkpoint
            else jobs.remove(path);
            assert c.startNext() && c.started.next() == 0 && c.started.version() == (old ? 43 : 42);
            assert old ? c.started.adopted().isEmpty() : c.started == j;
            assert c.started.dump().equals(j.dump()) && c.started.pack().equals(j.pack());
            // A different game's checkpoint copied into this slot must never run.
            jobs.put(path, done(name + "-swapped"));
            Job recovered = c.readJob(PrepareLine.queued(c), path);
            assert recovered.dump().equals(j.dump()) && recovered.next() == 0 && recovered.version() == j.version();
            Job newer = new Job(j.file, new JSONObject());
            newer.o.putAll(j.o);
            newer.o.put("created", j.created() + 1);
            newer.save();
            assert c.readJob(PrepareLine.queued(c), path) == null;
            newer.o.put("created", j.created()).put("state", "done");
            assert c.readJob(PrepareLine.queued(c), path) == newer : "completion before queue cleanup";
            newer.o.put("pack", new File(root, "other").getPath());
            assert c.readJob(PrepareLine.queued(c), path) == null;
            c.storeQueue(List.of(), null);
        }
        assert bad.isEmpty() : bad;
    }
}
''', OD / 'PrepareQueue.java', MAIN / 'Streams.java')

    def test_failed_writes(self):
        s = (OD / 'PackService.java').read_text()
        j = (OD / 'Job.java').read_text()
        # The real writers fail opening their .tmp files. Both previous checkpoints must remain readable.
        self.run_java('''
import java.nio.charset.StandardCharsets;
class Check {
    static final int START_NOT_STICKY = 2, STOP_FOREGROUND_REMOVE = 1, STOP_FOREGROUND_DETACH = 2, NOTE = 1;
    static final String TAG = "";
    static File root;
    static class SystemClock { static long elapsedRealtime() { return 3000; } }
    static class Log { static void e(Object... args) {} static void w(Object... args) {} }
    static class R { static class string { static int err_could_not_save_job; } }
    static class Tx { static String s(int key, Object... detail) { return "write failed " + detail[0]; } }
    static class Toast {
        static int LENGTH_LONG, shown;
        static Toast makeText(Object... args) { return new Toast(); } void show() { shown++; }
    }
    static class Job {
        File file = new File(root, "job.json");
        int progress;
        String state = "running", detail = "", reason = "";
        void state(String s, String why, String error) { state = s; reason = why; }
        String state() { return state; }
        String reason() { return reason; }
        void reasonDetail(String s) { detail = s; }
        static void rememberCompleted(Check c, Job j) { c.receipt = j; }
        static File remembered(Check c) { return null; }
        static void remember(Check c, File f) {}
        static class JSONException extends RuntimeException {}
        Job o = this;
        String json() { return toString(1); }
        void put(String k, long v) {}
        String toString(int n) { return queuedJob ? state + "-" + progress : "" + progress; }
        boolean queuedJob;
        File pack() { return root; }
        String adopted() { return ""; }
        int next() { return 0; }
        Job forTurn(boolean library) { throw new AssertionError("full job already pending"); }
        boolean apkChanged() { return false; }
        boolean needsPublishedGpuPass(Check c) { return false; }
        void resumeGpuByUser() {} void endedAll() {}
        void notAnotherApps(File f, Job o) {}
        void saveProgress(Check c, boolean force) throws IOException { save(); }
        ''' + part(j, 'synchronized void save()', 'synchronized String json()') + '''
    }
    static Job readJob(List<String> line, String path) { return readJob(path); }
    static Job readJob(String path) {
        Job j = new Job();
        try {
            String text = Files.readString(Path.of(path));
            int pos = text.indexOf('-');
            if (pos >= 0) {
                j.queuedJob = true; j.file = new File(path);
                j.state = text.substring(0, pos);
            }
            j.progress = Integer.parseInt(text.substring(pos + 1));
            return j;
        }
        catch (IOException e) { return null; }
    }
    static class Thread {
        static Thread current;
        static Thread currentThread() { return current; }
        boolean started;
        void start() { started = true; }
        boolean isAlive() { return started; }
    }
    Job job = new Job();
    Thread worker;
    Check main = this, nm = this, recheckReply, dropReply;
    String stopReason;
    Runnable inJob;
    boolean shuttingDown;
    int runs, next;
    long lastSave;
    List<String> messages = new ArrayList<>();
    List<String> programs = new ArrayList<>();
    void post(Runnable r) { r.run(); }
    void send(int n, Object o) {}
    void stopSelf(int... id) {} void leaveJob() {} void stopForeground(int n) {}
    static class Process { static int myPid() { return 1; } static void killProcess(int id) {} }
    static class ChargingPrepare { static void schedule(Check c) { c.scheduled = true; } }
    final Object lock = new Object();
    Check engine = this;
    boolean scheduled, inTool;
    Runnable timeout;
    void postDelayed(Runnable r, long delay) { timeout = r; }
    void stepLog(Job j, String s) {} String readings() { return ""; }
    void stopDecoder() {} void interrupt() {}
    ''' + part(s, 'private void requestStop(', 'private void battery(Intent') + part(s, 'private boolean holdForCharge(', 'private static boolean canCharge(').replace('@Override ', '').replace('android.os.Build.VERSION.SDK_INT', '35') + '''
    boolean startForeground(Job j) { return true; }
    static class AppStorage { static boolean away(Check c, File f) { return false; } }
    File getExternalFilesDir(String type) { return root; }
    int restartWithQueue() { return 1; }
    void prepareWorker(Job j, boolean user, boolean receipt, Check reply) { runs++; worker = new Thread(); }
    boolean startNext() { next++; return true; }
    void policy() {} void settleKept(Job j) {}
    void publish(Job j, boolean force) { messages.add(note(j)); }
    String note(Job j) { return j == null ? "unavailable" : j.state + "-" + j.progress; }
    void notify(int id, String text) { messages.add(text); }
    static class PrepareLine {
        static File queueFile(Check c) { return new File(root, "queue"); }
        static boolean awaitingCharge(Check c) {
            try { return PrepareQueue.read(queueFile(c)).charging; }
            catch (IOException e) { return false; }
        }
        static String active(Check c) { return c.job.file.getPath(); }
        static List<String> queued(Check c) { return c.last ? new ArrayList<>() : new ArrayList<>(List.of(new File(root, "waiting").getPath())); }
    }
    Job receipt;
    boolean last;
    ''' + part(s, 'private boolean storeQueue(', 'private static Job readJob(').replace('android.widget.Toast', 'Toast') + '''
    ''' + part(s, 'private boolean startNext()', '// A waiting queue').replace('startNext()', 'promoteNext()') + '''
    ''' + part(s, '// ---- State out:', 'private void publish(').replace('android.widget.Toast', 'Toast') + '''
    ''' + part(s, 'private void finished(Thread completed)', '/** Ends this process').replace('android.os.ResultReceiver', 'Check').replace('android.os.Build.VERSION.SDK_INT', '35') + '''
    int activate() {
        class Intent { boolean hasExtra(String name) { return false; } }
        Intent intent = new Intent(); String EXTRA_RESUME_REPLY = "reply";
        String path = job.file.getPath();
        boolean receiptOnly = false, manual = true, died = false;
        Job j = job;
        int startId = 1;
        List<String> waiting = PrepareLine.queued(this);
        Check reply = null;
        ''' + part(s, 'if (!startForeground(receiptOnly ? null : j))', '/** Answer a foreground start') + '''
    public static void main(String[] args) throws Exception {
        root = new File(args[0]);
        List<String> bad = new ArrayList<>();
        Check a = new Check();
        a.job.progress = 2; a.job.save();
        assert a.storeQueue(PrepareLine.queued(a), PrepareLine.active(a));
        assert new File(root, "job.json.tmp").mkdir();
        for (boolean forced : new boolean[]{true, false}) {
            Check c = new Check(); c.job.progress = 9;
            c.worker = new Thread();
            Thread.current = forced ? c.worker : new Thread();
            Toast.shown = 0;
            boolean continued = false;
            try {
                c.save(c.job, forced);
                continued = forced || c.stopReason == null;
            } catch (RuntimeException e) { if (!forced || c.stopReason == null) throw e; }
            c.finished(c.worker);
            if (continued || c.next != 0 || c.messages.contains("running-9") || !c.messages.contains("paused-2") || Toast.shown == 0)
                bad.add("checkpoint " + forced + " continued=" + continued + " next=" + c.next + " published=" + c.messages);
            assert Files.readString(c.job.file.toPath()).equals("2");
        }
        // A service timeout and a tool that ignored the stop both update the notification directly.
        for (boolean limit : new boolean[]{true, false}) {
            Check c = new Check(); c.job.progress = 9;
            c.worker = new Thread(); c.worker.start();
            Thread.current = new Thread();
            if (limit) c.onTimeout(1, 0);
            else { c.requestStop("user"); c.timeout.run(); }
            if (!c.messages.contains("unavailable") || c.messages.contains("paused-9") || c.scheduled)
                bad.add("timeout " + limit + " published=" + c.messages + " scheduled=" + c.scheduled);
        }
        // The volume disappears before the pause can reopen the last checkpoint. No figures from unsaved memory.
        Check gone = new Check(); gone.worker = Thread.current = new Thread();
        gone.job.progress = 9; gone.job.file = new File(root, "away");
        assert new File(root, "away.tmp").mkdir();
        Toast.shown = 0;
        try { gone.save(gone.job, true); } catch (RuntimeException e) { if (gone.stopReason == null) throw e; }
        gone.finished(gone.worker);
        if (gone.messages.contains("paused-9") || gone.messages.contains("running-9") || !gone.messages.contains("unavailable") || Toast.shown == 0)
            bad.add("unreadable checkpoint published=" + gone.messages);
        assert new File(root, "queue.tmp").mkdir();
        List<String> before = PrepareQueue.read(PrepareLine.queueFile(a));
        Toast.shown = 0;
        int mode = a.activate();
        if (a.runs > 0 || mode != START_NOT_STICKY || Toast.shown == 0 || !a.messages.contains("paused-2"))
            bad.add("queue started " + a.runs + " published=" + a.messages);
        Check busy = new Check();
        busy.worker = new Thread();
        busy.job.progress = 9;
        assert !busy.storeQueue(PrepareLine.queued(busy), PrepareLine.active(busy));
        busy.finished(busy.worker);
        if (busy.next != 0 || !busy.messages.contains("paused-2")) bad.add("lost active job");

        assert PrepareQueue.read(PrepareLine.queueFile(a)).equals(before);
        assert new File(root, "job.json.tmp").delete();
        // Queue promotion records running before it replaces the queue. A failed replacement cannot leave a phantom running job.
        Check promote = new Check();
        String path = PrepareLine.queued(promote).get(0);
        Files.writeString(Path.of(path), "pending-2");
        if (promote.promoteNext() || promote.runs > 0 || !Files.readString(Path.of(path)).equals("paused-2")
                || !promote.messages.contains("paused-2")) bad.add("queued job " + Files.readString(Path.of(path)) + " " + promote.messages);
        assert PrepareQueue.read(PrepareLine.queueFile(a)).equals(before);
        assert new File(root, "queue.tmp").delete();
        // A tool can run out of space while the smaller job and queue records still fit.
        Check full = new Check();
        full.job.progress = 2;
        full.job.state("paused", "storage", null);
        full.save(full.job, true);
        full.finished();
        assert full.next == 0 && full.messages.contains("paused-2") && !full.scheduled;
        assert PrepareQueue.read(PrepareLine.queueFile(a)).equals(List.of("", path));
        Check ok = new Check();
        assert ok.activate() == 1 && ok.runs == 1;
        ok.job.progress = 3; ok.save(ok.job, true);
        assert ok.messages.contains("running-3") && Files.readString(ok.job.file.toPath()).equals("3");
        ok.onTimeout(1, 0);
        assert ok.messages.contains("paused-3") && ok.scheduled;
        Check last = new Check();
        last.last = true;
        last.job.state = "done";
        last.finished();
        assert last.receipt == last.job && last.next == 0 && PrepareQueue.read(PrepareLine.queueFile(last)).equals(List.of(""));
        assert bad.isEmpty() : bad;
    }
}
''', OD / 'PackPolicy.java', OD / 'PrepareQueue.java', MAIN / 'Streams.java')


if __name__ == '__main__':
    unittest.main()
