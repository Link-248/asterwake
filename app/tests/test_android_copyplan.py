"""The launcher's Copy into the app (CopyPlan.java with app/src/jvmtest's CopyPlanJvmTest; GameCopy does the copying on the phone): where a copy goes,
which provider names are refused, and the free-space check. The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android/CopyPlan.java'
PACE = SRC.with_name('Pace.java')
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/CopyPlanJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class CopyPlanJvm(unittest.TestCase):
    def test_tree_retry_and_stop(self):
        # Count pacing calls without depending on the speed of the test volume.
        with tempfile.TemporaryDirectory() as d:
            probe = Path(d) / 'Probe.java'
            probe.write_text('''
package dev.nxnative.android;
import java.io.*;
import java.nio.file.Files;
import java.util.*;
class Pace {
    static int runs;
    static long bytes;
    Pace() { runs++; }
    void did(long n) { bytes += n; }
}
class Probe {
    static Set<byte[]> buffers = new HashSet<>();
    static byte[] data = {1, 2, 3};
    static InputStream shortStream() {
        return new ByteArrayInputStream(data) {
            boolean sent;
            public int read(byte[] b, int off, int len) {
                buffers.add(b);
                if (sent) return -1;
                sent = true;
                return super.read(b, off, 1);
            }
        };
    }
    public static void main(String[] args) throws IOException {
        List<String> faults = new ArrayList<>();
        File root = new File(args[0]);
        CopyPlan plan = new CopyPlan();
        for (int i = 0; i < 2; i++) {
            File out = new File(root, "part" + i);
            plan.copy(Probe::shortStream, out, data.length, true, () -> false, n -> {});
            assert Arrays.equals(data, Files.readAllBytes(out.toPath()));
        }
        if (Pace.runs != 1 || buffers.size() != 1 || Pace.bytes != 12)
            faults.add(Pace.runs + " pacing windows, " + buffers.size() + " data buffers, " + Pace.bytes + "/12 stream bytes counted");
        File partial = new File(root, "partial");
        long have = 8L << 20;
        try (RandomAccessFile f = new RandomAccessFile(partial, "rw")) { f.setLength(have); }
        long[] skipped = {0};
        try {
            plan.copy(() -> new InputStream() {
                public long skip(long n) { skipped[0] += n; return n; }
                public int read() { return -1; }
            }, partial, have + 1, true, () -> skipped[0] > 0, n -> {});
            faults.add("resumed after Stop");
        } catch (IOException e) { assert "stopped".equals(e.getMessage()); }
        if (skipped[0] > (1 << 20)) faults.add("skipped " + skipped[0] + " bytes before checking Stop");
        assert partial.length() == have;
        try {
            plan.copy(Probe::shortStream, partial, have, true, () -> true, n -> {});
            faults.add("accepted full part after Stop");
        } catch (IOException e) { assert "stopped".equals(e.getMessage()); }
        File source = new File(root, "source");
        try (RandomAccessFile f = new RandomAccessFile(source, "rw")) { f.seek(have); f.write(7); }
        long before = Pace.bytes;
        boolean[] stop = {false};
        try {
            plan.copy(() -> new FileInputStream(source), partial, have + 1, true, () -> stop[0], n -> stop[0] = partial.length() > have);
            faults.add("accepted last write after Stop");
        } catch (IOException e) { assert "stopped".equals(e.getMessage()); }
        assert Pace.bytes == before + 1 : "a real file seek counted as a read";
        try (RandomAccessFile f = new RandomAccessFile(partial, "r")) { f.seek(have); assert f.read() == 7; }
        assert faults.isEmpty() : faults;
    }
}
''', encoding='utf-8')
            for cmd in (['javac', '-d', d, str(SRC), str(probe)], ['java', '-ea', '-cp', d, 'dev.nxnative.android.Probe', d]):
                r = subprocess.run(cmd, text=True, capture_output=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(SRC), str(PACE), str(TEST)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.CopyPlanJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')

    def test_a_job_of_another_app_is_neither_read_nor_written(self):
        """Two installed apps share the job.json beside a game file in Download: an update of one wrote its pack into the other's folder (2026-12-25)"""
        job = (launcher_src.APP / 'ondevice/java/dev/nxnative/android/Job.java').read_text(encoding='utf-8')
        check = 'private static void notAnotherApps(File f, JSONObject o) throws IOException {' + job.split('private static void notAnotherApps(File f, JSONObject o) throws IOException {', 1)[1].split('\n    }\n', 1)[0] + '\n    }\n'
        self.assertLess(job.index('notAnotherApps(f, o);'), job.index('return new Job(f, o);', job.index('static Job read(File f)')))
        self.assertIn('synchronized void save() throws IOException {\n        notAnotherApps(file, o);\n', job)
        with tempfile.TemporaryDirectory() as d:
            t = Path(d) / 'JobOwner.java'
            t.write_text('''package dev.nxnative.android;
import java.io.File;
import java.io.IOException;
final class BuildConfig { static final String APPLICATION_ID = "dev.x.two"; }
final class JSONObject extends java.util.HashMap<String, String> {
    private static final long serialVersionUID = 1;
    JSONObject with(String k, String v) { put(k, v); return this; }
    String optString(String k) { return getOrDefault(k, ""); }
}
public final class JobOwner {
    ''' + check + '''
    static String why(String file, JSONObject o) {
        try { notAnotherApps(new File(file), o); return ""; } catch (IOException e) { return e.getMessage(); }
    }
    public static void main(String[] a) {
        String data = "/storage/emulated/0/Android/data/", shared = "/storage/emulated/0/Download/A-work/ondevice/job.json";
        check(why(shared, new JSONObject().with("pack", data + "dev.x.two/files/packs/A").with("shader_cache", data + "dev.x.two/files/packs/A/shaders")).isEmpty(), "its own pack");
        check(why(shared, new JSONObject()).isEmpty(), "no pack named");
        for (String k : new String[] {"pack", "shader_cache", "adopted"})
            check(why(shared, new JSONObject().with(k, data + "dev.x.one/files/packs/A")).contains("another app (dev.x.one)"), k);
        check(why(data + "dev.x.one/files/games/A-work/ondevice/job.json", new JSONObject().with("pack", data + "dev.x.two/files/packs/A")).contains("Copy the game file"), "a game file there");
    }
    static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }
}
''', encoding='utf-8')
            subprocess.run(['javac', '-encoding', 'UTF-8', '-d', d, str(SRC), str(PACE), str(t)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.JobOwner'], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stderr)

    def test_a_copy_goes_on_where_it_stopped(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(SRC), str(PACE), str(TEST)], check=True, capture_output=True, text=True)
            source, out = Path(d) / 'source', Path(d) / 'out'
            data = bytes(i * 7 % 251 for i in range(50000)); source.write_bytes(data)

            def copy(known=1, same_start=1, end=-1, drop=0):
                return subprocess.run(['java', '-cp', d, 'dev.nxnative.android.CopyPlanJvmTest', 'copy', str(source), str(out), str(known), str(same_start), str(end), str(drop)],
                                      capture_output=True, text=True)
            for known in (1, 0):
                for same_start in (1, 0):
                    with self.subTest(known=known, same_start=same_start):
                        out.unlink(missing_ok=True)
                        self.assertEqual(copy(known, end=20).returncode, 9)
                        self.assertTrue(10000 < out.stat().st_size < 40000)
                        r = copy(known, same_start); self.assertEqual(r.returncode, 0, r.stderr)
                        self.assertEqual(out.read_bytes(), data)
            out.unlink()
            self.assertEqual(copy(end=49).returncode, 9)   # the last 1,000 bytes written, just before sync
            self.assertEqual(out.read_bytes(), data)
            subprocess.run(['java', '-cp', d, 'dev.nxnative.android.CopyPlanJvmTest', 'full', str(out)], check=True)
            self.assertEqual(out.read_bytes(), data)
            changed = data[:100] + b'x' + data[101:]
            out.write_bytes(changed[:30000]); copy()
            self.assertEqual(out.read_bytes(), changed)          # the phone has not restarted: what is there is not made again
            for lost in changed[:30000], data[:20000] + bytes(10000), bytes(50000), data + b'more':   # it has: a file can keep its length and lose its bytes
                out.write_bytes(lost); copy(same_start=0)
                self.assertEqual(out.read_bytes(), data)
            out.unlink()
            r = copy(drop=20000); self.assertEqual(r.returncode, 0, r.stderr)   # a provider that ends the file early, again and again
            self.assertEqual(out.read_bytes(), data)


if __name__ == '__main__':
    unittest.main()
