"""The launcher without All files access, on the JVM: save backups exported as a .zip and imported from one (SaveZip.java with SaveStore: where a backup goes, the
zip read back and checked, zip slip and limits refused, what an import restores from, a restore from an imported zip) and a game whose file is gone (GameFile.java:
its sentence, picking it again for the same title), by app/src/jvmtest's SaveZipJvmTest. A .nup used where it is (PickedPath, Nup.opener) is checked by
test_nup.py's NupJvmTest. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/SaveZipJvmTest.java'
STUB = '''package dev.nxnative.android;
public final class BuildConfig {
    public static final String NX_FPS_PLANS = "";
    public static final String NX_PROFILES = "040074A01BF12000\\tDonkey Kong Bananza\\t22852\\tabcdef012345\\t458752 main=aa";
    public static final String NX_DMSH_VK_CHAIN = "6607c8d19abc";
    public static final String NX_DMSH_VK_ABI = "01b52a48538b";
}
'''


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class SaveZipJvm(unittest.TestCase):
    def test_provider(self):
        """Run the folder copy over a provider with a partial listing or ambiguous names."""
        ui = (SRC / 'SaveUi.java').read_text()
        copy = ui[ui.index('    private static void copyTree('):ui.index('    private static void confirm(')]
        stub = '''package dev.nxnative.android;
import java.io.*;
import java.nio.file.Files;
import java.util.*;
class Provider {
    static class Uri {
        final String id;
        Uri(String id) { this.id = id; }
    }
    static class DocumentsContract {
        static final String EXTRA_LOADING = "loading", EXTRA_ERROR = "error";
        static class Document {
            static final String COLUMN_DOCUMENT_ID = "id", COLUMN_DISPLAY_NAME = "display", COLUMN_MIME_TYPE = "mime",
                                COLUMN_SIZE = "size", MIME_TYPE_DIR = "dir";
        }
        static String getTreeDocumentId(Uri u) { return u.id; }
        static Uri buildChildDocumentsUriUsingTree(Uri tree, String id) { return new Uri(id); }
        static Uri buildDocumentUriUsingTree(Uri tree, String id) { return new Uri(id); }
    }
    static class R { static class string { static int game_gib_it_is_not_a; } }
    static class Tx { static String s(int id) { return ""; } }
    static class SaveZip { static final int MAX_FILES = 100; static final long MAX_BYTES = 2000; }
    static class Bundle {
        final String issue;
        Bundle(String issue) { this.issue = issue; }
        boolean getBoolean(String key) { return key.equals(issue); }
        String getString(String key) { return key.equals(issue) ? "network error" : null; }
    }
    static String mode;
    static class Cursor implements AutoCloseable {
        int row;
        final boolean root;
        Cursor(Uri dir) { root = dir.id.equals("root"); }
        public void close() {}
        Bundle getExtras() { return new Bundle(root ? mode : ""); }
        boolean moveToNext() { return ++row <= (root && mode.startsWith("duplicate") ? 2 : 1); }
        int getColumnIndex(String name) { return mode.equals("no size") ? -1 : 3; }
        boolean isNull(int col) { return mode.equals("unknown length") || mode.equals("stalled"); }
        long getLong(int col) { return mode.equals("short") ? 40 : 1; }
        String getString(int col) {
            if (col == 0) return Integer.toString(row);
            if (col == 1) return !root ? "inside" : row == 2 && mode.equals("duplicate trimmed") ? "slot " : "slot";
            return root && mode.equals("duplicate folders") ? "dir" : "file";
        }
    }
    static class ContentResolver {
        Cursor query(Uri uri, String[] cols, String s, String[] args, String order) { return new Cursor(uri); }
        InputStream openInputStream(Uri uri) {
            if (mode.equals("stalled")) return new ByteArrayInputStream(new byte[] {1,2}) {
                @Override public int read(byte[] b, int off, int n) { return pos == 1 ? 0 : super.read(b, off, 1); }
            };
            return new ByteArrayInputStream(new byte[] {(byte)uri.id.charAt(0)});
        }
    }
    public static void main(String[] args) throws Exception {
        List<String> accepted = new ArrayList<>();
        for (String s : new String[] {"loading", "error", "duplicate files", "duplicate folders", "duplicate trimmed", "short", "stalled", "complete", "no size", "unknown length"}) {
            mode = s;
            File to = new File(args[0], s);
            boolean good = s.equals("complete") || s.equals("no size") || s.equals("unknown length");
            try {
                copyTree(new ContentResolver(), new Uri("root"), to);
                if (!good) accepted.add(s);
                else if (!Files.readString(new File(to, "slot").toPath()).equals("1")) throw new AssertionError("missing good slot");
            } catch (IOException e) { if (good) throw e; }
        }
        if (!accepted.isEmpty()) throw new AssertionError("accepted " + accepted);
    }
'''
        with tempfile.TemporaryDirectory() as d:
            t = Path(d)
            (t / 'Provider.java').write_text(stub + copy + '}')
            r = subprocess.run(['javac', '-d', d, str(t / 'Provider.java'), str(SRC / 'CopyPlan.java'), str(SRC / 'Pace.java')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.Provider', d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_cancel_relink(self):
        """Use the real picker dispatch, including a delayed document read and the last-owner permission check."""
        main = (SRC / 'MainActivity.java').read_text()
        m = (SRC / 'AddGames.java').read_text()
        p = (SRC / 'PickedNup.java').read_text()
        nx = (SRC / 'NxPlayback.java').read_text()

        def part(a, b, source=m):
            start = source.index(a)
            return source[start:source.index(b, start)]

        src = '''
import java.io.*;
import java.util.*;
class Picker {
    static final int RESULT_OK = 1;
    ''' + part('static final int PICK_GAME', 'static final int RELINK_NUP', main) + part('static final int RELINK_NUP', ';', main) + ';' + '''
    static class MainActivity extends Picker {}
    Picker a = this, addGames = this;
    int request, adds, links;
    Game target;
    Runnable done;
    static class Game {
        String titleId = "id", name = "", gameDir;
        Game(String path) { gameDir = path; }
        boolean nxOnly(Picker a) { return false; }
        static List<Game> list = new ArrayList<>();
        static List<Game> load(Picker a) { return list; }
    }
    static class R { static class string { static int nx_only_unavailable, home_pick_dump_folder_again, home_pick_dump_archive, err_folder_not_on_storage; } }
    static class Tx { static String s(Object... x) { return ""; } }
    static class Toast { static int LENGTH_LONG; static Toast makeText(Object... x) { return new Toast(); } void show() {} }
    static class Environment { static boolean all; static boolean isExternalStorageManager() { return all; } }
    static class Uri { static Uri parse(String s) { return new Uri(); } }
    static class Intent {
        static int ACTION_OPEN_DOCUMENT, CATEGORY_OPENABLE, FLAG_GRANT_READ_URI_PERMISSION = 1, FLAG_GRANT_PERSISTABLE_URI_PERMISSION;
        Intent(int n) {} Intent addCategory(int n) { return this; } Intent setType(String s) { return this; }
        Intent addFlags(int n) { return this; } void putExtra(int i, Uri u) {} Uri getData() { return new Uri(); }
    }
    static class DocumentsContract { static int EXTRA_INITIAL_URI; }
    static class PathUtil {
        static String treeToPath(Uri u) { return null; }
        static String documentToPath(Uri u) { return "b.nup"; }
        static String mediaPath(Picker a, Uri u) { return null; }
    }
    static class Nup { static String extOf(String s) { return s.endsWith(".nup") ? "nup" : null; } }
    static class PackFind { static File dumpOf(File f) { return f; } }
    static class GameInput {
        enum Kind { OTHER }
        static Kind kind(File f) { return Kind.OTHER; }
        static boolean imports(File f) { return false; }
    }
    static class AppStorage { static File root(Picker a) { return null; } }
    static class PickedPath { static String keyOf(File root, File f) { return "key"; } }
    static class PickedNup {
        static Intent pickIntent() { return new Intent(0); }
        static File fit(Picker a, File f) throws IOException { if (broken) throw new IOException(); return f; }
        static boolean broken;
        static String uriOf(Picker a, File f) { return f.getName().startsWith("b") ? a.mapping : null; }
        static Picker prefs(Picker a) { return a; }
        ''' + p[p.index('static void forget('):p.index('/** Whether the app still holds')].replace('Context c', 'Picker c') + '''
    }
    static class NxPlayback {
        static class JSONObject { String optString(String key) { return "content://b"; } }
        static JSONObject read(Picker a, String id, File f) throws IOException { return f.getName().equals("archive") ? new JSONObject() : null; }
        static void log(Object... args) {}
        ''' + nx[nx.index('static void release('):nx.index('// A different file appearing')].replace('Context c', 'Picker c').replace('android.util.Log.w', 'log') + '''
    }
    String mapping = "content://b";
    int releases;
    Picker edit() { return this; } Picker remove(String key) { mapping = null; return this; } void commit() {}
    Picker getContentResolver() { return this; } void releasePersistableUriPermission(Uri u, int f) { releases++; }
    void error(String s) {} boolean needAccess() { return false; }
    void startActivityForResult(Intent i, int n) { request = n; } void pickFolder(int n, String title) { request = n; }
    void relinkTo(Game g, File f) { links++; target = g; PickedNup.forget(this, f); }
    ''' + part('void addGame() {', '/** A file of a dump') + part('void documentPicked(', '/** The picked file in the card') + '''
    ''' + part('void nupHere(', 'new Thread(') + '''
        File ff = new File("b.nup");
        done = () -> {
            ''' + part('if (ff == null) {', 'if (GameInput.imports(ff))').rsplit('                }', 1)[1] + '''
            adds++;
        };
    }
    ''' + part('private void pickNup(', 'void askImportFile(') + '''
    ''' + part('Game takeRelink()', 'void folderPicked(') + '''
    void result(int result, Intent data) {
        int request = this.request;
        ''' + part('if (request == ReadinessActivity.REQUEST)', 'if (request == PICK_BG)', main).split('\n', 1)[1] + '''
        ''' + part('if (request == PICK_NUP_HERE)', 'if (request == PICK_DLL)', main) + '''
        ''' + part('String path = PathUtil.treeToPath(data.getData());', 'if (Folders.activityResult', main) + '''
        ''' + part('addGames.folderPicked(request, dir, target);', '\n', main) + '''
    }
    void folderPicked(int request, File dir, Game target) {
        ''' + part('if (request == MainActivity.PICK_GAME) gamePicked(', 'else if (request == PICK_PACK') + '''
    }
    ''' + part('void gamePicked(File picked)', 'if (GameInput.imports(game))') + '''
        adds++;
    }
    void choose() { result(RESULT_OK, new Intent(0)); if (done != null) { done.run(); done = null; } }
    public static void main(String[] args) {
        Game a = new Game("a.nup"), b = new Game("b.nup");
        Game.list.add(b);
        List<String> bad = new ArrayList<>();
        for (boolean all : new boolean[]{false, true}) {
            Environment.all = all;
            for (int mode = 0; mode < (all ? 4 : 3); mode++) {
                Picker p = new Picker();
                p.relink(mode == 2 ? new Game("folder") : a);
                if (mode < 2) p.result(mode, null);
                else { PickedNup.broken = true; p.choose(); PickedNup.broken = false; }
                p.addGame(); p.choose();
                if (p.links != 0 || p.adds != 1) bad.add("add after " + mode + ", all=" + all);
            }
            Picker p = new Picker();
            p.relink(a); p.choose();
            if (p.target != a || p.links != 1 || p.adds != 0) bad.add("lost replacement");
            if (p.mapping == null || p.releases != 0) bad.add("released B");
        }
        Environment.all = false;
        Picker p = new Picker();
        p.relink(a); p.result(RESULT_OK, new Intent(0)); p.relink(b); p.done.run();
        if (p.target != a) bad.add("changed while opening");
        p = new Picker();
        PickedNup.forget(p, new File("b-renamed.nup"));
        assert p.mapping != null && p.releases == 0;
        Game.list.clear();
        PickedNup.forget(p, new File("b.nup"));
        assert p.mapping == null && p.releases == 1;
        Game.list.add(new Game("archive"));
        p = new Picker();
        PickedNup.forget(p, new File("b.nup"));
        if (p.releases != 0) bad.add("released a selected archive");
        assert bad.isEmpty() : bad;
    }
}
'''
        with tempfile.TemporaryDirectory() as d:
            test = Path(d) / 'Picker.java'
            test.write_text(src)
            r = subprocess.run(['java', '-ea', str(test)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            t = Path(d)
            (t / 'BuildConfig.java').write_text(STUB)
            srcs = [SRC / f'{n}.java' for n in ('Streams', 'SaveZip', 'SaveStore', 'PackZip', 'CopyPlan', 'GameFile', 'GameList', 'Frontend', 'Pack', 'DumpLayout', 'BuildCheck',
                                                'RomfsCheck', 'Nup', 'Npdm', 'Nsp', 'Pace', 'NspCrypto', 'Nacp', 'Zstd', 'Profile', 'VersionExtras', 'ShaderLibs', 'ShaderFailures')]
            r = subprocess.run(['javac', '-Xlint:all,-try', '-Werror', '-encoding', 'UTF-8', '-d', str(t / 'classes'), str(WORDS), *map(str, srcs), str(TEST), str(t / 'BuildConfig.java')],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            (t / 'run').mkdir()
            r = subprocess.run(['java', '-cp', str(t / 'classes'), 'dev.nxnative.android.SaveZipJvmTest', str(t / 'run')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-3000:] + r.stderr[-3000:])
            self.assertRegex(r.stdout, r'^ok \d+')


if __name__ == '__main__':
    unittest.main()
