"""Run the copy worker and Home recovery on temporary files with an intermittent document provider."""
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'app/tests'))
import javatext

SRC = javatext.APP / 'main/java/dev/nxnative/android'


@unittest.skipUnless(shutil.which('java') and shutil.which('javac'), 'no JDK')
class CopyRecovery(unittest.TestCase):
    def test_missing_provider(self):
        # Use synchronous worker and UI dispatch so a process ending after a write is deterministic.
        worker = javatext.inline((SRC / 'GameCopy.java').read_text())
        worker = re.sub(r'import android\..*;\n', '', worker).replace('android.content.Context', 'Context')
        worker = worker.replace('new Thread(', 'new Worker(')
        with tempfile.TemporaryDirectory() as d:
            probe = Path(d) / 'Check.java'
            probe.write_text(worker.replace('import java.io.File;', 'import java.io.*;\nimport java.util.*;') + PROBE)
            sources = [SRC / n for n in ('CopyPlan.java', 'Pace.java', 'StorageScan.java', 'Words.java')]
            for cmd in (['javac', '-d', d, probe, *sources], ['java', '-ea', '-cp', d, 'dev.nxnative.android.Check', d]):
                r = subprocess.run(cmd, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_an_import_waits_for_a_game(self):
        home = (SRC / 'HomeScreen.java').read_text()
        held = home[home.index('java.util.function.BooleanSupplier heldForPlay('):].split('\n    }\n', 1)[0] + '\n    }\n'
        source = 'public class Held {\n    static long now; static int plays; static boolean stop;\n' + held.replace('android.os.SystemClock', 'Clock') + '''
    static class Clock { static long uptimeMillis() { return now; } static void sleep(long ms) { now += ms; } }
    boolean gameRunning() { return plays > 0 && plays-- > 0; }
    public static void main(String[] args) {
        var held = new Held().heldForPlay(() -> stop || now > 60_000);
        assert !held.getAsBoolean() && now == 0;
        plays = 4; held.getAsBoolean(); assert now == 0;   // looked just now
        now = 500; assert !held.getAsBoolean() && now == 2500 : now;   // held for as long as the game runs, then it goes on
        now = 3000; plays = 1_000_000; assert held.getAsBoolean() && now <= 61_000;   // Stop ends the wait too
    }
}'''
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'Held.java').write_text(source)
            for cmd in (['javac', '-d', d, Path(d) / 'Held.java'], ['java', '-ea', '-cp', d, 'Held']):
                r = subprocess.run(cmd, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


PROBE = r'''
class PathUtil { static String treeToPath(Uri u) { return null; } }
class Originals { static void copied(File made, File from, long bytes) {} }
class Check {
    static Uri source = new Uri("card");
    static void pick(MainActivity a, Uri u) {
        if (a.cr.tree) GameCopy.activityResult(a, GameCopy.PICK_TREE, new Intent(u));
        else GameCopy.copyNup(a, u);
    }
    static class Cut extends Error {}
    static void restart() throws Exception {
        for (String f : List.of("running", "here")) {
            java.lang.reflect.Field flag = GameCopy.class.getDeclaredField(f);
            flag.setAccessible(true);
            flag.setBoolean(null, false);
        }
    }
    static File interrupt(MainActivity a) throws Exception {
        a.cr.cut = true;
        try { pick(a, source); throw new AssertionError("copy finished"); } catch (Cut expected) {}
        a.cr.cut = false;
        File part = GameCopy.unfinished(a);
        assert part != null && a.cr.data(part).length() == 2;
        restart();
        return part;
    }
    static File offline(MainActivity a, String fault) throws Exception {
        File part = interrupt(a);
        a.prefs.putLong("best", 513L << 20).putInt("tries", 2);
        a.cr.fault = fault;
        GameCopy.resume(a);
        assert part.equals(GameCopy.unfinished(a)) : "lost the interrupted " + fault + " copy";
        assert a.cr.data(part).length() == 2 && a.added == null;
        assert a.prefs.getLong("best", 0) == 0 && a.prefs.getInt("tries", 0) == 0;
        assert a.errors.size() == 1 && a.errors.get(0).contains("Pick it again") : a.errors;
        int reads = a.cr.queries;
        for (int i = 0; i < 5; i++) { restart(); GameCopy.resume(a); }
        assert a.cr.queries == reads && a.errors.size() == 1 && part.exists();
        a.cr.fault = "";
        return part;
    }
    static void checkGame(MainActivity a) throws Exception {
        assert a.added != null && !GameCopy.running() && GameCopy.unfinished(a) == null : a.errors;
        assert Arrays.equals(Files.readAllBytes(a.cr.data(a.added).toPath()), a.cr.bytes) : "stale prefix";
    }
    public static void main(String[] args) throws Exception {
        for (String fault : List.of("denied", "missing", "list", "empty")) {
            MainActivity a = new MainActivity(args[0], fault, !fault.equals("denied"));
            File part = offline(a, fault);
            Object node = Files.getAttribute(part.toPath(), "basic:fileKey");
            a.cr.bytes[0] = 9;  // same URI, size, timestamp and boot
            pick(a, source);
            checkGame(a);
            assert !part.exists() && Objects.equals(node, Files.getAttribute(a.added.toPath(), "basic:fileKey"));
        }
        MainActivity other = new MainActivity(args[0], "other", true);
        File previous = offline(other, "missing");
        other.cr.bytes[1] = 7;
        pick(other, new Uri("different"));
        checkGame(other);
        assert Arrays.equals(Files.readAllBytes(other.cr.data(previous).toPath()), new byte[]{1,2});
        assert StorageScan.scan(AppStorage.roots(other, List.of()), List.of(), "1", null).stream()
                .anyMatch(it -> it.file.equals(previous) && it.kind == StorageScan.Kind.UNUSED_COPIES);

        MainActivity twice = new MainActivity(args[0], "twice", true);
        File first = offline(twice, "list");
        assert first.equals(interrupt(twice));
        twice.cr.bytes[0] = 7;
        GameCopy.resume(twice);
        checkGame(twice);

        MainActivity changed = new MainActivity(args[0], "changed", true);
        offline(changed, "list");
        changed.cr.bytes = new byte[]{8,9,10};
        pick(changed, source);
        checkGame(changed);

        MainActivity swapped = new MainActivity(args[0], "swapped", false);
        File old = offline(swapped, "denied");
        Files.delete(old.toPath());
        Files.createDirectory(old.toPath());
        File mine = new File(old, "player");
        Files.writeString(mine.toPath(), "kept");
        assert GameCopy.unfinished(swapped) == null;
        pick(swapped, source);
        checkGame(swapped);
        assert Files.readString(mine.toPath()).equals("kept");

        MainActivity cleanup = new MainActivity(args[0], "cleanup", true);
        File unused = offline(cleanup, "missing");
        StorageScan.Roots paths = AppStorage.roots(cleanup, List.of());
        List<StorageScan.Item> items = StorageScan.scan(paths, List.of(), "1", null);
        assert items.size() == 1 && items.get(0).kind == StorageScan.Kind.UNFINISHED;
        assert StorageScan.delete(paths, items).problems.isEmpty() && !unused.exists();
        GameCopy.forgetRemoved(cleanup, paths.unfinished);
        assert cleanup.prefs.m.isEmpty();
        Files.createDirectories(unused.toPath());
        Files.writeString(cleanup.cr.data(unused).toPath(), "player");
        pick(cleanup, source);
        checkGame(cleanup);
        assert Files.readString(cleanup.cr.data(unused).toPath()).equals("player");

        MainActivity lost = new MainActivity(args[0], "lost", true);
        File paused = interrupt(lost);
        lost.destroyed = true;
        lost.cr.fault = "missing";
        GameCopy.resume(lost);
        assert lost.errors.isEmpty();
        lost.destroyed = false;
        GameCopy.resume(lost);
        GameCopy.resume(lost);
        assert paused.equals(GameCopy.unfinished(lost)) && lost.errors.size() == 1;
        lost.cr.fault = "";
        pick(lost, source);
        checkGame(lost);

        MainActivity stop = new MainActivity(args[0], "stop", true);
        File stopped = interrupt(stop);
        stop.cr.fault = "stop";
        GameCopy.resume(stop);
        assert !stopped.exists() && GameCopy.unfinished(stop) == null && stop.added == null;

        MainActivity guard = new MainActivity(args[0], "guard", true);
        File saved = interrupt(guard);
        guard.save = new File(saved, "save");
        Files.createDirectories(guard.save.toPath());
        guard.cr.fault = "stop";
        GameCopy.resume(guard);
        assert guard.save.exists() && GameCopy.unfinished(guard) == null;

        MainActivity fresh = new MainActivity(args[0], "fresh", false);
        fresh.cr.fault = "denied";
        pick(fresh, source);
        assert fresh.prefs.m.isEmpty() && fresh.errors.size() == 1 && fresh.errors.get(0).contains("Not copied");

        MainActivity budget = new MainActivity(args[0], "budget", false);
        File stalled = interrupt(budget);
        budget.prefs.putInt("tries", 3);
        GameCopy.resume(budget);
        assert !stalled.exists() && budget.prefs.m.isEmpty() && budget.errors.size() == 1;

        MainActivity clean = new MainActivity(args[0], "clean", true);
        pick(clean, source);
        checkGame(clean);
        MainActivity online = new MainActivity(args[0], "online", false);
        interrupt(online);
        GameCopy.resume(online);
        checkGame(online);
        assert online.cr.skipped == 2 : "ordinary same boot resume lost its fast path";

        MainActivity progress = new MainActivity(args[0], "progress", false);
        progress.cr.bytes = new byte[66 << 20];
        File prefix = offline(progress, "denied");
        try (RandomAccessFile f = new RandomAccessFile(prefix, "rw")) { f.setLength(65L << 20); }
        pick(progress, source);
        assert progress.added.length() == progress.cr.bytes.length && progress.cr.skipped == 0;
        assert TextView.label.contains("98 %") : TextView.label;
    }
}
class ContentResolver {
    boolean cut, tree;
    byte[] bytes = {1,2,3,4};
    String fault = "";
    int skipped, queries;
    File data(File part) { return tree ? new File(part, "file") : part; }
    void takePersistableUriPermission(Uri u, int flags) {}
    Cursor query(Uri u, String[] columns, Object b, Object c, Object d) {
        queries++;
        if (fault.equals("denied")) throw new SecurityException("grant");
        if (fault.equals("missing")) return null;
        if (u.path.equals("kids")) {
            if (fault.equals("list")) return null;
            if (fault.equals("stop")) Ui.stop.run();
        }
        return new Cursor(this);
    }
    InputStream openInputStream(Uri u) {
        return new ByteArrayInputStream(bytes) {
            public long skip(long n) { long step = super.skip(n); skipped += step; return step; }
            public int read(byte[] buf, int at, int len) {
                if (cut && pos > 0) throw new Check.Cut();
                return super.read(buf, at, cut ? Math.min(2, len) : len);
            }
        };
    }
}
class Cursor implements AutoCloseable {
    ContentResolver cr;
    boolean seen;
    Cursor(ContentResolver cr) { this.cr = cr; }
    boolean moveToFirst() { return true; }
    boolean moveToNext() { if (seen || cr.fault.equals("empty")) return false; return seen = true; }
    String getString(int n) { return n == 0 ? "game.nup" : "file"; }
    int getColumnIndex(String k) { return 4; }
    boolean isNull(int n) { return false; }
    long getLong(int n) { return n == 4 ? 12 : cr.bytes.length; }
    public void close() {}
}
class Context {
    ContentResolver cr = new ContentResolver();
    File root, save;
    SharedPreferences prefs = new SharedPreferences();
    ContentResolver getContentResolver() { return cr; }
}
class MainActivity extends HomeScreen {
    MainActivity(String dir, String name, boolean tree) { root = new File(dir, name); cr.tree = tree; }
}
class HomeScreen extends Context {
    List<String> errors = new ArrayList<>();
    File added;
    void error(String s) { errors.add(s); }
    void copied(File f) { added = f; }
    java.util.function.BooleanSupplier heldForPlay(java.util.function.BooleanSupplier stopped) { return stopped; }
    void runOnUiThread(Runnable r) { r.run(); }
    boolean destroyed;
    boolean isDestroyed() { return destroyed; }
    void startActivityForResult(Intent i, int code) {}
    HomeScreen getWindow() { return this; }
    HomeScreen getDecorView() { return this; }
    void addFlags(int n) {}
    void clearFlags(int n) {}
    void postDelayed(Runnable r, int n) { throw new AssertionError("unexpected retry"); }
}
class SharedPreferences {
    Map<String,Object> m = new HashMap<>();
    boolean contains(String k) { return m.containsKey(k); }
    String getString(String k, String v) { return (String)m.getOrDefault(k, v); }
    int getInt(String k, int v) { return (int)m.getOrDefault(k, v); }
    long getLong(String k, long v) { return (long)m.getOrDefault(k, v); }
    boolean getBoolean(String k, boolean v) { return (boolean)m.getOrDefault(k, v); }
    SharedPreferences edit() { return this; }
    SharedPreferences clear() { m.clear(); return this; }
    SharedPreferences remove(String k) { m.remove(k); return this; }
    SharedPreferences putString(String k, String v) { m.put(k,v); return this; }
    SharedPreferences putInt(String k, int v) { m.put(k,v); return this; }
    SharedPreferences putLong(String k, long v) { m.put(k,v); return this; }
    SharedPreferences putBoolean(String k, boolean v) { m.put(k,v); return this; }
    boolean commit() { return true; }
    void apply() {}
}
class Prefs {
    static SharedPreferences open(Context c, String key) { return c.prefs; }
    static SharedPreferences of(Context c) { return new SharedPreferences(); }
}
class AppStorage {
    static File root(Context c) { return c.root; }
    static StorageScan.Roots roots(Context c, List<Game> games) {
        StorageScan.Roots r = new StorageScan.Roots(c.root, null, null, null);
        r.unfinished = GameCopy.unfinished(c);
        r.save(c.save);
        return r;
    }
}
class Game { String gameDir, titleId; static List<Game> load(Context c) { return List.of(); } }
class GameList { static String canon(String path) { return path; } }
class NxPlayback { static boolean only(Context c, String id, File f) { return false; } }
class Nup {
    static String extOf(String s) { return ".nup"; }
    static java.security.MessageDigest sha256() {
        try { return java.security.MessageDigest.getInstance("SHA-256"); } catch (Exception e) { throw new AssertionError(e); }
    }
}
class Nsp { static String hex(byte[] b, int start) { return Arrays.toString(b); } }
class PickedPath { static boolean importArchive(String s) { return false; } }
class Tx { static String s(String s, Object... a) { return String.format(Locale.ROOT, s, a); } }
class Worker { Runnable task; Worker(Runnable r, String name) { task=r; } void start() { task.run(); } }
class Settings { static class Global { static String BOOT_COUNT; static int getInt(ContentResolver c, String k, int d) { return 1; } } }
class Uri {
    String path;
    Uri(String s) { path = s; }
    static Uri parse(String s) { return new Uri(s); }
    public String toString() { return path; }
}
class Intent {
    static int FLAG_GRANT_READ_URI_PERMISSION, FLAG_GRANT_PERSISTABLE_URI_PERMISSION;
    static Uri ACTION_OPEN_DOCUMENT_TREE;
    Uri data;
    Intent(Uri u) { data = u; }
    Uri getData() { return data; }
    Intent addFlags(int n) { return this; }
    void putExtra(String k, Uri n) {}
}
class DocumentsContract {
    static String EXTRA_INITIAL_URI;
    static String getTreeDocumentId(Uri u) { return u.path; }
    static Uri buildDocumentUriUsingTree(Uri u, String id) { return u; }
    static Uri buildChildDocumentsUriUsingTree(Uri u, String id) { return new Uri("kids"); }
    static class Document { static String COLUMN_DOCUMENT_ID, COLUMN_DISPLAY_NAME, COLUMN_MIME_TYPE, COLUMN_SIZE, COLUMN_LAST_MODIFIED, MIME_TYPE_DIR = "dir"; }
}
class OpenableColumns { static String DISPLAY_NAME, SIZE; }
class WindowManager { static class LayoutParams { static int FLAG_KEEP_SCREEN_ON; } }
class TextView { static String label; void setTextSize(int n) {} void setText(String s) { label = s; } }
class Ui {
    static Runnable stop;
    static TextView small(Context a, String s) { return new TextView(); }
    static AlertDialog sheet(Context a, String s, TextView t) { return new AlertDialog(); }
}
class AlertDialog {
    AlertDialog setNegativeButton(String s, java.util.function.BiConsumer<Object,Integer> f) { Ui.stop = () -> f.accept(this, 0); return this; }
    AlertDialog setCancelable(boolean b) { return this; }
    AlertDialog show() { return this; }
    void dismiss() {}
}
'''
