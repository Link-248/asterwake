"""The launcher's automatic save backup before an in-app update installs (UpdateBackup.java with SaveStore and CopyPlan, by app/src/jvmtest's
UpdateBackupJvmTest; UpdateBackupUi and Updater run it on the phone): a changed save is backed up, an unchanged or empty one skipped, a backups folder in app
storage or without All files access refused, a save in use retried, nothing deleted or overwritten. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/UpdateBackupJvmTest.java'


UI = r'''
package dev.nxnative.android;
import java.io.*;
import java.util.*;
class UpdateCheck {
    static File save, backups;
    static class Context {}
    static class Activity extends Context {}
    static class Game {
        String name = "Game", titleId = "id";
        String saveId() { return titleId; }
        static List<Game> load(Context c) { return List.of(new Game()); }
    }
    static class Users {
        static final String FIRST = "first";
        static class User { String uid = FIRST; }
        static List<User> list(Context c) { return List.of(new User()); }
        static File saveDir(File f, String uid) { return f; }
    }
    static class Folders { static File save(Context c, Game g) { return save; } }
    static class SaveWork { static File backups(Game g) { return backups; } }
    static class SaveZip { static boolean writable(File f) { return true; } }
    static class Environment { static boolean isExternalStorageManager() { return true; } }
    static class R {
        static class plurals { static int settings_update_saves_backed_up; }
        static class string {
            static int prepare_retry = 1, settings_update_game_user, settings_update_skipped_running, settings_update_backup_failed_title,
                    settings_update_reason_in_app, settings_update_reason_no_access, prepare_the_pack_cannot_be_read,
                    settings_update_backup_failed_message, settings_update_anyway, common_cancel, settings_update_saves_unchanged;
        }
    }
    static class Tx {
        static String s(int key, Object... args) { return key == R.string.prepare_retry ? "Retry" : "message"; }
        static String n(int key, int n, int arg) { return "number"; }
    }
    static class Toast {
        static int LENGTH_LONG;
        static Toast makeText(Activity a, String text, int time) { return new Toast(); }
        void show() {}
    }
    interface Button { void click(Object d, int n); }
    static Button yes, no;
    static String action;
    static boolean installed, cancelled, retried;
    static class Updater { static void retryInstall(Activity a) { retried = true; } }
    static class Ui {
        static Ui explain(Activity a, String title, String msg, String detail) { return new Ui(); }
        Ui setPositiveButton(String s, Button b) { action=s; yes=b; return this; }
        Ui setNegativeButton(String s, Button b) { no=b; return this; }
        Ui setCancelable(boolean c) { return this; }
        void show() {}
    }
    @items@
    @done@
    public static void main(String[] args) throws Exception {
        Activity a = new Activity();
        File app = new File("app").getAbsoluteFile();
        save = new File(app, "save");
        backups = new File("backups").getAbsoluteFile();
        File account = new File(save+"_user_765432100123456789abcdef00000000");
        account.mkdirs();
        java.nio.file.Files.writeString(new File(account, "slot").toPath(),"removed");
        List<UpdateBackup.Item> items = items(a);
        List<String> problems = new ArrayList<>();
        UpdateBackup.run(items, app, "now", null, null);
        File copy = new File(backups,"now-before-update-user-76543210/main/slot");
        if (!copy.isFile() || !"removed".equals(java.nio.file.Files.readString(copy.toPath()))) problems.add("removed user skipped");
        List<UpdateBackup.Result> busy = List.of(new UpdateBackup.Result(items.get(0), UpdateBackup.Outcome.IN_USE, null));
        done(a, busy, () -> installed=true, () -> cancelled=true);
        if (installed || retried || yes == null || no == null) problems.add("install without asking");
        else {
            if (!"Retry".equals(action)) problems.add("a busy game offered to skip the backup");
            no.click(null,0);
            if (!cancelled || installed || retried) problems.add("cancel ignored");
            done(a, busy, () -> installed=true, () -> cancelled=true);
            yes.click(null,0);
            if (!retried || installed) problems.add("busy game was not retried");
        }
        retried=false;
        yes=null;
        UpdateBackup.Result late = new UpdateBackup.Result(items.get(0), UpdateBackup.Outcome.REFUSED, UpdateBackup.NO_ACCESS);
        done(a, List.of(late, busy.get(0)), () -> installed=true, () -> cancelled=true);
        if (yes == null || !"Retry".equals(action)) problems.add("a refusal hid a busy save");
        else {
            yes.click(null,0);
            if (installed || !retried) problems.add("a refusal let the update skip a busy save");
        }
        retried=false;
        yes=null;
        done(a, List.of(late), () -> installed=true, () -> cancelled=true);
        if (installed || retried || yes == null) problems.add("new refusal after preflight was ignored");
        else {
            yes.click(null,0);
            if (!installed || retried) problems.add("explicit install ignored");
        }
        installed=false;
        done(a, List.of(new UpdateBackup.Result(items.get(0), UpdateBackup.Outcome.UNCHANGED, null)), () -> installed=true, () -> cancelled=true);
        if (!installed) problems.add("verified backup blocked installation");
        if (!problems.isEmpty()) throw new AssertionError(problems.toString());
    }
}
'''

@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class UpdateBackupJvm(unittest.TestCase):
    def test_update_decision(self):
        """Run the production inventory and final dialog choice with a removed user and a busy game."""
        code = (SRC/'UpdateBackupUi.java').read_text()
        items = code[code.index('static List<UpdateBackup.Item> items('):code.index('/** Backs up the saves before install')]
        done = code[code.index('private static void done('):code.rindex('}')]
        with tempfile.TemporaryDirectory() as d:
            t = Path(d)
            ui = t/'UpdateCheck.java'
            ui.write_text(UI.replace('@items@', items).replace('@done@', done))
            srcs = [SRC/f'{n}.java' for n in ('UpdateBackup', 'SaveStore', 'CopyPlan', 'Pace')]
            subprocess.run(['javac', '-encoding', 'UTF-8', '-d', str(t), *srcs, ui], check=True)
            r = subprocess.run(['java', '-cp', str(t), 'dev.nxnative.android.UpdateCheck'], cwd=t, text=True, capture_output=True)
            self.assertEqual(r.returncode, 0, r.stderr)


    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            t = Path(d)
            srcs = [SRC / f'{n}.java' for n in ('UpdateBackup', 'SaveStore', 'CopyPlan', 'Pace')]
            r = subprocess.run(['javac', '-Xlint:all,-try', '-Werror', '-encoding', 'UTF-8', '-d', str(t / 'classes'), *map(str, srcs), str(TEST)],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            (t / 'run').mkdir()
            r = subprocess.run(['java', '-cp', str(t / 'classes'), 'dev.nxnative.android.UpdateBackupJvmTest', str(t / 'run')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-3000:] + r.stderr[-3000:])
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
