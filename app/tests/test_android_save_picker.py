"""Save picker round trip. Keep only the instance state between activities, just as after process death."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'


@unittest.skipUnless(shutil.which('java'), 'no JDK')
class SavePicker(unittest.TestCase):
    def test_recreate(self):
        m = (SRC / 'MainActivity.java').read_text()
        nx = (SRC / 'NxConvertUi.java').read_text()
        add = (SRC / 'AddGames.java').read_text()
        home = (SRC / 'HomeScreen.java').read_text()
        s = (SRC / 'SaveUi.java').read_text()

        def part(text, start, end):
            i = text.index(start)
            return text[i:text.index(end, i)]

        dispatch = [line for line in part(m, 'protected void onActivityResult(', 'if (request == PICK_DLL)').splitlines()
                    if 'SaveUi.documentResult(' in line or line.strip().startswith('if (result != RESULT_OK || data == null')]
        src = '''
import java.io.*;
import java.util.*;
class HomeScreen {
    static final int RESULT_OK = -1;
    static class Bundle {
        Map<String,Object> data = new HashMap<>();
        void putString(String key, String s) { data.put(key, s); } String getString(String key) { return (String)data.get(key); }
        boolean getBoolean(String key) { return (boolean)data.getOrDefault(key, false); }
        void putInt(String key, int n) { data.put(key, n); } int getInt(String key) { return (int)data.getOrDefault(key, 0); }
        void putBundle(String key, Bundle b) { data.put(key, b); } Bundle getBundle(String key) { return (Bundle)data.get(key); }
    }
    static class Uri {}
    static class Intent {
        static int ACTION_CREATE_DOCUMENT, ACTION_OPEN_DOCUMENT, ACTION_OPEN_DOCUMENT_TREE, CATEGORY_OPENABLE, EXTRA_TITLE;
        Intent(int n) {} Intent addCategory(int n) { return this; } Intent setType(String s) { return this; }
        Intent putExtra(int k, String s) { return this; } Uri getData() { return new Uri(); }
    }
    static class Game {
        String titleId = "title", name = "name", gameDir = "game", packDir = "pack";
        String owner = "owner";
        String saveId() { return owner; }
        static List<Game> list = new ArrayList<>();
        static List<Game> load(HomeScreen a) { return list; }
    }
    static class Folders { static class Save { File main = folder == null ? null : new File(folder); } static Save userSave(HomeScreen a, Game g) { return new Save(); } }
    static class Users { static String defaultUid(HomeScreen a) { return uid; } }
    static class Toast { static int LENGTH_LONG; static Toast makeText(Object... args) { return new Toast(); } void show() {} }
    static class R { static class string {
        static int game_pick_where_the_backup_goes, game_import_save_from, game_a_zip_from_back_up, game_a_save_folder,
            game_pick_the_save_folder_the, common_cancel, err_cannot_be_read, game_backup_not_exported = 1, game_not_imported = 2;
    } }
    static class Tx { static String s(int key, Object... args) { return "" + key; } }
    static class PadFocus { static class Builder {
        Builder(HomeScreen a) {} Builder setTitle(String t) { return this; } Builder setNegativeButton(String b, Object o) { return this; }
        Builder setItems(String[] items, java.util.function.BiConsumer<Object,Integer> click) { click.accept(null, choice); return this; } void show() {}
    } }
    static class SaveZip { static String zipName(String id, String stamp) { return id; } static void write(File dir, OutputStream out) throws IOException { out.write(1); } }
    static class Provider {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        InputStream openInputStream(Uri u) { return new ByteArrayInputStream(bytes.toByteArray()); }
        OutputStream openOutputStream(Uri u, String mode) { if (!mode.equals("wa")) bytes.reset(); return bytes; }
    }
    static String uid = "first", folder = "save";
    static int choice;
    int request, action;
    String error;
    void error(String text) { error = text; }
    void startActivityForResult(Intent i, int n) { request = n; }
    static class NxConvertUi {
        ''' + part(nx, 'private String pendingNx;', 'void close()') + '''
    }
    static class AddGames {
        ''' + part(add, 'private File pendingNsp;', 'private NspImport') + '''
        ''' + part(add, 'void restore(Bundle saved)', 'void stop()') + '''
    }
    NxConvertUi nx = new NxConvertUi();
    AddGames addGames = new AddGames();
    boolean settingsPage;
    ''' + part(home, 'Bundle pendingSave', '\n') + '''
    Bundle save() {
        Bundle out = new Bundle();
        ''' + part(m, 'addGames.save(out);', 'if (settingsGame != null) out.putString') + '''
        return out;
    }
    void restore(Bundle saved) {
        ''' + part(m, 'addGames.restore(saved);', 'if (saved != null && saved.getString("game_settings")') + '''
    }
    void result(int request, int result, Intent data) {
        ''' + '\n'.join(dispatch) + '''
    }
    static class SaveUi {
        ''' + part(s, 'static final int PICK_IMPORT_ZIP', 'private SaveUi()') + '''
        static String stamp() { return ""; }
        static boolean ready(HomeScreen a, Game g, String op) { return true; }
        static void backup(HomeScreen a, Game g) {
            if (true) {
                ''' + part(s, 'if (SaveWork.exports(a, g)) {', 'File to = SaveWork.backups(g);').split('\n', 1)[1] + '''
        }
        static void exportTo(HomeScreen a, Game g, Uri doc) { a.action = Game.list.contains(g) ? CREATE_EXPORT : -1; }
        static void stage(HomeScreen a, Game g, Uri doc, boolean tree) { a.action = !Game.list.contains(g) ? -1 : tree ? PICK_IMPORT_DIR : PICK_IMPORT_ZIP; }
        ''' + part(s, 'static void importPick(', '/** The picked zip unpacked') + '''
        File dir;
        static void write(Provider cr, Uri doc, SaveUi b) throws IOException {
            ''' + part(s, 'SaveStore.Backup b = SaveStore.backup(save, SaveWork.appBackups', 'String bad;').split('\n', 1)[1] + '''
        }
    }
    static HomeScreen pick(int op) {
        Game.list.clear();
        Game g = new Game();
        Game.list.add(g);
        HomeScreen a = new HomeScreen();
        if (op == SaveUi.CREATE_EXPORT) SaveUi.backup(a, g);
        else { choice = op == SaveUi.PICK_IMPORT_DIR ? 1 : 0; SaveUi.importPick(a, g); }
        assert a.request == op;
        return a;
    }
    static HomeScreen recreate(HomeScreen a) throws Exception {
        a.nx.pendingNx = "card";
        a.addGames.pendingNsp = new File("update.nsp");
        Bundle b = a.save();
        assert "card".equals(b.getString("nx_card"));
        assert "update.nsp".equals(b.getString("nsp_input"));
        for (var f : SaveUi.class.getDeclaredFields())
            if (f.getType() == Game.class && java.lang.reflect.Modifier.isStatic(f.getModifiers())) f.set(null, null);
        Game.list.set(0, new Game());
        HomeScreen next = new HomeScreen();
        next.restore(b);
        assert "card".equals(next.nx.pendingNx);
        assert a.addGames.pendingNsp.equals(next.addGames.pendingNsp);
        return next;
    }
    public static void main(String[] args) throws Exception {
        List<String> bad = new ArrayList<>();
        for (int op : new int[]{SaveUi.CREATE_EXPORT, SaveUi.PICK_IMPORT_ZIP, SaveUi.PICK_IMPORT_DIR}) {
            for (int mode = 0; mode <= 11; mode++) {
                HomeScreen a = pick(op);
                if (mode == 0) a = recreate(a);
                if (mode == 1) a = new HomeScreen();
                if (mode == 2) Game.list.clear();
                if (mode == 3) Game.list.get(0).packDir = "changed";
                if (mode == 4) uid = "second";
                if (mode == 5) folder = "changed";
                if (mode == 6) { a.result(op, 0, null); assert a.error == null && a.action == 0; }
                if (mode == 7) a.result(999, RESULT_OK, new Intent(0));
                if (mode == 8) Game.list.get(0).gameDir = "other";
                if (mode == 9) Game.list.get(0).titleId = "other";
                if (mode == 10) folder = null;
                if (mode == 11) Game.list.get(0).owner = "changed";
                a.result(op, RESULT_OK, new Intent(0));
                boolean valid = mode == 0 || mode == 7;
                if (valid ? a.action != op || a.error != null : a.action != 0 || a.error == null)
                    bad.add(op + "/" + mode + " action=" + a.action + " error=" + a.error);
                if (valid) {
                    a.action = 0;
                    a.result(op, RESULT_OK, new Intent(0));
                    assert a.action == 0 && a.error != null;
                }
                uid = "first"; folder = "save";
            }
        }
        HomeScreen a = pick(SaveUi.CREATE_EXPORT);
        a.result(SaveUi.PICK_IMPORT_ZIP, RESULT_OK, new Intent(0));
        if (a.action != 0 || a.error == null) bad.add("different operation");
        a = pick(SaveUi.CREATE_EXPORT);
        a.result(SaveUi.CREATE_EXPORT, RESULT_OK, null);
        if (a.action != 0 || a.error == null) bad.add("missing URI");
        Provider p = new Provider();
        SaveUi.write(p, new Uri(), new SaveUi());
        assert Arrays.equals(p.bytes.toByteArray(), new byte[]{1});
        p.bytes.write(2);
        SaveUi.write(p, new Uri(), new SaveUi());   // the picker itself asked before giving a file that exists: it is replaced whole
        assert Arrays.equals(p.bytes.toByteArray(), new byte[]{1});
        assert bad.isEmpty() : bad;
    }
}
'''
        with tempfile.TemporaryDirectory() as d:
            test = Path(d) / 'HomeScreen.java'
            test.write_text(src)
            r = subprocess.run(['java', '-ea', str(test)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
