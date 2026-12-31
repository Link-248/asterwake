"""Stop the launcher's save operations after each file change, without running finally blocks.
A fresh JVM takes the game's lock, selects its save and finishes the journals as at a game start.
Run from source with python3 app/tests/test_android_save_stops.py.
"""
from pathlib import Path
import itertools
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import launcher_src

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'app/tests'))
import javatext  # noqa: E402

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
UID = '0' * 31 + '2'
ID = '040074A01BF12000'
APP = 'files/saves/' + ID
PRIV = 'files/save/' + ID
U = '_user_' + UID
D = '_device'


def read(name):
    return (SRC / (name + '.java')).read_text(encoding='utf8')


def section(name, start, end):
    s = read(name)
    a = s.index(start)
    return s[a:s.index(end, a)]


def instrument(name, src, offset=0):
    # Preserve short circuiting and the original return values.
    calls = (
        r'(?:new File\(backups, n \+ MANIFEST\)'
        r'|marker\(b, [12]\)|setFile\(save\)|\b\w+)'
        r'\.(?:mkdirs?|delete|renameTo)\(\w*\)'
    )
    out = []
    for i, line in enumerate(src.splitlines(), offset + 1):
        label = name + ':' + str(i)

        def hook(m, label=label):
            op = m[0]
            receiver = op.rsplit('.', 1)[0]
            return ('Cut.hit(' + op + ', "' + label + ' '
                    + op + ' " + ' + receiver + ')')

        changes = re.findall(r'\.(?:mkdirs?|delete|renameTo)\(', line)
        line, count = re.subn(calls, hook, line)
        if len(changes) != count:
            raise AssertionError(f'uninstrumented file change at {label}')
        line = re.sub(r'new FileOutputStream\((\w+)\)',
                      r'new Cut.Out(\1)', line)
        for op in ('c = new RandomAccessFile(f, "rw").getChannel();',
                   'out.getFD().sync();', 'c.force(true);'):
            line = line.replace(
                op, op + ' Cut.tick("' + label + ' sync/open");')
        line = line.replace('dirSync(to);', 'Cut.sync(to);').replace('SaveStore.dirSync(app);', 'Cut.sync(app);')
        line = line.replace('String[] names = dir.list();', 'String[] names = Cut.list(dir);')
        out.append(line)
    return '\n'.join(out)


JAVA = r'''
package dev.nxnative.android;

import java.io.*;
import java.nio.file.Files;

class Context {}

class Tx {
    static String s(String format, Object... args) { return String.format(format, args); }
}
class BuildConfig { static final boolean NX_PLAY = false; }

class Game {
    String gameDir = new File("games/dump").getAbsolutePath();
    String titleId = "@ID@";
    String currentSaveId() { return titleId; }  // The fixture has one standalone application.
}

class Prefs {
    static File done = new File("done");
    static String user = Users.FIRST;
    static Prefs of(Context c) { return new Prefs(); }

    String getString(String k, String d) {
        if (k.equals("users"))
            return Users.FIRST+"\tA\n@UID@\tB\n";
        return k.equals("user_default") ? user : d;
    }

    int getInt(String k,int d) { return d; }
    Prefs edit() { return this; }
    Prefs putString(String k,String v) { return this; }
    Prefs putInt(String k,int v) { return this; }
    void apply() {}

    static String folder(Context c,String k) { return null; }

    static boolean saveInitialized(Context c, String id) {
        return new File("initialized").isFile() || migratedFrom(c, id) != null;
    }

    static boolean markSaveInitialized(Context c, String id) {
        try {
            Files.writeString(new File("initialized").toPath(), id);
            Cut.tick("save preference");
            return true;
        } catch (IOException e) { return false; }
    }

    @old@

    static String migratedFrom(Context c,String id) {
        try {
            return done.isFile() ? Files.readString(done.toPath()) : null;
        } catch (IOException e) {
            throw new UncheckedIOException(e);
        }
    }

    static void migratedFrom(Context c,String id,String path) {
        try {
            Files.writeString(done.toPath(),path);
            Cut.tick("migration preference");
        } catch (IOException e) {
            throw new UncheckedIOException(e);
        }
    }
}

class AppStorage {
    static File root(Context c) {
        return new File("files").getAbsoluteFile();
    }
    @storage@
}

class GameFile {
    @errors@
}

class Folders {
    @folders@
}

public class Cut extends Context {
    static int at, count;

    static void tick(String op) {
        if (at > 0 && ++count == at) {
            System.out.println(op);
            System.out.flush();
            Runtime.getRuntime().halt(73);
        }
    }

    static boolean hit(boolean ok,String op) {
        if (ok) tick(op);
        return ok;
    }

    static class Out extends FileOutputStream {
        final File f;
        boolean closed;

        Out(File file) throws IOException {
            super(file);
            f=file;
            tick("open "+f);
        }

        @Override public void write(byte[] b) throws IOException {
            write(b,0,b.length);
        }

        @Override public void write(byte[] b,int i,int n)
                throws IOException {
            super.write(b,i,n);
            tick("write "+f);
        }

        @Override public void close() throws IOException {
            if (!closed) {
                closed=true;
                super.close();
                tick("close "+f);
            }
        }
    }

    static File failSync, failList;
    static String fault;
    static String[] list(File dir) {
        if (!dir.equals(failList)) return dir.list();
        failList = null;
        if (fault.equals("failVerify")) at = count + 1;  // stop at the next file change after readback failed
        return null;
    }

    static void sync(File f) throws IOException {
        SaveStore.dirSync(f);
        if (!f.equals(failSync) || !SaveMigrate.hasSave(f)) return;
        if (fault.equals("failVerify")) {
            failList = f;    // cannot read back the published main save
            return;
        }
        if (fault.equals("failParent")) failList = f.getParentFile();
        throw new IOException("storage error after move");
    }

    Context act = this;
    static SaveStore.Lock saveLock;

    @lock@
    @mkdir@
    @start@
    @hasSave@

    public static void main(String[] args) throws Exception {
        Cut c = new Cut();
        Game g = new Game();
        File app = AppStorage.save(c,g.titleId);
        File dump = new File(g.gameDir);
        File bk = new File("bk");
        File from = new File("input");
        String mode = args[0];
        at = Integer.parseInt(args[1]);
        if (args.length > 2 && args[2].startsWith("fail")) {
            failSync = app;
            fault = args[2];
        }
        if ((args.length > 2 ? args[2] : mode).startsWith("user"))
            Prefs.user="@UID@";

        if (mode.equals("moved")) {
            if (SaveMigrate.migrate(Prefs.oldSaveDefault(dump,g.titleId),app).state != SaveMigrate.State.COPIED)
                throw new AssertionError("move failed");
            return;  // last rename, before remembering the copy
        }
        if (mode.equals("boot") || mode.startsWith("copy") || mode.startsWith("recover")) {
            File base = c.saveDir(
                dump,g.titleId,null);

            if (mode.equals("boot")) {
                File u = Users.saveDir(base,"@UID@");

                // hle_fs.c mounts the selected user and shared device.
                // It keeps .new until the journal has been recovered.
                for (File p : new File[] {Users.activeSave(c,base), SaveStore.device(base)}) {
                    SaveStore.recoverPart(p);
                    if (SaveStore.marker(p,1).exists() || SaveStore.marker(p,2).exists())
                        throw new AssertionError("unfinished mount");
                    SaveStore.deleteTree(new File(p+".work"));
                    SaveStore.deleteTree(new File(p+".new"));
                }

                if (SaveStore.pending(base) || SaveStore.pending(u)
                        || SaveStore.pending(AppStorage.firstSave(c,g.titleId)))
                    throw new AssertionError("pending journal");

                if (!Folders.save(c,g).equals(base))
                    throw new AssertionError("different folders");

                // A backup visible to the player must verify.
                int verified = 0;
                for (SaveStore.Backup b : SaveStore.list(bk)) {
                    SaveStore.source(b.dir);
                    verified++;
                }
                if (verified == 0 && (new File(bk,"manual").exists()
                        || new File(bk,"one-before-restore").exists()))
                    throw new AssertionError("unreadable backup");

                System.out.println(base);
            }
        } else if (mode.equals("swap")) {
            try (SaveStore.Lock l = SaveStore.lock(app)) {
                File next = new File(app + ".new");
                SaveStore.copyTree(from,next);
                SaveStore.swap(next,app);
            }
        } else if (mode.startsWith("backup")) {
            if (!hasSave(Folders.userSave(c,g)))
                throw new AssertionError("no save to back up");
            SaveStore.backup(Folders.userSave(c,g),bk,"manual");
        } else {
            SaveStore.restore(
                from,Folders.userSave(c,g),bk,"one");
        }
    }
}
'''


def sources():
    j = JAVA.replace('@ID@', ID).replace('@UID@', UID)
    pieces = [
        ('old', 'Prefs',
         'static java.io.File oldSaveDefault(', '/** The old default save folder whose'),
        ('hasSave', 'SaveUi',
         'private static boolean hasSave(', 'static void backup('),
        ('storage', 'AppStorage',
         'static File save(', '/** The folder that holds'),
        ('errors', 'GameFile',
         'static boolean saveLocked(', '/** The index'),
        ('folders', 'Folders',
         'static File save(', '/** The default save folder'),
        ('lock', 'SaveChoice',
         'private static File saveLocked;', '\n}'),
        ('mkdir', 'GameEnv',
         'static File mkdirs(', '/**'),
        ('start', 'SaveChoice',
         'private String saveHow', 'void note(File save)'),
    ]
    for key, name, start, end in pieces:
        code = section(name, start, end).replace('GameEnv.mkdirs(', 'mkdirs(')
        # Remove only the Android notification calls.
        code = re.sub(r'(?m)^ *act\.showStartupWarning.*$', '', code)
        offset = read(name).split(start, 1)[0].count('\n')
        j = j.replace('@' + key + '@',
                      instrument(name, code, offset))

    yield 'Cut', javatext.inline(j)
    yield 'Users', read('Users').replace(
        'import android.content.Context;', '')

    for name in ('SaveMigrate', 'SaveStore'):
        s = read(name).replace(
            'private static boolean recoverPart(',
            'static boolean recoverPart(')
        yield name, instrument(name, s)


def tree(p):
    return {
        str(f.relative_to(p)): f.read_bytes() if f.is_file() else None
        for f in p.rglob('*')
    }


def fill(p, files):
    p.mkdir(parents=True, exist_ok=True)
    for k, v in files.items():
        if v is not None:
            (p / k).parent.mkdir(parents=True, exist_ok=True)
            (p / k).write_bytes(v)


def fixture(r, mode):
    def old(k):
        return {'slot': k+b'0', 'obsolete': k+b'1'}

    def new(k):
        # More than one SaveStore copy buffer.
        return {
            'slot': k+b'2',
            'sub': None,
            'sub/other': (k+b'3')*33000,
        }

    m, d, u = map(old, (b'M', b'D', b'U'))
    a, b, c = map(new, (b'M', b'D', b'U'))
    copying = mode.startswith('copy')
    base = PRIV if copying or mode.startswith('private') else APP

    # Automatic undo of a pair that added an account to a device-only save.
    if mode == 'clearMain':
        a = {}
    if mode == 'userClearMain':
        c = {}
    if mode == 'userMissing':
        u = {}
    if mode == 'userMissingDevice':
        d = {}

    if mode == 'private':
        d, u = {}, {}
        a = {'replacement': b'private-new'}

    if mode == 'single':
        # A stop before the previous restore's set left this copy.
        d = {}
        fill(r/(APP+D+'.restore'), {'other': b'stale'})

    if mode in ('copyDevice', 'copyOnlyUser'):
        m = {}
        fill(r/('games/save-seed/'+ID), {'seed': b'new game'})

    if mode == 'copyOnlyUser':
        d = {}

    if mode == 'backupStale':
        partial = r/'bk/.partial-previous'
        fill(partial/'main', {'only': b'previous-revision'})
        os.utime(partial, (1000000000, 1000000000))

    if copying and mode not in ('copyUsers', 'copyOnlyUser'):
        u = {}

    for suffix, files in zip(('', D, U), (m, d, u)):
        if files:
            fill(r/(base+suffix), files)

    if mode in ('copyDone', 'copyPrevious'):
        (r/'done').write_text('previous')

    if mode in ('copyRetry', 'copyPrevious'):
        # State left immediately after the device rename.
        fill(r/(APP+D), d)
        fill(r/('files/saves/.'+ID+'.migrate/main'), m)

    if copying or mode.startswith('backup'):
        goal = (m, d, u)
    elif mode == 'recoverClear':
        # A host clear was published. Stop again while the launcher finishes it.
        stage = r/(APP+'.new')
        (stage/'empty').mkdir(parents=True)
        (r/(APP+'.pend1')).write_text('clear\t' + str(stage))
        fill(r/(APP+'.re'), {'slot': b'earlier'})
        fill(r/(APP+'.old'), {'slot': b'other'})
        goal = ({'empty': None}, d, u)
    elif mode == 'recover':
        # Stop a second time, while finishing an older set with a
        # .pend1 for main and an intentionally empty device copy.
        rows = []
        for suffix, prev, nxt in (('', m, a), (D, d, {})):
            part = r/(APP+suffix)
            stage = r/(APP+suffix+'.restore')
            fill(stage, nxt)
            fill(r/('previous'+suffix), prev)
            rows.append(f'{part}\t{stage}\n')
        (r/(APP+'.restore-set')).write_text(''.join(rows))
        (r/(APP+'.pend1')).write_text(str(r/(APP+'.restore')))
        goal = (a, {}, u)
    elif mode.startswith('user'):
        fill(r/'input', c)
        if mode == 'userClear':
            b = {}
        if mode != 'user':
            fill(r/'input_device', b)
        goal = (m, d if mode == 'user' else b, c)
    else:
        fill(r/'input', a)
        if mode in ('pair', 'clear', 'clearMain', 'privateClear'):
            if mode in ('clear', 'privateClear'):
                b = {}
            fill(r/'input_device', b)
        else:
            b = d
        goal = (a, b, u)

    fill(r/'unrelated', {'keep': b'unique'})
    return (m, d, u), goal


def payloads(r):
    return {v for v in tree(r).values() if v is not None}


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class SaveStops(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.classes = t = Path(tmp.name).resolve()
        files = []

        for name, s in sources():
            f = t/(name+'.java')
            f.write_text(s, encoding='utf8')
            files.append(str(f))

        subprocess.run(
            ['javac', '-encoding', 'UTF-8', '-d', str(t), *files],
            check=True)

    def test_clear_with_seed(self):
        cmd = ['java', '-cp', str(self.classes), 'dev.nxnative.android.Cut']
        for n in itertools.count(1):
            with tempfile.TemporaryDirectory(dir=self.classes) as wd:
                r = Path(wd)
                fill(r/APP, {'slot': b'old'})
                fill(r/('games/save-seed/'+ID), {'slot': b'seed'})
                stage = r/(APP+'.restore')
                stage.mkdir()
                (r/(APP+'.restore-set')).write_text(f'clear\t1\n{r/APP}\t{stage}\n')
                stop = subprocess.run(cmd+['recover', str(n)], cwd=r, capture_output=True, text=True)
                self.assertIn(stop.returncode, (0, 73), stop.stderr)
                subprocess.run(cmd+['boot', '0'], cwd=r, check=True, capture_output=True)
                with self.subTest(step=n, cut=stop.stdout.strip()):
                    self.assertEqual(tree(r/APP), {})
                if stop.returncode == 0:
                    self.assertGreater(n, 1)
                    print('clear with seed', n-1, 'file steps')
                    break

    def test_unrecorded_clear(self):
        cmd = ['java', '-cp', str(self.classes), 'dev.nxnative.android.Cut', 'boot', '0']
        with tempfile.TemporaryDirectory(dir=self.classes) as wd:
            r = Path(wd)
            fill(r/APP, {'slot': b'played'})
            fill(r/('games/save-seed/'+ID), {'slot': b'seed'})
            stage, record = r/(APP+'.restore'), r/(APP+'.restore-set')
            stage.mkdir()
            record.write_text(f'clear\t1\n{r/APP}\t{stage}\n')
            (r/'initialized').mkdir()  # preference write fails
            out = subprocess.run(cmd, cwd=r, text=True, capture_output=True)
            self.assertNotEqual(out.returncode, 0)
            self.assertIn(f'cannot record the save in {r/APP}', out.stderr)
            self.assertTrue(record.is_file())
            self.assertEqual(tree(r/APP), {'slot': b'played'})
            (r/'initialized').rmdir()
            subprocess.run(cmd, cwd=r, check=True, capture_output=True)
            self.assertEqual(tree(r/APP), {})

    def test_unrecorded_seed(self):
        cmd = ['java', '-cp', str(self.classes), 'dev.nxnative.android.Cut', 'boot', '0']
        with tempfile.TemporaryDirectory(dir=self.classes) as wd:
            r = Path(wd)
            fill(r/('games/save-seed/'+ID), {'slot': b'seed'})
            (r/'initialized').mkdir()  # preference write fails after the copy
            out = subprocess.run(cmd, cwd=r, text=True, capture_output=True)
            self.assertNotEqual(out.returncode, 0)
            self.assertIn(f'cannot record the save in {r/APP}', out.stderr)
            self.assertEqual(tree(r/APP), {'slot': b'seed'})
            self.assertFalse((r/PRIV).exists())

    def test_after_clear(self):
        cmd = ['java', '-cp', str(self.classes), 'dev.nxnative.android.Cut', 'boot', '0']
        for start in ('private', 'seed', 'existing', 'previous', 'interrupted'):
            with self.subTest(start=start), tempfile.TemporaryDirectory(dir=self.classes) as wd:
                r = Path(wd)
                app, seed = r/APP, r/('games/save-seed/'+ID)
                if start in ('private', 'previous'):
                    fill(r/PRIV, {'slot': b'private'})
                if start in ('existing', 'interrupted'):
                    fill(app, {'slot': b'played'})
                if start in ('seed', 'existing', 'interrupted'):
                    fill(seed, {'slot': b'seed'})
                if start == 'interrupted':
                    stage = r/(APP+'.restore')
                    stage.mkdir()
                    (r/(APP+'.restore-set')).write_text(f'clear\t1\n{app}\t{stage}\n')
                if start == 'previous':
                    app.mkdir(parents=True)
                    (r/'done').write_text(str(r/PRIV))
                for launch in range(2):
                    result = subprocess.run(cmd, cwd=r, text=True, capture_output=True)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(Path(result.stdout.strip()), app)
                    if launch == 0 and start not in ('interrupted', 'previous'):
                        expected = {'private': b'private', 'seed': b'seed', 'existing': b'played'}
                        self.assertEqual(tree(app), {'slot': expected[start]})
                        (app/'slot').unlink()   # the game committed an empty save
                    else:
                        self.assertEqual(tree(app), {}, 'resurrected a cleared slot')
                if start in ('private', 'previous'):
                    self.assertEqual(tree(r/PRIV), {'slot': b'private'})

    def test_two_players_after_move(self):
        cmd = ['java', '-cp', str(self.classes), 'dev.nxnative.android.Cut']
        old_default = 'games/saves-test/'+ID
        parts = ('', U, D)

        def read_save(root, base):
            return [tree(root/(base+s)) for s in parts]

        def boot(root, mode='boot'):
            out = subprocess.run(cmd+[mode, '0', 'user'], cwd=root, text=True, capture_output=True)
            self.assertEqual(out.returncode, 0, out.stderr)
            if mode == 'boot':
                self.assertEqual(Path(out.stdout.strip()), root/APP)

        for origin, interrupted in ((old_default, False), (PRIV, False), (old_default, True)):
            with self.subTest(origin=origin, interrupted=interrupted), tempfile.TemporaryDirectory(dir=self.classes) as wd:
                r = Path(wd)
                for suffix in parts:
                    fill(r/(origin+suffix), {'slot': (origin+suffix).encode()})
                    if origin != PRIV:
                        fill(r/(PRIV+suffix), {'slot': b'older'})
                loose = r/(APP+'-backups/manual')
                fill(loose, {'slot': b'loose'})

                old, private = read_save(r, origin), read_save(r, PRIV)
                boot(r, 'moved' if interrupted else 'boot')
                self.assertEqual(read_save(r, APP), old)
                (r/APP/'slot').unlink()
                (r/(APP+U)/'slot').write_bytes(b'newer')
                boot(r)
                self.assertEqual(read_save(r, APP), [{}, {'slot': b'newer'}, old[2]])
                for suffix in (U, D):
                    (r/(APP+suffix)/'slot').unlink()
                for _ in range(2):
                    boot(r)
                    self.assertEqual(read_save(r, APP), [{}, {}, {}])
                self.assertEqual(read_save(r, origin), old)
                self.assertEqual(read_save(r, PRIV), private)
                self.assertEqual(tree(loose), {'slot': b'loose'})

    def test_late_source(self):
        # An empty first start cannot retire an earlier save that was offline.
        cmd = ['java', '-cp', str(self.classes), 'dev.nxnative.android.Cut', 'boot', '0']
        for path in (PRIV, 'games/saves-test/'+ID):
            with self.subTest(path=path), tempfile.TemporaryDirectory(dir=self.classes) as wd:
                r = Path(wd)
                subprocess.run(cmd, cwd=r, check=True, capture_output=True)
                fill(r/path, {'slot': b'earlier'})
                subprocess.run(cmd, cwd=r, check=True, capture_output=True)
                self.assertEqual(tree(r/APP), {'slot': b'earlier'})

    def test_failure_before_move(self):
        cmd = ['java', '-cp', str(self.classes), 'dev.nxnative.android.Cut', 'boot', '0']
        with tempfile.TemporaryDirectory(dir=self.classes) as wd:
            r = Path(wd)
            old = r/('games/saves-test/'+ID)
            fill(old, {'slot': b'earlier'})
            block = r/(APP+'.lock')
            block.mkdir(parents=True)   # the destination cannot be locked yet
            first = subprocess.run(cmd, cwd=r, text=True, capture_output=True, check=True)
            self.assertEqual(Path(first.stdout.strip()), old)
            (old/'slot').write_bytes(b'new progress')
            block.rmdir()
            again = subprocess.run(cmd, cwd=r, text=True, capture_output=True, check=True)
            self.assertEqual(Path(again.stdout.strip()), r/APP)
            self.assertEqual(tree(r/APP), {'slot': b'new progress'})

    def test_sync_after_move(self):
        cmd = ['java', '-cp', str(self.classes), 'dev.nxnative.android.Cut', 'boot', '0']
        for source, suffix, fault in ((PRIV, '', 'failSync'), ('games/save-seed/'+ID, '', 'failSync'),
                                      (PRIV, D, 'failSync'), (PRIV, U, 'failSync'), (PRIV, U, 'failParent')):
            with self.subTest(source=source, part=suffix, fault=fault), tempfile.TemporaryDirectory(dir=self.classes) as wd:
                r = Path(wd)
                fill(r/(source+suffix), {'slot': b'earlier'})
                first = subprocess.run(cmd+[fault], cwd=r, text=True, capture_output=True)
                self.assertNotEqual(first.returncode, 0, 'playing a fallback after publication')
                self.assertIn('storage error after move', first.stderr)
                again = subprocess.run(cmd, cwd=r, text=True, capture_output=True, check=True)
                self.assertEqual(Path(again.stdout.strip()), r/APP)
                self.assertEqual(tree(r/(APP+suffix)), tree(r/(source+suffix)))

    def test_interrupted_verification(self):
        cmd = ['java', '-cp', str(self.classes), 'dev.nxnative.android.Cut', 'boot', '0']
        for parts in (('',), ('', U, D)):
            with self.subTest(parts=parts), tempfile.TemporaryDirectory(dir=self.classes) as wd:
                r = Path(wd)
                for suffix in parts:
                    fill(r/(PRIV+suffix), {'slot': b'played'+suffix.encode(), 'index': b'earlier'})
                files = [tree(r/(PRIV+s)) for s in parts]
                first = subprocess.run(cmd+['failVerify'], cwd=r, text=True, capture_output=True)
                self.assertEqual(first.returncode, 73, first.stderr)
                for _ in range(2):
                    again = subprocess.run(cmd, cwd=r, text=True, capture_output=True, check=True)
                    self.assertEqual(Path(again.stdout.strip()), r/APP)
                    self.assertEqual([tree(r/(APP+s)) for s in parts], files)
                    self.assertEqual([tree(r/(PRIV+s)) for s in parts], files)

    def test_private(self):
        self.check('private', 'privateClear')

    def test_copy(self):
        self.check('copy', 'copyDevice', 'copyRetry', 'copyDone', 'copyUsers')

    def test_restore(self):
        self.check('pair', 'clear', 'clearMain')

    def test_restart(self):
        self.check('single', 'recover', 'recoverClear', 'copyOnlyUser', 'copyPrevious')

    def test_user(self):
        self.check('user', 'userDevice', 'userClear', 'userClearMain', 'userMissing', 'userMissingDevice')

    def test_backup_and_swap(self):
        self.check('backup', 'backupStale', 'swap')

    def check(self, *cases):
        t = self.classes
        # Two short-lived JVMs per step. Keep their compiler threads small.
        cmd = ['java', '-XX:ActiveProcessorCount=2', '-XX:TieredStopAtLevel=1',
               '-cp', str(t), 'dev.nxnative.android.Cut']
        for mode in cases:
            for n in itertools.count(1):
                with tempfile.TemporaryDirectory(dir=t) as wd:
                    r = Path(wd)
                    before, goal = fixture(r, mode)

                    # Expected bytes live only in the parent
                    # process. They cannot rescue a lost file.
                    keep = {
                        v for k, v in tree(r).items()
                        if k not in ('done', APP+'.restore-set', APP+'.pend1') and v is not None
                    }
                    # A game commit supersedes the old revision. A stale
                    # partial is not a finished backup. Check the point
                    # at which each may go, below.
                    if mode in ('swap', 'recoverClear'):
                        keep.difference_update(before[0].values())
                    if mode == 'backupStale':
                        keep.discard(b'previous-revision')

                    a = subprocess.run(
                        cmd+[mode, str(n)], cwd=r,
                        capture_output=True, text=True)
                    self.assertIn(a.returncode, (0, 73), a.stderr)
                    done = a.returncode == 0
                    lost = keep - payloads(r)
                    # A published journal commits the entire operation.
                    pending = any((r/(p+s)).exists()
                                  for p in (APP, APP+U, APP+D, PRIV)
                                  for s in ('.restore-set', '.pend1', '.pend2'))
                    with self.subTest(case=mode, step=n, after=a.stdout.strip() or 'return'):
                        if mode == 'swap':
                            # At the first deletion the entire replacement
                            # must already exist. Stage 2 moves it one file
                            # at a time from .new into the live folder.
                            committed = tree(r/APP)
                            staged = tree(r/(APP+'.new'))
                            if committed != before[0]:
                                replacement = committed | staged
                                for k, v in goal[0].items():
                                    self.assertEqual(replacement[k], v)
                        if mode == 'backupStale':
                            old = r/'bk/.partial-previous/main/only'
                            if old.exists():
                                self.assertEqual(old.read_bytes(), b'previous-revision')
                            else:
                                self.assertTrue((r/'bk/manual.manifest.tsv').is_file())
                                self.assertEqual((tree(r/'bk/manual/main'),
                                                  tree(r/'bk/manual/device')), before[:2])

                    boot = subprocess.run(
                        cmd+['boot', '0', mode], cwd=r,
                        capture_output=True, text=True)

                    with self.subTest(
                            case=mode, step=n,
                            after=a.stdout.strip() or 'return'):
                        self.assertEqual(
                            boot.returncode, 0, boot.stderr)

                        root = boot.stdout.strip()
                        live = tuple(
                            tree(Path(root+x))
                            for x in ('', D, U))

                        allowed = [goal] if done or pending or mode.startswith('recover') else [before, goal]
                        wrong = [
                            k for k, x, y in zip('MDU', live, goal)
                            if x != y
                        ]

                        self.assertTrue(
                            any(live) and live in allowed,
                            'wrong parts '+str(wrong))

                        self.assertFalse(
                            lost | (keep-payloads(r)),
                            'lost unique bytes')

                        self.assertFalse(
                            tree(Path(root+U+D)),
                            'device under wrong name')

                        self.assertEqual(
                            tree(r/'unrelated'),
                            {'keep': b'unique'})

                        if mode.startswith('copy'):
                            self.assertEqual(Path(root), r/APP)
                            self.assertEqual(
                                tuple(tree(r/(PRIV+x))
                                      for x in ('', D, U)),
                                before)
                            self.assertEqual((r/'done').read_text(), str(r/PRIV))
                            self.assertFalse((r/('files/saves/.'+ID+'.migrate')).exists())
                            self.assertFalse((r/('files/saves/.'+ID+'.migrate.manifest.tsv')).exists())

                        if mode.startswith('backup'):
                            p = r/'bk/manual'
                            if p.exists() or done:
                                self.assertTrue(
                                    (r/'bk/manual.manifest.tsv')
                                    .is_file())
                                self.assertEqual(
                                    (tree(p/'main'),
                                     tree(p/'device')),
                                    before[:2])

                        if mode == 'recoverClear':
                            self.assertEqual(tree(r/(APP+'.re')), {'slot': b'earlier'})
                            self.assertEqual(tree(r/(APP+'.old')), {'slot': b'other'})

                        if mode in ('pair', 'clear', 'clearMain', 'single') or mode.startswith(('private', 'user')):
                            if pending or live != before or done:
                                p = r/'bk/one-before-restore'
                                self.assertTrue((r/'bk/one-before-restore.manifest.tsv').is_file())
                                self.assertEqual(tree(p/'main'), before[2 if mode.startswith('user') else 0])
                                self.assertEqual(tree(p/'device'), before[1])
                                if mode in ('userMissing', 'userMissingDevice'):
                                    self.assertTrue((p/'main').is_dir() and (p/'device').is_dir())

                    # The first run that reaches return proves
                    # that every preceding stop was exercised.
                    if done:
                        self.assertGreater(n, 1)
                        print(mode, n-1, 'file steps')
                        break


if __name__ == '__main__':
    unittest.main()
