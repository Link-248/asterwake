import os
import struct
from pathlib import Path
import subprocess
import tempfile
import unittest
import launcher_src
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


ROOT = Path(__file__).resolve().parents[2]
HOST = ROOT / 'runtime'

def output_fixture(root, marker):
    data = bytearray(80)
    data[:4] = bytes.fromhex('91688619')
    data[0x44] = len(data)
    data[-1] = marker
    h = 0xcbf29ce484222325
    for b in data:
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    name = f'{h:016x}.glslc'
    (root / name).write_bytes(data)
    return name


class CaptureRecorder(unittest.TestCase):
    def test_compiler_result_is_published_by_content(self):
        source = r'''
#include "services/hle_glslc.c"
#include <assert.h>
static uint8_t result;
static uint8_t compile(void *obj) { return result; }
void *guest_sym(const char *name) { assert(!strcmp(name, "glslcCompile")); return compile; }
__thread dm_guest_local_memory dm_guest_local;
static dm_guest_span spans[4];
static int mutate;
int dm_guest_copy_checked(uint64_t addr, void *dst, size_t n, int write, const dm_guest_local_memory *t) {
    assert(!write && t->caller_sp);
    for (int i = 0; i < 4; i++)
        if (addr == spans[i].base && n <= spans[i].size) {
            memcpy(dst, (void *)addr, n);
            if (i == 3 && n == spans[i].size) {
                if (mutate == 1) ((uint8_t *)addr)[4] ^= 1;
                if (mutate == 2) ((uint32_t *)dst)[0x44 / 4] += 4;
            }
            return 0;
        }
    return -1;
}
int main(int argc, char **argv) {
    if (argc == 1) { result = 1; assert(h_glslc_Compile(NULL)); return 0; }
    uint8_t status[16] = {0};
    uint32_t blob[20] = {0x19866891};
    blob[0x44 / 4] = sizeof blob;
    const void *pair[] = {status, blob};
    const void **obj = pair;
    spans[0] = (dm_guest_span){(uintptr_t)&obj, sizeof obj};
    spans[1] = (dm_guest_span){(uintptr_t)pair, sizeof pair};
    spans[2] = (dm_guest_span){(uintptr_t)status, sizeof status};
    spans[3] = (dm_guest_span){(uintptr_t)blob, sizeof blob};
    status[12] = 1;
    assert(!h_glslc_Compile(&obj));          // failed call with stale results
    result = 1;
    status[13] = 1;
    assert(h_glslc_Compile(&obj));           // allocation error
    status[13] = 0;
    if (!strcmp(argv[1], "invalid")) {
        blob[0] = 0;
        h_glslc_Compile(&obj);
        blob[0] = 0x19866891;
        blob[0x44 / 4] = 12;
        h_glslc_Compile(&obj);
        blob[0x44 / 4] = sizeof blob + 4;
        h_glslc_Compile(&obj);
        blob[0x44 / 4] = sizeof blob;
        mutate = 2;
        h_glslc_Compile(&obj);               // header changed before snapshot
        mutate = 0;
        for (int i = 0; i < 4; i++) {
            size_t old = spans[i].size;
            spans[i].size = 0;
            h_glslc_Compile(&obj);
            spans[i].size = old;
        }
    } else {
        mutate = 1;
        assert(h_glslc_Compile(&obj));
        blob[1] = 0;
        assert(h_glslc_Compile(&obj));
    }
    if (argc > 2) {   // a program of two stages, saved once
        const void *ctl[] = {"CTL1", "CONTROL2"}, *code[] = {"code", "codecode"};
        uint32_t nctl[] = {4, 8}, ncode[] = {4, 8};
        for (int i = 0; i < 2; i++) dm_glslc_save_program(2, ctl, nctl, code, ncode);
        dm_glslc_save_program(0, ctl, nctl, code, ncode);
        dm_glslc_save_program(7, ctl, nctl, code, ncode);
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            src, exe, outputs = work / 'capture.c', work / 'capture', work / 'outputs'
            src.write_text(source)
            subprocess.run(['clang', '-Wall', '-Werror', *INCLUDES, '-I', HOST,
                            '-I', HOST / 'tests/memory_profile', src, '-o', exe], check=True)
            env = dict(os.environ)
            env.pop('DM_GLSLC_CAPTURE', None)
            subprocess.run([exe], env=env, check=True)
            env['DM_GLSLC_CAPTURE'] = str(outputs)
            subprocess.run([exe, 'invalid'], env=env, check=True)
            self.assertEqual(list(outputs.iterdir()), [])
            blob = bytearray(80)
            blob[:4] = bytes.fromhex('91688619')
            blob[0x44] = len(blob)
            h = 0xcbf29ce484222325
            for b in blob:
                h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
            expected = outputs / f'{h:016x}.glslc'
            expected.write_bytes(bytes(len(blob)))
            subprocess.run([exe, 'valid'], env=env, check=True)
            self.assertEqual(list(outputs.iterdir()), [expected])
            self.assertEqual(expected.read_bytes(), blob)
            subprocess.run([exe, 'valid', 'program'], env=env, check=True)
            program, = set(outputs.iterdir()) - {expected}
            data = program.read_bytes()
            self.assertEqual(data[:0x20], bytes.fromhex('91688619') + b'NVNP' + struct.pack('<6I', 2, 4, 4, 8, 8, 0)[:24])
            self.assertEqual(struct.unpack_from('<I', data, 0x44), (len(data),))
            self.assertEqual(data[0x48:], b'CTL1codeCONTROL2codecode')
            h = 0xcbf29ce484222325
            for b in data: h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
            self.assertEqual(program.name, f'{h:016x}.glslc')


class CaptureInputs(unittest.TestCase):
    def test_capture_sources_belong_to_this_version(self):
        from prepare.tests.test_android_discovery import module
        service = (launcher_src.APP / 'ondevice/java/dev/nxnative/android/PackService.java').read_text()
        gpu = (launcher_src.APP / 'ondevice/java/dev/nxnative/android/GpuPrepareService.java').read_text()
        boot = gpu[gpu.index('    private void startCapture('):gpu.index('    /** Only atomically')]
        start = service.index('    private List<String> prepareGlslc(')
        end = service.index('\n    }', service.index('    static java.util.Set<String> glslcFiles(', start))
        methods = service[start:end + 6]
        profile = (launcher_src.APP / 'main/java/dev/nxnative/android/Profile.java').read_text()
        start = profile.index('    static String buildKey(')
        identity = profile[start:profile.index('\n    static String dumpKey(', start)]
        probe = r'''
import java.io.*;
import java.nio.*;
import java.nio.channels.*;
import java.nio.file.*;
import java.nio.charset.*;
import java.util.*;
import java.util.regex.*;
class Probe {
METHOD
    static File root;
    File getNoBackupFilesDir() { return root; }
    File getCacheDir() { return root; }
    String stopReason, autoReason;
    static class Main { void post(Runnable r) { r.run(); } }
    Main main = new Main();
    void policy() {}
    boolean gameNeedsGpu(Job j, File scope) { return false; }
    void stepLog(Job j, String msg) {}
    static class GpuCacheLease { static File scope(File d, String t, String k) { return d; } }
    static class Bundle extends HashMap<String,String> {
        void putString(String k, String v) { put(k, v); }
        String getString(String k) { return get(k); }
    }
    static class SystemClock { static long now; static long elapsedRealtime() { return now; } }
    static class Nup { static class Ref { String path; } static Ref parse(String r) { return null; } }
    static class PickedNup {
        static boolean is(GpuPrepareService s, String p) { throw new AssertionError(); }
        static int detachedFd(GpuPrepareService s, File f) { throw new AssertionError(); }
    }
    static class PickedPath { static String forHost(String r, File f, int fd) { throw new AssertionError(); } }
    static class GpuDriver {
        static void applyChecked(String id, List<String> env) { env.add("DM_VK_DRIVER=checked"); }
    }
    static class GameHost { static void load(String t) {} static String configure(String t, String m, String b, File surveyed) { return null; } }
    static class Native {
        static int boots;
        static File capture;
        static boolean prepared;
        static int start() { if (!prepared) return -1; prepared = false; boots++; return 0; }
        static int prepareStart(String[] args, String[] env, String log, String cwd) throws IOException {
            prepared = true;
            assert List.of(env).contains("DM_VK_DRIVER=checked");
            assert Arrays.equals(args, new String[]{"nxhost", root.getPath()});
            assert new File(cwd).equals(new File(root, "glslc-boot"));
            assert new File(cwd, "save").isDirectory() && new File(cwd, "temp").isDirectory();
            assert List.of(env).containsAll(List.of("DM_SAVE=" + new File(cwd, "save"), "HOME=" + cwd,
                    "DM_ROOT=" + cwd, "DM_TEMP=" + new File(cwd, "temp"), "DM_GLSLC_CAPTURE=" + capture,
                    "DM_ROMFS=" + new File(root, "base/romfs"), "DM_NPDM_CORES=0x7", "DM_NPDM_STACK=33554432"));
            return 0;
        }
    }
    static class GpuPrepareService {
        private void driver(String title) {}
        BOOT
        WATCH
        RESULT
        static Result run(Probe p, Bundle req, java.util.function.BooleanSupplier cancelled,
                          java.util.function.Supplier<Result> poll) throws IOException {
            assert !cancelled.getAsBoolean() && poll.get() == null;
            new GpuPrepareService().startCapture(req, req.getString("title"));
            assert !new File(Native.capture, "0000000000000000.glslc.aBcD12").exists();
            for (String file : wanted) Files.copy(root.toPath().resolve(file), Native.capture.toPath().resolve(file),
                    StandardCopyOption.REPLACE_EXISTING);
            Result result = poll.get();
            if (result == null) { SystemClock.now += CaptureWatch.IDLE_MS; result = poll.get(); }   // a discovery waits until nothing new comes
            Job.deleteTree(new File(req.getString("scratch")));
            return result;
        }
    }
    static Set<String> wanted;
    static class Job {
        File dump() { return root; }
        File pack() { return root; }
        File dir() { return root; }
        boolean tryAnyway() { return false; }
        static void deleteTree(File f) {
            File[] children = f.listFiles();
            if (children != null) for (File child : children) deleteTree(child);
            f.delete();
        }
        String titleId() { return "0100000000000000"; }
        long version() { return 9; }
        String key;   // set: a game without a bundled profile
        String buildKey() { return key; }
        int program() { return 0; }
        Profile profile() { Profile p = new Profile(); p.gamesDir = new File(root, "titles"); return p; }
    }
    static class Profile { File gamesDir; IDENTITY }
    static class PackNative { static File repo() { return root; } }
    static class DumpLayout {
        static Found input = new Found();
        static Found find(File dump) { return input; }
        static Found find(File dump, boolean any, int program) { return input; }
        static String programRomfs(File dump, int program) { throw new AssertionError(); }
        static File dir(File dump, long v) { return new File(dump, "selected-version"); }
        static List<String> npdmEnv(File dump, int program, long v) { assert v == 9; return List.of("DM_NPDM_CORES=0x7", "DM_NPDM_STACK=33554432"); }
        static class Found {
            long version = 9, build = 9;
            String titleId = "0100000000000000", error;
            Map<String,String> buildIds = new HashMap<>();
        }
    }
    public static void main(String[] args) throws Exception {
        File map = new File(args[0]);
        Set<String> files = glslcFiles(map, 9);
        if (args.length == 1) { System.out.print(String.join(" ", new TreeSet<>(files))); return; }
        root = new File(args[1]);
        Job j = new Job();
        DumpLayout.Found input = DumpLayout.input;
        input.buildIds.put("main", "a".repeat(32));
        input.buildIds.put("sdk", "b".repeat(32));
        String key = Profile.buildKey(j.version(), input.buildIds);
        Path cap = root.toPath().resolve("glslc").resolve(j.titleId()).resolve(key).resolve("glslc_capture");
        Path packaged = root.toPath().resolve("titles").resolve(j.titleId()).resolve("shader_map.tsv");
        Files.createDirectories(packaged.getParent());
        Probe worker = new Probe();
        String romfs = new File(root, "base/romfs").getPath();
        Files.writeString(packaged, "");
        assert worker.prepareGlslc(j, romfs) == null;
        Files.copy(map.toPath(), packaged, StandardCopyOption.REPLACE_EXISTING);
        assert worker.prepareGlslc(j, romfs) == null; // an export and a longer import do not qualify
        Files.writeString(new File(root, "nro.tsv").toPath(), "nro1\tregistered\n");
        Files.writeString(packaged.resolveSibling("game.tsv"), "modules\tmain sdk\n");
        for (String m : List.of("main", "sdk"))
            Files.writeString(new File(root, m + ".fixups.tsv").toPath(), "# BUILD_ID\t" + input.buildIds.get(m) + "\n");
        wanted = files;
        Native.capture = cap.toFile();
        Files.createDirectories(cap);
        List<String> names = new ArrayList<>(new TreeSet<>(files));
        Path supplied = root.toPath().resolve("selected-version/glslc_capture");
        Files.createDirectories(supplied);
        Files.createFile(supplied.resolve("0000000000000000.glslc"));
        Files.createFile(cap.resolve("0000000000000000.glslc"));
        List<String> suppliedPaths = names.stream().map(n -> supplied.resolve(n).toString()).toList();
        List<String> capturedPaths = names.stream().map(n -> cap.resolve(n).toString()).toList();
        for (String name : names) Files.copy(root.toPath().resolve(name), supplied.resolve(name));
        assert suppliedPaths.equals(worker.prepareGlslc(j, romfs)) && Native.boots == 0;
        Files.delete(supplied.resolve(names.get(0)));
        Files.copy(root.toPath().resolve(names.get(0)), cap.resolve(names.get(0)));
        assert capturedPaths.equals(worker.prepareGlslc(j, romfs)) && Native.boots == 0;
        Files.move(supplied.resolve(names.get(1)), cap.resolve(names.get(0)), StandardCopyOption.REPLACE_EXISTING);
        wanted = Set.of(names.get(0)); // the private file has the right size and a different hash
        Files.createFile(cap.resolve("0000000000000000.glslc.aBcD12"));
        Files.createFile(cap.resolve("keep.glslc.aBcD12"));
        assert capturedPaths.equals(worker.prepareGlslc(j, romfs));
        assert Files.exists(cap.resolve("keep.glslc.aBcD12"));
        assert Native.boots == 1 && !new File(root, "glslc-boot").exists();
        assert capturedPaths.equals(worker.prepareGlslc(j, romfs)) && Native.boots == 1;
        input.buildIds.put("sdk", "c".repeat(32));
        try { worker.prepareGlslc(j, romfs); throw new AssertionError("booted stale code"); }
        catch (IOException e) { assert e.getMessage().contains("Rewritten sdk"); }
        assert Native.boots == 1;

        // Without a bundled profile: no list of outputs, whatever the start compiles is taken, and nothing here stops the preparation
        input.buildIds.put("sdk", "b".repeat(32));
        j.key = key;
        Files.delete(packaged);
        Job.deleteTree(cap.toFile());
        assert worker.prepareGlslc(j, romfs) == null && Native.boots == 1; // no module defines the compiler
        Files.copy(root.toPath().resolve("definer.bin"), root.toPath().resolve("subsdk0.patched.bin"));
        wanted = Set.of();
        assert worker.prepareGlslc(j, romfs) == null && Native.boots == 2; // a start that compiles nothing
        wanted = files;
        assert capturedPaths.equals(worker.prepareGlslc(j, romfs)) && Native.boots == 3;
        assert capturedPaths.equals(worker.prepareGlslc(j, romfs)) && Native.boots == 3; // kept
        Job.deleteTree(cap.toFile());
        input.error = "unreadable";
        assert worker.prepareGlslc(j, romfs) == null && Native.boots == 3;
        input.error = null;
        Files.write(root.toPath().resolve("subsdk0.patched.bin"), new byte[8]);
        assert worker.prepareGlslc(j, romfs) == null && Native.boots == 3; // a damaged module
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'Probe.java'
            watch = gpu[gpu.index('    static final class CaptureWatch'):gpu.index('    @Override public IBinder')]
            result = gpu[gpu.index('    static final class Result'):gpu.index('    static Result run(')]
            src.write_text(probe.replace('METHOD', methods).replace('IDENTITY', identity)
                           .replace('BOOT', boot).replace('WATCH', watch).replace('RESULT', result))
            subprocess.run(['javac', '-d', tmp, src], check=True)
            table = Path(tmp) / 'shader_map.tsv'

            def captures(*rows):
                table.write_text(''.join(f'vs.bin\t0\tvertex\t0000000000000001\t{r}\n' for r in rows))
                return subprocess.check_output(['java', '-cp', tmp, 'Probe', table], text=True).split()

            a, b = sorted(output_fixture(Path(tmp), i) for i in (1, 2))
            self.assertEqual(captures(f'/{a}#GLSLC@0x0', f'/v8/glslc_capture/{b}#GLSLC@0x0'), [])
            self.assertEqual(captures(f'/glslc_capture/{a}#GLSLC@0x0#var',
                                      f'/glslc_capture/{a}#GLSLC@0x0',
                                      f'/v9/glslc_capture/{b}#GLSLC@0x0'), [a, b])
            (Path(tmp) / 'main.patched.bin').write_bytes(module('main', ['glslcCompileEx'], ['glslcCompile'])[0x100:])
            (Path(tmp) / 'nro1.patched.bin').write_bytes(module('nro1', ['glslcCompile'])[0x100:])
            (Path(tmp) / 'definer.bin').write_bytes(module('subsdk0', [], ['glslcCompile'])[0x100:])
            subprocess.run(['java', '-ea', '-cp', tmp, 'Probe', table, tmp], check=True)


class CaptureBoot(unittest.TestCase):
    def test_limits_and_play_end_the_bound_process(self):
        from app.tests.test_android_gpu_prepare import HARNESS, SERVICE, client_source
        gpu = SERVICE.read_text()
        client = client_source(gpu)
        watch = gpu[gpu.index('    static final class CaptureWatch'):gpu.index('    @Override public IBinder')]
        scenarios = r'''
class Boot extends GpuPrepareService {
    Context process = new Context();
    AtomicBoolean play = new AtomicBoolean();
    AtomicLong clock = new AtomicLong(), observed = new AtomicLong(-1);
    File output;
    FutureTask<Result> run;

    static String required;
    File scratch;
    Boot(File root, String scenario) throws Exception {
        output = new File(root, scenario);
        assert output.mkdir();
        CaptureWatch watch = new CaptureWatch(output, Set.of(required), 0);
        Bundle request = new Bundle();
        request.putString("capture", output.getPath());
        scratch = new File(output, "scratch");
        assert scratch.mkdir();
        request.putString("scratch", scratch.getPath());
        run = new FutureTask<>(() -> run(process, request, play::get, () -> {
            long now = clock.get();
            Result r = watch.poll(now);
            observed.set(now);
            return r;
        }));
        new Thread(run).start();
        await(process.binder.requested);
        tick(0);
    }
    void tick(long ms) throws Exception {
        clock.set(ms);
        long end = System.nanoTime() + TimeUnit.SECONDS.toNanos(2);
        while (observed.get() != ms && System.nanoTime() < end) Thread.sleep(2);
        assert observed.get() == ms;
    }
    Result exit() throws Exception {
        await(process.binder.stop);
        await(process.unbound);
        assert !run.isDone();
        process.binder.die();
        return run.get(2, TimeUnit.SECONDS);
    }
    public static void main(String[] args) throws Exception {
        File root = new File(args[0]);
        required = args[1];
        Boot idle = new Boot(root, "idle");
        assert new File(idle.output, "required.glslc.partial").createNewFile();
        Files.write(new File(idle.output, required).toPath(), new byte[80]);
        idle.tick(CaptureWatch.IDLE_MS - 1);
        assert idle.process.binder.stop.getCount() == 1;
        idle.tick(CaptureWatch.IDLE_MS);
        assert idle.exit().message.contains("no new compiler output");

        Boot active = new Boot(root, "active");
        for (int ms = 30_000; ms <= CaptureWatch.MAX_MS; ms += 30_000) {
            String other = args[1 + ms / 30_000];
            if (other.equals(required)) other = args[5];
            Files.copy(new File(root, other).toPath(), new File(active.output, other).toPath());
            active.tick(ms);
            if (ms < CaptureWatch.MAX_MS) assert active.process.binder.stop.getCount() == 1;
        }
        assert active.exit().message.contains("time limit");

        // without a list of what is to come: whole only when this start brought something, and then nothing more
        File found = new File(root, "found");
        assert found.mkdir();
        Files.copy(new File(root, args[1]).toPath(), new File(found, args[1]).toPath());
        assert !new CaptureWatch(found, null, 0).poll(CaptureWatch.IDLE_MS).complete;
        CaptureWatch one = new CaptureWatch(found, null, 0), late = new CaptureWatch(found, null, 0);
        Files.copy(new File(root, args[2]).toPath(), new File(found, args[2]).toPath());
        assert one.poll(1000) == null && one.poll(1000 + CaptureWatch.IDLE_MS).complete;
        assert !late.poll(CaptureWatch.MAX_MS).complete;

        Boot preempt = new Boot(root, "preempt");
        preempt.play.set(true);
        await(preempt.process.binder.stop);
        preempt.play.set(false);
        File tmp = new File(preempt.output, required + ".abCD12");
        assert tmp.createNewFile() && preempt.scratch.isDirectory();
        assert preempt.run.get(3, TimeUnit.SECONDS).cancelled;
        assert TestProcess.kills == 1 && !preempt.scratch.exists() && !tmp.exists();

        Boot complete = new Boot(root, "complete");
        Files.copy(new File(root, required).toPath(), new File(complete.output, required).toPath());
        assert complete.exit().complete;

        Boot crash = new Boot(root, "crash");
        crash.process.binder.die();
        Result failed = crash.run.get(2, TimeUnit.SECONDS);
        assert !failed.complete && !failed.cancelled;

        Boot stalled = new Boot(root, "stalled");
        TestProcess.confirmKill = false;
        stalled.tick(CaptureWatch.MAX_MS);
        assert !stalled.run.get(3, TimeUnit.SECONDS).complete && stalled.scratch.isDirectory();
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'GpuPrepareService.java'
            src.write_text(HARNESS.replace('METHOD', watch + client) + scenarios)
            subprocess.run(['javac', '-d', tmp, src], check=True)
            names = [output_fixture(Path(tmp), i) for i in range(5)]
            subprocess.run(['java', '-ea', '-cp', tmp, 'Boot', tmp, *names], check=True, timeout=20)


if __name__ == '__main__':
    unittest.main()
