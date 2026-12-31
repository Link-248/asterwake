"""The Android launcher's save backup / restore (SaveStore.java: verified copies of the save and its device save, the automatic backup before a restore, the lock, the
roll-forward journal it shares with the host's plat_rename_swap) and its game table (Profile.java), on the JVM: javac compiles them with a stub BuildConfig and
app/src/jvmtest's LauncherJvmTest. Also: the lock held by another process, and the journal's recovery rules checked against the host's own plat_swap_recover
(its swap code cut out of runtime/base/plat_android.c and compiled for the local POSIX host), case by case, so the two sides keep one format and one set of rules.
Skipped without a JDK (the C half: without cc)."""
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

REPO = Path(__file__).resolve().parents[2]
WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/LauncherJvmTest.java'
RES = REPO / 'app/src/main/res/values/strings.xml'   # the labels LauncherJvmTest checks (Profile.renderOutLabel)
PLAT = REPO / 'runtime/base/plat_android.c'
STUB = '''package dev.nxnative.android;
public final class BuildConfig {
    public static final String NX_FPS_PLANS = "";
    public static final String NX_PROFILES = "040074A01BF12000\\tDonkey Kong Bananza\\t22852\\tabcdef012345\\t458752 main=aa";
}
'''
# glibc declares nftw and FTW_DEPTH / FTW_PHYS only with the XSI declarations on
HARNESS = '''#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include <stdatomic.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define LOG(...) (printf(__VA_ARGS__), printf("\\n"))
#define LOGQ(g, ...) LOG(__VA_ARGS__)
#define LOG_ON(g) 1
#define MAX_MOUNT 512
#include "base/swap_tree.h"
%s
int main(int argc, char **argv) {
    (void)argc;
    if (recover_commit_set(argv[1])) LOG("[RED] refused save list");
    else plat_swap_recover(argv[1]);
    return 0;
}
'''


def swap_code():
    """Both host journals, without plat_rename_swap (Linux's renameat2)."""
    s = PLAT.read_text()
    a = s.index('static int swap_marker('); b = s.index('// Linux keeps an application')
    code = re.sub(r'int plat_rename_swap\(.*?\n}\n', '', s[a:b], flags=re.S)
    fs = (REPO / 'runtime/files/hle_fs.c').read_text()
    return code + fs[fs.index('// Commit durability.'):fs.index('static int commit_pending;')]


def tree(d):
    """{relative path: bytes or None for a folder} of everything under d (and beside it: the save's markers and siblings); d's own path in a marker reads ROOT, and the
    launcher's lock file (the host takes none) is left out"""
    out = {}
    for p in sorted(Path(d).rglob('*')):
        if p.name.endswith('.lock'): continue
        out[str(p.relative_to(d))] = None if p.is_dir() else p.read_bytes().replace(str(d).encode(), b'ROOT')
    return out


def scenarios(root):
    """name → a function making that state under root/<name>; returns the save folder"""
    def base(r, tag='old'):
        s = r / 'saves/040074A01BF12000'; s.mkdir(parents=True)
        (s / 'slot0.bin').write_text('slot0 ' + tag); (s / 'stale.bin').write_text('stale'); return s

    def copy(s, suffix, files):
        a = Path(str(s) + suffix)
        for k, v in files.items(): (a / k).parent.mkdir(parents=True, exist_ok=True); (a / k).write_text(v)
        return a

    def pend1(r):
        s = base(r); a = copy(s, '.restore', {'slot0.bin': 'new', 'd/x.bin': 'x'}); Path(str(s) + '.pend1').write_text(str(a)); return s

    def pend2_partial(r):
        s = base(r); a = copy(s, '.new', {'slot0.bin': 'newer', 'c.bin': 'c'}); (s / 'stale.bin').unlink()
        Path(str(s) + '.pend2').write_text(str(a)); (a / 'c.bin').rename(s / 'c.bin'); return s

    def empty_pend2(r):
        s = base(r); a = copy(s, '.new', {'only.bin': 'only'}); Path(str(s) + '.pend1').write_text(str(a)); Path(str(s) + '.pend2').write_text(''); return s

    def pend1_gone(r):
        s = base(r); Path(str(s) + '.pend1').write_text(str(s) + '.new'); return s

    def foreign(r):
        s = base(r); f = r / 'foreign'; f.mkdir(); (f / 'keep.bin').write_text('keep'); Path(str(s) + '.pend1').write_text(str(f)); return s

    def foreign_dir(r):
        s = base(r); f = r / 'elsewhere' / (s.name + '.new'); f.mkdir(parents=True); (f / 'keep.bin').write_text('keep')
        Path(str(s) + '.pend1').write_text(str(f)); return s

    def both_markers(r):   # a stop after .pend2 was written and before .pend1 went: .pend1 must go before stage 2
        s = base(r); a = copy(s, '.new', {'slot0.bin': 'new'}); (s / 'stale.bin').unlink()
        Path(str(s) + '.pend1').write_text(str(a)); Path(str(s) + '.pend2').write_text(str(a)); return s

    def emptied_copy(r):   # what an older recovery left by stopping after its stage 2, before deleting .pend1: stage 1 against the emptied a would delete the save
        s = base(r, 'new'); a = Path(str(s) + '.new'); (a / 'd/e').mkdir(parents=True); Path(str(s) + '.pend1').write_text(str(a)); return s

    def emptied_restore(r):
        s = base(r, 'new'); a = Path(str(s) + '.restore'); a.mkdir(); Path(str(s) + '.pend1').write_text(str(a)); return s

    def clear(r):   # the launcher finished stage 1 under the restore set and handed off an intentionally empty part
        s = r / 'saves/040074A01BF12000_device'; s.mkdir(parents=True)
        a = Path(str(s) + '.restore'); (a / 'empty').mkdir(parents=True); Path(str(s) + '.pend2').write_text(str(a)); return s

    def clear_back(r):   # one old slot moved aside, .pend2 still points back
        s = base(r); a = Path(str(s) + '.new'); a.mkdir()
        undo = Path(str(s) + '.re'); undo.mkdir(); (s / 'slot0.bin').rename(undo / 'slot0.bin')
        Path(str(s) + '.pend1').write_text(str(a)); Path(str(s) + '.pend2').write_text(str(undo)); return s

    def clear_done(r):   # the decision changed, the old files still stand beside the save
        s = base(r); s.rename(Path(str(s) + '.re')); s.mkdir()
        a = Path(str(s) + '.new'); (a / 'empty').mkdir(parents=True); Path(str(s) + '.pend2').write_text(str(a)); return s

    def clear_slots(r, case):
        s = base(r)
        copy(s, '.re', {'keep': 'earlier'})
        a = Path(str(s) + ('.restore' if case in ('restore', 'trailing') else '.new'))
        if case == 'link':
            (r / 'other').mkdir()
            a.symlink_to(r / 'other')
        elif case != 'missing':
            (a / 'empty').mkdir(parents=True)
        if case == 'occupied':
            (a / 'unexpected').write_text('keep')
        if case in ('deleting', 'moving'):
            (s / 'slot0.bin').unlink()
        if case == 'moving':
            (s / 'stale.bin').unlink()
        marker = '.pend2' if case == 'moving' else '.pend1'
        tail = {'trailing': '/', 'nul': '\0damaged', 'padding': '\0', 'space': ' '}.get(case, '')
        Path(str(s) + marker).write_text('clear\t' + ('' if case == 'short' else str(a) + tail))
        return s

    def user_restore(r):
        s = r / 'saves/040074A01BF12000_user_00000000000000000000000000000002'; s.mkdir(parents=True)
        (s / 'first').write_text('moved')
        a = copy(s, '.restore', {'second': 'next'}); Path(str(s) + '.pend2').write_text(str(a)); return s

    def legacy_old(r):
        s = base(r); o = Path(str(s) + '.old'); shutil.move(str(s), str(o)); return s

    def own_old(r):   # beside a save that is there: the player's own backup
        s = base(r); shutil.copytree(s, str(s) + '.old'); return s

    def group(r, case):
        s = base(r)
        user = '_user_' + '0' * 31 + '2'
        main = copy(s, '.new', {'slot0.bin': 'new', 'd/x': 'x'})
        dev = copy(s, '_device', {'old': 'device'})
        copy(s, '_device.new', {'slot': 'new device'})
        copy(s, user, {'old': 'user'})
        copy(s, user + '.new', {'slot': 'new user'})
        record = 'commit\t3\nmain\n_device\n' + user + '\n'
        suffix = '.commit-set'
        if case == 'deleting': (s / 'stale.bin').unlink()   # killed part way through stage 1
        if case in ('moving', 'nested_link'):
            suffix = '.commit-move'
            (s / 'stale.bin').unlink(); (dev / 'old').unlink(); (Path(str(s) + user) / 'old').unlink()
            (main / 'slot0.bin').replace(s / 'slot0.bin')
            if case == 'nested_link':
                keep = r / 'keep'; keep.mkdir(); (keep / 'x').write_text('mine')
                (s / 'd').symlink_to(keep, target_is_directory=True)
        if case == 'short': record = 'commit\t3\nmain\n_device\n'
        if case == 'duplicate': record = 'commit\t2\nmain\nmain\n'
        if case == 'foreign': record = 'commit\t2\nmain\n../foreign\n'
        if case == 'missing': shutil.rmtree(str(s) + user + '.new')
        if case == 'link':
            d = Path(str(dev) + '.new')
            d.rename(r / 'keep'); d.symlink_to(r / 'keep', target_is_directory=True)
        if case == 'conflict': Path(str(s) + '.commit-move').write_text(record)
        Path(str(s) + suffix).write_text(record)
        return s

    return {'clear_back': clear_back, 'clear_done': clear_done,
            **{'slots_' + c: lambda r, c=c: clear_slots(r, c) for c in ('start', 'deleting', 'moving', 'missing', 'occupied', 'link', 'restore', 'trailing', 'nul', 'padding', 'short', 'space')},
            'own_old': own_old, 'pend1': pend1, 'pend2_partial': pend2_partial, 'empty_pend2': empty_pend2, 'pend1_gone': pend1_gone, 'foreign': foreign, 'foreign_dir': foreign_dir,
            'legacy_old': legacy_old, 'both_markers': both_markers, 'emptied_copy': emptied_copy, 'emptied_restore': emptied_restore, 'clear': clear, 'user_restore': user_restore,
            **{'group_' + c: lambda r, c=c: group(r, c) for c in ('start', 'deleting', 'moving', 'short', 'duplicate', 'foreign', 'missing', 'link', 'nested_link', 'conflict')}}


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class LauncherJvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        d = Path(cls.tmp.name)
        (d / 'stub').mkdir()
        (d / 'stub/BuildConfig.java').write_text(STUB)
        cls.classes = d / 'classes'
        subprocess.run(['javac', '-Xlint:all,-try', '-Werror', '-d', str(cls.classes), str(WORDS), str(SRC / 'SaveStore.java'), str(SRC / 'SaveMigrate.java'), str(SRC / 'Frontend.java'), str(SRC / 'Profile.java'), str(SRC / 'VersionExtras.java'), str(SRC / 'Streams.java'), str(TEST), str(d / 'stub/BuildConfig.java')],
                       check=True, capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def java(self, *args, **kw):
        return subprocess.run(['java', '-Dnx.res=' + str(RES), '-cp', str(self.classes), 'dev.nxnative.android.LauncherJvmTest', *map(str, args)], capture_output=True, text=True, **kw)

    def test_saves_and_profiles(self):
        with tempfile.TemporaryDirectory() as d:
            r = self.java(d)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith('ok '), r.stdout)

    def test_folder_sync(self):
        """Android's actual handler with open and fsync returning each storage error."""
        with tempfile.TemporaryDirectory() as t:
            r = self.java('sync', Path(t)/'missing/file')
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        app = (SRC / 'NxApp.java').read_text()
        code = app[app.index('        java.util.concurrent.atomic.AtomicBoolean warned'):app.index('        // Whether the process')]
        code = code.replace('android.util.Log', 'Log').replace('android.system.ErrnoException', 'ErrnoException')
        stub = r'''package dev.nxnative.android;
import java.io.*;
import static dev.nxnative.android.LauncherJvmTest.*;

class Sync {
    static class OsConstants {
        static int O_RDONLY, O_DIRECTORY, O_CLOEXEC;
        static int EINVAL=22, EOPNOTSUPP=95, EROFS=30, ENOSYS=38, EACCES=13, EPERM=1;
    }
    static class ErrnoException extends Exception {
        int errno;
        ErrnoException(int e) { errno = e; }
    }
    static class Os {
        static int fail, error, open;
        static FileDescriptor open(String name, int flags, int mode) throws ErrnoException {
            if (fail == 1) throw new ErrnoException(error);
            open++;
            return new FileDescriptor();
        }
        static void fsync(FileDescriptor fd) throws ErrnoException { if (fail == 2) throw new ErrnoException(error); }
        static void close(FileDescriptor fd) { open--; }
    }
    static class Log {
        static int warnings;
        static void w(String tag, String message, Exception e) { warnings++; }
    }
    static void syncErrors(File t) throws Exception {
        SaveStore.FolderSync real = SaveStore.syncFolder;
        int[] calls = {0};
        int count = 0;
        for (int k = 0; k <= count; k++) {
            File dir = new File(t, "test" + k), s = new File(dir, "save"), d = SaveStore.device(s), from = new File(dir, "incoming");
            write(new File(s, "old"), "a"); write(new File(d, "old"), "b");
            write(new File(from, "sub/new"), "c"); write(new File(SaveStore.device(from), "new"), "d");
            int fail = k;
            calls[0] = 0;
            SaveStore.syncFolder = f -> {
                if (++calls[0] == fail) throw new IOException("storage failed");
                if (f.equals(s) && new File(s, "sub").exists() && !new File(s, "sub/new").exists())
                    check(new File(s + ".restore/sub/new").isFile(), "new subfolder synced before the move");
            };
            try {
                SaveStore.restore(from, s, new File(dir, "backups"), "copy");
                check(fail == 0, "folder error reached the caller at " + k);
            } catch (IOException e) {
                check(fail != 0 && e.getMessage().contains("storage failed"), "unexpected failure " + e);
            } finally { SaveStore.syncFolder = real; }
            if (k == 0) { count = calls[0]; check(count > 0, "no sync during restore"); }
            boolean pending = SaveStore.pending(s);
            SaveStore.recover(s);
            boolean old = new File(s, "old").exists();
            check(!SaveStore.pending(s) && (!old || !pending && k > 0)
                    && s.list().length == 1 && d.list().length == 1
                    && text(new File(s, old ? "old" : "sub/new")).equals(old ? "a" : "c")
                    && text(new File(d, old ? "old" : "new")).equals(old ? "b" : "d"), "both parts agree after error " + k);
        }
    }

    public static void main(String[] args) throws Exception {
        File f = new File(args[0], "missing/file");
        try { SaveStore.dirSync(f); throw new AssertionError("missing directory"); } catch (IOException expected) {}
        syncErrors(new File(args[0], "sync"));
        @code@
        for (Os.fail = 1; Os.fail <= 2; Os.fail++) for (int e : new int[] {22,95,30,38,13,1,5,28}) {
            Os.error = e;
            boolean refused = false;
            try { SaveStore.dirSync(f); } catch (IOException ex) { refused = true; }
            if (refused != (e == 5 || e == 28) || Os.open != 0 || Log.warnings != 1) throw new AssertionError("errno " + e);
        }
    }
}
'''
        with tempfile.TemporaryDirectory() as d:
            f = Path(d) / 'Sync.java'
            f.write_text(stub.replace('@code@', code))
            subprocess.run(['javac', '-cp', self.classes, '-d', self.classes, f], check=True)
            subprocess.run(['java', '-cp', self.classes, 'dev.nxnative.android.Sync', d], check=True)

    def test_import_cleanup(self):
        """Drive the real staging, confirmation and restore callbacks with separate UI and worker queues."""
        ui = (SRC / 'SaveUi.java').read_text()
        home = (SRC / 'HomeScreen.java').read_text()
        main = (SRC / 'MainActivity.java').read_text()
        dialog = (SRC / 'Ui.java').read_text()
        code = ui[ui.index('    /** Runs work off'):ui.index('    private static boolean hasSave(')]
        code += ui[ui.index('    private static void stage('):ui.index('    private static String name(')]
        code += ui[ui.index('    private static void confirm('):ui.rindex('}')]
        danger = dialog[dialog.rindex('    static ', 0, dialog.index(' confirmDanger(')):dialog.rindex('}')]
        destroy = main[main.index('protected void onDestroy()'):main.index('super.onDestroy();')]
        stub = '''package dev.nxnative.android;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.function.*;
class Import {
    static File app, save, base, backups;
    static Path selected;
    static String mode, reason;
    static AlertDialog question;
    static boolean busy;
    static Queue<Runnable> workers = new ArrayDeque<>(), ui = new ArrayDeque<>();
    static class Thread {
        final Runnable job;
        Thread(Runnable job, String name) { this.job = job; }
        void start() { workers.add(job); }
    }
    static class Activity {}
    static class HomeScreen extends Activity {
        boolean dead;
        ContentResolver getContentResolver() { return new ContentResolver(); }
        boolean isFinishing() { return mode.equals("finishing"); }
        boolean isDestroyed() { return dead; }
        void runOnUiThread(Runnable r) { ui.add(r); }
        void error(String message) { throw new AssertionError(message); }
        @fields@
        void destroy() {
            @destroy@
            dead = true;
        }
    }
    static class Game { String name = "game"; String saveId() { return "owner"; } }
    static class Folders { static SaveStore.Target userSave(HomeScreen a, Game g) { return new SaveStore.Target(save, save); } }
    static class Uri {}
    static class AppStorage { static File root(HomeScreen a) { return app; } }
    static class ContentResolver {
        InputStream openInputStream(Uri doc) throws IOException {
            if (mode.equals("unreadable")) throw new IOException("read failed");
            return new ByteArrayInputStream(new byte[0]);
        }
    }
    static class R { static class string { static int @strings@; } static class color { static int bn_danger; } }
    static class Tx { static String s(int id, Object... args) { return ""; } }
    static class Toast { static int LENGTH_LONG; static Toast makeText(Object... args) { return new Toast(); } void show() {} }
    static class Button { void setTextColor(int color) {} void requestFocus() {} }
    static class GroupsDialog { static int theme(Activity a) { return 0; } static void danger(AlertDialog d) {} }
    static class AlertDialog {
        static int BUTTON_NEGATIVE, BUTTON_POSITIVE;
        BiConsumer<AlertDialog,Integer> accept;
        Consumer<AlertDialog> dismissed;
        Button getButton(int id) { return null; }
        void setOnShowListener(Consumer<AlertDialog> listener) {}
        void setOnDismissListener(Consumer<AlertDialog> listener) { dismissed = listener; }
        void show() { if (accept != null) question = this; }
        void dismiss() { if (dismissed != null) ui.add(() -> dismissed.accept(this)); }
    }
    static class PadFocus { static class Builder {
        AlertDialog d = new AlertDialog();
        Builder(Activity a) { if (((HomeScreen)a).dead) throw new AssertionError("dialog on destroyed screen"); }
        Builder setTitle(String t) { return this; }
        Builder setMessage(CharSequence s) { return this; }
        Builder setPositiveButton(String s, BiConsumer<AlertDialog,Integer> l) { d.accept = l; return this; }
        Builder setNegativeButton(String s, Object l) { return this; }
        Builder setCancelable(boolean flag) { return this; }
        AlertDialog create() { return d; }
        AlertDialog show() { d.show(); return d; }
    } }
    static class Ui {
        static int col(Activity a, int c) { return 0; }
        @danger@
        static Ui explain(Object... args) { reason = args[2].toString(); return new Ui(); }
        Ui setPositiveButton(int id, Object o) { return this; }
        void show() {}
    }
    static class DocumentsContract {
        static String getTreeDocumentId(Uri u) { return ""; }
        static Uri buildDocumentUriUsingTree(Uri tree,String id) { return tree; }
    }
    static class SaveZip {
        static class ImportError extends IOException { ImportError(String owner) { super("expected " + owner); } }
        static void unpack(InputStream in, File to) {}
        static File importRoot(File st, String owner) throws IOException {
            if (mode.equals("different game")) throw new ImportError(owner);
            Files.writeString(Files.createDirectories(st.toPath().resolve("other")).resolve("slot"), "other");
            File from = new File(st, owner);
            selected = Files.writeString(Files.createDirectories(from.toPath()).resolve("slot"), "new");
            return from;
        }
    }
    static class SaveWork {
        static boolean take(String id) { if (busy) return false; busy = true; return true; }
        static void give(String id) { busy = false; }
        static File target(HomeScreen a, Game g) { return backups; }
    }
    static boolean ready(HomeScreen a, Game g,String what) { return true; }
    static boolean ready(HomeScreen a, Game g,String what, SaveStore.Target target) { return !mode.equals("player changed"); }
    static String stamp() { return "20261201-101010"; }
    static String name(ContentResolver cr, Uri u,String or) { return or; }
    static void copyTree(ContentResolver cr, Uri u, File to) {}
    static void dispatch() { while (!ui.isEmpty()) ui.remove().run(); }
    public static void main(String[] args) throws IOException {
        app = new File(args[0]);
        base = new File(app, "save-import");
        save = new File(app, "save");
        backups = new File(app, "backups");
        Path slot = Files.createDirectories(save.toPath()).resolve("slot");
        Files.writeString(slot, "old");
        Path live = Files.createDirectories(base.toPath().resolve(stamp())).resolve("slot");
        Files.writeString(live, "mine");
        for (String pick : new String[]{"cancel", "late click", "destroy", "late", "unreadable", "different game", "player changed",
                                       "changed at accept", "busy", "folder", "old sibling", "finishing", "failed restore", "restore"}) {
            mode = pick;
            if (pick.equals("old sibling")) assert live.getParent().toFile().setLastModified(1000);
            question = null;
            HomeScreen a = new HomeScreen();
            stage(a, new Game(), new Uri(), pick.equals("folder"));
            if (pick.equals("late")) a.destroy();
            workers.remove().run();
            dispatch();
            if (Set.of("late", "finishing", "unreadable", "different game", "player changed").contains(pick)) {
                assert question == null : pick;
                if (pick.equals("different game")) assert "expected owner".equals(reason);
            } else {
                assert question != null && base.list().length == 2 : pick;
                if (pick.equals("destroy")) a.destroy();
                else {
                    if (Set.of("changed at accept", "busy", "failed restore", "restore").contains(pick)) {
                        if (pick.equals("changed at accept")) mode = "player changed";
                        busy = pick.equals("busy");
                        question.accept.accept(question, 1);
                        if (pick.equals("busy")) busy = false;
                        if (pick.equals("restore")) question.accept.accept(question, 1);  // repeated positive event
                        if (pick.equals("failed restore")) Files.delete(selected);
                    }
                    question.dismiss();  // Cancel, Back and outside taps all dismiss the question
                }
                dispatch();
                if (pick.equals("late click")) question.accept.accept(question, 1);   // a stale event after dismiss
                assert base.list().length == 2 : "deleted on UI thread";
                if (pick.equals("restore")) {
                    assert workers.size() == 1 && busy : "dismiss interrupted restore";
                    a.destroy();
                }
            }
            int scheduled = workers.size();
            while (!workers.isEmpty()) { workers.remove().run(); dispatch(); }
            assert !busy && base.list().length == 1 && Files.readString(live).equals("mine") : pick + " " + Arrays.toString(base.list());
            assert scheduled == 1 : pick + " scheduled " + scheduled + " workers";
            assert Files.readString(slot).equals(pick.equals("restore") ? "new" : "old") : pick;
            assert backups.exists() == pick.equals("restore") : pick;
        }
        File backup = new File(backups, stamp() + SaveStore.BEFORE_RESTORE);
        confirm(new HomeScreen(), new Game(), backup, "backup", null);
        question.dismiss();
        dispatch();
        assert workers.isEmpty() && Files.readString(new File(backup, "main/slot").toPath()).equals("old");
    }
'''
        stub = stub.replace('@fields@', '\n'.join(line for line in home.splitlines() if 'List<AlertDialog> saveDialogs' in line))
        stub = stub.replace('@destroy@', '\n'.join(line for line in destroy.splitlines() if 'saveDialogs' in line))
        stub = stub.replace('@danger@', danger) + code.replace('android.R.string.ok', '0') + '}'
        stub = stub.replace('@strings@', ', '.join(sorted(set(re.findall(r'R\.string\.(\w+)', stub)))))
        with tempfile.TemporaryDirectory() as d:
            src = Path(d)/'Import.java'
            src.write_text(stub)
            subprocess.run(['javac', '-cp', self.classes, '-d', d, src], check=True)
            r = subprocess.run(['java', '-ea', '-cp', str(self.classes) + os.pathsep + str(d), 'dev.nxnative.android.Import', d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_pick_save_folder(self):
        """Run the picker's own decision and Copy button with a preference and a dialog stub."""
        f = (SRC / 'Folders.java').read_text()
        code = f[f.index('    private static void savePicked('):f.rindex('}')]
        stub = r'''package dev.nxnative.android;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.*;
public class Pick {
    static File old, picked;
    static class SaveWork {
        @busy@
    }
    static Game current = new Game();
    static class Game {
        String titleId = "test", name = "Game";
        String saveId() { return "application"; }
        String currentSaveId() { return saveId(); }
    }
    static File save(HomeScreen a, Game g) { return old; }
    static class HomeScreen {
        CountDownLatch end = new CountDownLatch(1);
        boolean asked;
        void runOnUiThread(Runnable r) {
            check(SaveWork.busy() && SaveWork.busy(current.saveId()), "update could start before the copy returned");
            r.run();
        }
        void error(String s) { end.countDown(); }
    }
    static class Prefs { static void folder(HomeScreen a, String k, String path) { check(k.equals("save_application"), "wrong save key"); picked = new File(path); } }
    static void dialog(HomeScreen a, Game g) { a.end.countDown(); }
    static class R { static class string { static int prepare_copy_the_save, prepare_copy_save_question, prepare_copy_and_use, err_copy_failed_save_unchanged, err_save_still_working, prepare_use_it_empty, common_cancel, err_cannot_be_read; } }
    static class Tx { static String s(int id, Object... args) { return Arrays.toString(args); } }
    interface Click { void run(Object x, int w); }
    static class PadFocus { static class Builder {
        HomeScreen a; Click copy;
        Builder(HomeScreen a) { this.a = a; }
        Builder setTitle(String t) { return this; }
        Builder setMessage(String t) { return this; }
        Builder setPositiveButton(String t, Click c) { copy = c; return this; }
        Builder setNegativeButton(String t, Click c) { return this; }
        Builder setNeutralButton(String t, Click c) { return this; }
        void show() { a.asked = true; copy.run(null, 0); }
    } }
    static File shut(File f) { return new File(f.getPath()) {
        public String[] list() { return null; }
        public File[] listFiles() { return null; }
    }; }
    static void put(File f, String value) throws IOException {
        f.getParentFile().mkdirs();
        Files.writeString(f.toPath(), value);
    }
    static List<String> failed = new ArrayList<>();
    static void check(boolean ok, String what) { if (!ok) failed.add(what); }
    public static void main(String[] args) throws Exception {
        String user = "_user_" + "0".repeat(31) + "2", other = "_user_" + "a".repeat(32);
        for (String mode : List.of("all", "user", "device", "unlisted", "unreadable", "locked", "journal", "conflict", "existing",
                "staging", "neighbor", "emptyDevice", "emptyUser", "link", "inside", "dangling", "changed", "record")) {
            File root = new File(args[0], mode), from = new File(root, "old"), to = new File(root, "picked");
            to.mkdirs(); old = from; picked = null;
            if (!mode.equals("user") && !mode.equals("device")) put(new File(from, "sub/slot"), "old");
            if (!mode.equals("user")) put(new File(from + "_device", "slot"), "device");
            if (!mode.equals("device")) put(new File(from + user, "slot"), "user");
            if (mode.equals("all")) {
                put(new File(from + other, "third/slot"), "other");
                put(new File(from + user + "bad", "slot"), "unrelated");
            }
            if (mode.equals("unlisted")) to = shut(to);
            if (mode.equals("unreadable")) old = shut(old);
            if (mode.equals("journal")) put(new File(from + user + ".pend1"), "unfinished");
            if (mode.equals("conflict")) put(new File(to + "_device", "slot"), "mine");
            if (mode.equals("neighbor")) new File(to + "_device", "mine").mkdirs();
            if (mode.equals("emptyDevice")) new File(to + "_device").mkdir();
            if (mode.equals("emptyUser")) new File(to + user).mkdir();
            if (mode.equals("link")) Files.createSymbolicLink(new File(to + user).toPath(), Files.createDirectory(new File(root, "mine").toPath()));
            if (mode.equals("dangling")) Files.createSymbolicLink(new File(to + "_device").toPath(), new File(root, "missing").toPath());
            if (mode.equals("inside")) { to = new File(from + user, "picked"); to.mkdir(); }
            if (mode.equals("existing")) put(new File(to, "my-slot"), "mine");
            File foreign = new File(SaveMigrate.staging(to), "mine");
            if (mode.equals("changed")) old = new File(from.getPath()) {
                @Override public String[] list() {
                    if (foreign.getParentFile().isDirectory()) try { put(new File(from, "sub/slot"), "new"); }
                    catch (IOException e) { throw new AssertionError(e); }
                    return super.list();
                }
            };
            if (mode.equals("staging")) put(foreign, "mine");
            File record = new File(SaveMigrate.staging(to) + SaveStore.MANIFEST);
            if (mode.equals("record")) put(record, "mine");
            if (mode.equals("all")) {
                HomeScreen busy = new HomeScreen();
                check(SaveWork.take(current.saveId()), "start another save operation");
                savePicked(busy, to);
                check(busy.asked && busy.end.getCount() == 0 && picked == null && SaveWork.busy(current.saveId()), "busy copy button gave no answer or changed the save");
                SaveWork.give(current.saveId());
            }
            HomeScreen a = new HomeScreen();
            try (SaveStore.Lock lock = mode.equals("locked") ? SaveStore.lock(from) : null) {
                savePicked(a, to);
                check(a.end.await(5, TimeUnit.SECONDS), mode + " did not finish");
                check(!SaveWork.busy(), mode + " held the save after the copy");
            }
            if (List.of("all", "user", "device").contains(mode)) {
                check(a.asked && to.equals(picked), mode + " copy question and selection");
                check(!record.exists() && !foreign.getParentFile().exists(), "finished copy retired its record");
                for (String tail : List.of("", "_device", user, other)) {
                    File src = new File(from + tail), dst = new File(to + tail);
                    if (src.isDirectory()) check(dst.isDirectory() && SaveStore.scan(src).diff(SaveStore.scan(dst)) == null, mode + " lost " + tail);
                }
                check(!new File(to + user + "bad").exists(), "foreign account copied");
            } else if (mode.equals("existing")) {
                check(!a.asked && to.equals(picked) && new File(to, "my-slot").isFile() && !new File(to, "sub").exists(), "use a populated folder as it is");
            } else {
                check(picked == null && !new File(to, "sub").exists(), mode + " changed the save or preference");
                if (mode.equals("unlisted")) check(!a.asked, "offered a copy into a folder it could not list");
                if (mode.equals("conflict")) check(Files.readString(new File(to + "_device", "slot").toPath()).equals("mine"), "device overwritten");
                if (mode.equals("staging")) check(foreign.isFile() && Files.readString(foreign.toPath()).equals("mine"), "foreign staging");
                if (mode.equals("record")) check(record.isFile() && Files.readString(record.toPath()).equals("mine"), "foreign record");
                if (mode.equals("neighbor")) check(new File(to + "_device", "mine").isDirectory(), "deleted a neighboring folder");
                if (mode.equals("emptyDevice")) check(new File(to + "_device").list().length == 0, "took an empty neighboring device folder");
                if (mode.equals("emptyUser")) check(new File(to + user).list().length == 0, "took an empty neighboring user folder");
                if (mode.equals("link")) check(Files.isSymbolicLink(new File(to + user).toPath()), "replaced a neighboring link");
                if (mode.equals("dangling")) check(Files.isSymbolicLink(new File(to + "_device").toPath()), "replaced a dangling device link");
                if (mode.equals("changed")) {
                    check(Files.readString(new File(from, "sub/slot").toPath()).equals("new"), "source changed during copy");
                    old = from;
                    HomeScreen retry = new HomeScreen();
                    savePicked(retry, to);
                    check(retry.end.await(5, TimeUnit.SECONDS) && to.equals(picked) && SaveStore.scan(from).diff(SaveStore.scan(to)) == null, "retry after a failed check");
                }
            }
        }
        if (!failed.isEmpty()) throw new AssertionError(failed);
    }
'''
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'Pick.java'
            work = (SRC / 'SaveWork.java').read_text()
            busy = work[work.index('private static final Set<String> busy'):work.index('/**', work.index('static synchronized void give('))]
            src.write_text(stub.replace('@busy@', busy) + code + '}\n')
            r = subprocess.run(['javac', '-cp', str(self.classes), '-d', d, str(src)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run(['java', '-ea', '-cp', str(self.classes) + os.pathsep + d, 'dev.nxnative.android.Pick', d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_lock_held_by_another_process(self):
        with tempfile.TemporaryDirectory() as d:
            s = Path(d) / 'saves/040074A01BF12000'; s.mkdir(parents=True); (s / 'slot0.bin').write_text('x')
            (Path(d) / 'src').mkdir(); (Path(d) / 'src/a.bin').write_text('a')
            h = subprocess.Popen(['java', '-cp', str(self.classes), 'dev.nxnative.android.LauncherJvmTest', 'holdtwice', str(s)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
            try:
                self.assertEqual(h.stdout.readline().strip(), 'held')
                r = self.java('locked', s)
                self.assertEqual(r.stdout.strip(), 'refused 3 inUse', r.stdout + r.stderr)
                self.assertEqual((s / 'slot0.bin').read_text(), 'x')
            finally:
                h.stdin.close(); h.wait(10)
                h.stdout.close()   # both pipes closed once the holder ended
            r = self.java('locked', s)   # released when the holder ended
            self.assertEqual(r.stdout.strip(), 'refused 0', r.stdout + r.stderr)

    @unittest.skipUnless(shutil.which('cc'), 'no C compiler')
    def test_journal_matches_the_host(self):
        """Each stopped swap, recovered by the host's plat_swap_recover and by SaveStore.recover from the same state: the same files after, the same refusals"""
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / 'recover.c').write_text(HARNESS % swap_code())
            subprocess.run(['cc', '-std=gnu11', '-w', *INCLUDES, '-I', str(REPO / 'runtime/base'), '-o', str(d / 'recover'), str(d / 'recover.c')], check=True, capture_output=True, text=True)
            refused = {'pend1_gone', 'foreign', 'foreign_dir', 'group_short', 'group_duplicate', 'group_foreign', 'group_missing', 'group_link', 'group_nested_link', 'group_conflict'}
            refused.update({'slots_missing', 'slots_occupied', 'slots_link', 'slots_restore', 'slots_trailing', 'slots_nul', 'slots_padding', 'slots_short', 'slots_space'})
            for name, make in scenarios(d).items():
                with self.subTest(name):
                    host, app = d / 'host' / name, d / 'app' / name
                    sh, sa = make(host), make(app)
                    before = tree(host)
                    rh = subprocess.run([str(d / 'recover'), str(sh)], capture_output=True, text=True)
                    ra = self.java('recover', sa)
                    self.assertEqual(tree(host), tree(app), f'{name}: host {rh.stdout!r}, app {ra.stdout!r}')
                    if name in refused:
                        self.assertIn('[RED]', rh.stdout); self.assertTrue(ra.stdout.startswith('refused'), ra.stdout)
                        self.assertEqual(tree(host), before, f'{name}: a refused marker changes nothing')
                    else:
                        if name not in ('emptied_copy', 'emptied_restore'): self.assertNotIn('[RED]', rh.stdout)   # the emptied copy is logged: stage 1 refused, the marker dropped
                        self.assertFalse(ra.stdout.startswith('refused'), ra.stdout)
                        if name in ('emptied_copy', 'emptied_restore'): self.assertEqual((sh / 'slot0.bin').read_text(), 'slot0 new', 'the save survives')
                        if name == 'clear': self.assertEqual(tree(sh), {'empty': None})
                        if name == 'clear_back':
                            key = str(sh.relative_to(host))
                            self.assertEqual(tree(host), {'saves': None, key: None, key + '.new': None,
                                                         key + '/slot0.bin': b'slot0 old', key + '/stale.bin': b'stale'})
                            self.assertEqual(self.java('recover', sa).stdout.strip(), 'nothing')
                            continue
                        if name == 'clear_done':
                            self.assertEqual(tree(sh), {'empty': None})
                            self.assertEqual(tree(str(sh) + '.re'), {'slot0.bin': b'slot0 old', 'stale.bin': b'stale'})
                        if name.startswith('slots_'):
                            self.assertEqual(tree(sh), {'empty': None})
                            self.assertEqual(tree(str(sh) + '.re'), {'keep': b'earlier'})
                            self.assertEqual(self.java('recover', sa).stdout.strip(), 'nothing')
                        if name == 'user_restore': self.assertEqual(tree(sh), {'first': b'moved', 'second': b'next'})
                        if name == 'both_markers': self.assertEqual((sh / 'slot0.bin').read_text(), 'new')
                        if name == 'own_old': self.assertEqual(tree(host), before); continue
                        if name.startswith('group_'):
                            self.assertEqual(tree(sh), {'slot0.bin': b'new', 'd': None, 'd/x': b'x'})
                            self.assertEqual(tree(str(sh) + '_device'), {'slot': b'new device'})
                            self.assertEqual(tree(str(sh) + '_user_' + '0' * 31 + '2'), {'slot': b'new user'})
                            self.assertFalse(any('.commit-' in k for k in tree(host)))
                            self.assertEqual(self.java('recover', sa).stdout.strip(), 'nothing')
                        self.assertFalse(any(k.endswith(('.pend1', '.pend2', '.old', '.restore', '.new')) for k in tree(host)), f'{name}: {list(tree(host))}')


if __name__ == '__main__':
    unittest.main()
