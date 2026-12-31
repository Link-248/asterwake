"""Mods (android/app/.../Mods.java: the data mods' folders, the zip import and the RomFS overlay line) on the JVM, and the launcher wiring: the row (every game), the picker result, the start's overlay."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/ModsJvmTest.java'


class Mods(unittest.TestCase):

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_jvm(self):
        with tempfile.TemporaryDirectory(prefix='mods_') as tmp:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', tmp, str(SRC / 'Mods.java'), str(TEST)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', tmp, 'dev.nxnative.android.ModsJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_slow_picker(self):
        """A stalled provider must leave the launcher thread free. Recreate Home before and during extraction."""
        main = (SRC / 'MainActivity.java').read_text()
        ui = (SRC / 'ModsUi.java').read_text()

        def method(source, start):
            i = source.index(start)
            return source[i:source.index('\n    }', i) + 6]

        src = '''
package dev.nxnative.android;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.zip.*;

class Check {
    static final Thread ui = Thread.currentThread();
    static File files;
    static class Bundle {
        Map<String, Object> data = new HashMap<>();
        void putString(String k, String s) { data.put(k, s); } String getString(String k) { return (String)data.get(k); }
        void putBundle(String k, Bundle b) { data.put(k, b); } Bundle getBundle(String k) { return (Bundle)data.get(k); }
    }
    static class Game {
        String titleId, name;
        Game(String id) { titleId = id; name = "Game " + id; }
    }
    static class Intent {
        static int ACTION_OPEN_DOCUMENT, CATEGORY_OPENABLE;
        Intent(int action) {} Intent addCategory(int n) { return this; } Intent setType(String s) { return this; }
        Uri getData() { return new Uri(); }
    }
    static class Uri { String getLastPathSegment() { return "fallback.zip"; } }
    static class OpenableColumns { static String DISPLAY_NAME; }
    static class Cursor implements AutoCloseable {
        public void close() {} boolean moveToFirst() { return true; } boolean isNull(int n) { return false; }
        String getString(int n) { return "Example.zip"; }
    }
    static class ContentResolver {
        int opens;
        Thread worker;
        byte[] zip;
        CountDownLatch reading = new CountDownLatch(1), release = new CountDownLatch(1);
        Cursor query(Object... args) { assert Thread.currentThread() == worker; return new Cursor(); }
        InputStream openInputStream(Uri u) {
            assert Thread.currentThread() != ui;
            worker = Thread.currentThread();
            opens++;
            if (zip == null) throw new SecurityException("access denied");
            return new ByteArrayInputStream(zip) {
                @Override public int read(byte[] b, int off, int len) {
                    assert Thread.currentThread() == worker;
                    if (pos > 512) {
                        reading.countDown();
                        try { if (!release.await(5, TimeUnit.SECONDS)) throw new AssertionError("UI blocked"); }
                        catch (InterruptedException e) { throw new AssertionError(e); }
                    }
                    return super.read(b, off, Math.min(128, len));
                }
            };
        }
    }
    static ContentResolver provider = new ContentResolver();
    static class Context {
        File getFilesDir() { return files; }
        ContentResolver getContentResolver() { assert !(this instanceof HomeScreen); return provider; }
    }
    static class Formatter { static String formatFileSize(Context c, long n) { return Long.toString(n); } }
    static class Prefs { static Set<String> modsOff(Context c, String id) { return Set.of(); } }
    static class R { static class string {
        static int game_mods_none, game_mods_on_of, game_mods_title, home_unpack_progress, game_mods_refused = 1, game_mods_imported = 2, mods_imported = 3;
    } }
    static class Tx { static String s(int k, Object... args) { return k + Arrays.toString(args); } }
    static class Toast {
        static int LENGTH_LONG;
        static Toast makeText(HomeScreen a, String text, int duration) { assert Thread.currentThread() == ui; a.messages.add(text); return new Toast(); }
        void show() {}
    }
    static class Row {
        String progress, value;
        Row status(String s) { assert Thread.currentThread() == ui; progress = s; return this; }
        void value(String s) { value = s; }
    }
    static class Handler {
        Runnable next;
        void removeCallbacks(Runnable r) { if (r == next) next = null; }
        void postDelayed(Runnable r, long ms) { assert next == null && ms > 0; next = r; }
    }
    static class HomeScreen extends Context {
        static final int RESULT_OK = -1;
        Game settingsGame;
        HomeScreen a = this;
        Game currentGame() { return settingsGame; }
        boolean resumed() { return resumed; }
        Bundle pendingMod;
        Row modsRow = new Row();
        final Handler updateUi = new Handler();
        boolean resumed, finishing;
        boolean isFinishing() { return finishing; } boolean isDestroyed() { return false; }
        int picks;
        List<String> messages = new ArrayList<>();
        Context getApplicationContext() { return new Context(); }
        void error(String s) { assert Thread.currentThread() == ui; messages.add("error " + s); }
        void startActivityForResult(Intent i, int request) { assert request == ModsUi.PICK_MOD; picks++; }
        void result(int code) { assert ModsUi.documentResult(this, ModsUi.PICK_MOD, code, new Intent(0)); }
        HomeScreen recreate() {
            Bundle out = new Bundle(); ''' + next(line for line in main.splitlines() if 'out.putBundle("mod_pick"' in line) + '''
            HomeScreen a = new HomeScreen();
            a.settingsGame = settingsGame;
            a.restore(out);
            return a;
        }
        void restore(Bundle saved) { ''' + next(line for line in main.splitlines() if 'saved.getBundle("mod_pick"' in line) + ''' }
        private final Runnable modRun = this::modTick;
        ''' + method((SRC / 'GameChecks.java').read_text(), 'void modTick()') + '''
    }
    static class ModsUi {
        ''' + ui[ui.index('static final int PICK_MOD'):ui.index('/** The row')] + method(ui, 'private static String summary(') + '''
        ''' + ui[ui.index('private static void pick('):ui.index('/** The overlay folders')] + '''
    }
    static byte[] zip(String... entries) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        try (ZipOutputStream z = new ZipOutputStream(out)) {
            byte[] data = new byte[65536];
            new Random(5).nextBytes(data);
            for (String entry : entries) { z.putNextEntry(new ZipEntry(entry)); z.write(data); z.closeEntry(); }
        }
        return out.toByteArray();
    }
    static void finish(HomeScreen a) throws Exception {
        long until = System.nanoTime() + TimeUnit.SECONDS.toNanos(5);
        while (a.updateUi.next != null && System.nanoTime() < until) { Thread.sleep(1); a.updateUi.next.run(); }
        assert a.updateUi.next == null;
    }
    public static void main(String[] args) throws Exception {
        files = new File(args[0]);
        Game one = new Game("ONE"), two = new Game("TWO");
        File root = Mods.root(files, one.titleId), old = new File(root, "Example/old");
        Files.createDirectories(old.getParentFile().toPath());
        Files.writeString(old.toPath(), "keep");
        HomeScreen first = new HomeScreen();
        first.settingsGame = one;
        ModsUi.pick(first, one);
        ModsUi.pick(first, two);
        assert first.picks == 1;
        first.result(0);
        first.result(-1);
        assert provider.opens == 0 && first.pendingMod == null;
        ModsUi.pick(first, one);
        HomeScreen a = first.recreate();
        provider.zip = zip("romfs/new");
        a.result(-1);
        a.result(-1);
        assert provider.reading.await(5, TimeUnit.SECONDS);
        assert provider.opens == 1 && Mods.list(root).size() == 1;
        a.resumed = true;
        a.modTick();
        assert !a.modsRow.progress.equals("0[0]") && a.updateUi.next != null;
        ModsUi.pick(a, two);
        assert a.picks == 0 && a.messages.size() == 1;
        a.resumed = false;
        a.updateUi.next.run();
        HomeScreen rotated = a.recreate();
        rotated.resumed = true;
        rotated.modTick();
        assert rotated.modsRow.progress.equals(a.modsRow.progress) && rotated.updateUi.next != null;
        rotated.resumed = false;
        rotated.updateUi.next.run();
        provider.release.countDown();
        provider.worker.join(5000);
        assert !provider.worker.isAlive() && a.messages.size() == 1 && a.updateUi.next == null;
        rotated.resumed = rotated.finishing = true;
        rotated.modTick();
        assert rotated.messages.isEmpty() && rotated.updateUi.next == null;
        HomeScreen next = rotated.recreate();
        next.settingsGame = two;
        next.resumed = true;
        next.modTick();
        next.modTick();
        assert next.messages.size() == 1 && next.messages.get(0).contains("Game ONE") && next.messages.get(0).contains("2[Example 2, 1]");
        assert next.modsRow.value == null && next.modsRow.progress == null && next.settingsGame == two;
        assert new File(root, "Example 2/new").isFile() && !Mods.root(files, two.titleId).exists();

        next.settingsGame = one;
        for (byte[] input : new byte[][] {null, zip("romfs/start", "../outside")}) {
            provider.zip = input;
            ModsUi.pick(next, one);
            next.result(-1);
            finish(next);
            assert next.messages.get(next.messages.size() - 1).startsWith("error 1[");
            assert next.modsRow.progress == null && root.list().length == 2 && Files.readString(old.toPath()).equals("keep");
        }
        provider.zip = zip("exefs/main");
        ModsUi.pick(next, one);
        next.result(-1);
        finish(next);
        assert next.messages.size() == 4 && next.messages.get(3).equals("3[Example 3, 1]");
        assert next.modsRow.value.equals("0[3, 3]") && next.modsRow.progress == null && provider.opens == 4;
    }
}
'''
        with tempfile.TemporaryDirectory(prefix='mods_picker_') as tmp:
            java = Path(tmp) / 'Check.java'
            java.write_text(src, encoding='utf-8')
            for cmd in (['javac', '-Xlint:all', '-Werror', '-d', tmp, java, SRC / 'Mods.java'],
                        ['java', '-ea', '-cp', tmp, 'dev.nxnative.android.Check', tmp]):
                result = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True, timeout=25)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
