"""Exercise the real updater, backup dialogs and save locks. Android's installer is a recording session, never a real install."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'

HARNESS = r'''
package dev.nxnative.android;
import java.io.*;
import java.lang.ref.WeakReference;
import java.nio.file.*;
import java.text.SimpleDateFormat;
import java.util.*;
import java.util.concurrent.*;

class Updater {
    static final java.lang.Thread main = Thread.currentThread();
    static final Queue<Thread> workers = new ConcurrentLinkedQueue<>();
    static class Thread extends java.lang.Thread {
        Thread(Runnable r, String name) { super(r, name); }
        @Override public void start() { super.start(); workers.add(this); }
    }
    static String test;
    static boolean game, pack, cached, prepare, importing, copying, export, allowed=true, resumed=true, returningFromPlay, died;
    static boolean backup, backing, mainWrite, mainSync, access=true;
    static int resultId=42;
    static int created, committed, abandoned, prompts, settings, retries;
    static File apk = new File("update.apk"), folder = new File("saves"), other = new File("other"), dest = new File("outside");
    static byte[] data = new byte[150003];
    static ByteArrayOutputStream staged = new ByteArrayOutputStream();
    static SaveStore.Lock lock;
    static void check(boolean ok, String why) { if (!ok) throw new AssertionError(test+": "+why); }
    static void ui() { check(Thread.currentThread()==main,"off-thread UI"); }
    static final String TAG="test", ACTION="result";
    static class R { static class string { STRINGS } static class plurals { static String settings_update_saves_backed_up="saved"; } }
    static class Tx {
        static String s(String k,Object... a) { return k; }
        static String n(String k,int n,Object... a) { return k; }
    }
    static class Log { static void w(String tag,String s) {} }
    static class Logs { static void i(String tag,String s) {} }
    static class Handler {
        BlockingQueue<Runnable> posted=new LinkedBlockingQueue<>();
        boolean post(Runnable r) { return posted.offer(r); }
    }
    static Handler UI=new Handler();
    static void drain() throws Exception {
        // Join even a worker that has just started or already finished. Each may post more work.
        while (true) {
            Thread job = workers.poll();
            if (job!=null) { job.join(5000); check(!job.isAlive(),"worker blocked"); continue; }
            Runnable r=UI.posted.poll();
            if (r==null) return;
            r.run();
        }
    }
    static class Context {
        static final int RECEIVER_NOT_EXPORTED=4;
        static final String ACTIVITY_SERVICE="process";
        ActivityManager getSystemService(String name) { return new ActivityManager(); }
        String getPackageName() { return "test"; }
        Context getApplicationContext() { return this; }
        Context getPackageManager() { return this; }
        boolean canRequestPackageInstalls() { return allowed; }
        PackageInstaller getPackageInstaller() { return pi; }
        void registerReceiver(BroadcastReceiver r,IntentFilter f,int... flags) { rx=r; }
        void startActivity(Intent i) {
            ui();
            if (test.equals("no-installer")) throw new IllegalStateException();
            if (i==confirm) prompts++; else settings++;
        }
    }
    static class Activity extends Context { boolean isFinishing() {return died;} boolean isDestroyed() {return died;} }
    static class HomeScreen extends Activity { CAN_INSTALL }
    static class MainActivity extends HomeScreen {}
    static class ActivityManager {
        static class RunningAppProcessInfo {
            static final int IMPORTANCE_CACHED=400;
            String processName; int importance;
            RunningAppProcessInfo(String n,int i) { processName=n; importance=i; }
        }
        List<RunningAppProcessInfo> getRunningAppProcesses() {
            if (test.equals("no-processes")) return null;
            if (test.equals("process-error")) throw new SecurityException();
            List<RunningAppProcessInfo> ps=new ArrayList<>();
            if (test.equals("unknown-process")) ps.add(new RunningAppProcessInfo(null,100));
            if (test.equals("cached-game") || test.equals("live-cached")) ps.add(new RunningAppProcessInfo("test:game",400));
            if (game) ps.add(new RunningAppProcessInfo("test:game",100));
            if (Set.of("gpu_prepare", "nx_convert", "oodle").contains(test)) ps.add(new RunningAppProcessInfo("test:"+test,125));
            if (pack || cached) ps.add(new RunningAppProcessInfo("test:pack",cached ? 400 : 125));
            return ps;
        }
    }
    static class GameCopy { static boolean running() {return copying;} }
    static class NspImport { static boolean running() {return importing;} }
    static class NxPlayback { static boolean checking() {return test.equals("converting");} }
    static class Ondevice { static boolean busy(HomeScreen a) {ui();return prepare;} }
    static class PackUi { static boolean busy(String... id) {return export;} }
    static class ExitWatch {
        static File record(Context c) {return new File("last-exit.txt");}
        static boolean gameRunning(Context c) {return game || test.equals("live-cached");}
    }
    static class SaveWork {
        SAVE_WORK
    }
    static void restore(File f) throws IOException {
        check(SaveWork.take("one"), "restore blocked");
        try { Files.writeString(f.toPath(),"replaced"); }
        finally { SaveWork.give("one"); }
    }
    static class Setting { static class One { boolean get(Context c) {return backup;} } static final One BACKUP_BEFORE_UPDATE = new One(); }
    static class AppStorage { static File root(Context c) {return new File("app");} }
    static class Environment { static boolean isExternalStorageManager() {return access;} }
    static class AlertDialog {
        boolean isShowing() {return true;}
        void dismiss() {
            ui();
            if (backing && test.equals("after-backup")) game=true;
            if (backing && test.equals("during-backup")) SaveWork.give("one");
        }
    }
    interface Button {void press(AlertDialog a,int which);}
    static class PadFocus {
        static Builder last;
        static class Builder {
            String title="",text="",yes="",no=""; Button positive,negative,neutral;
            Builder(Activity a) {ui();}
            Builder setTitle(String t) {title=t;return this;}
            Builder setMessage(String t) {text=t;return this;}
            Builder setCancelable(boolean ignored) {return this;}
            Builder setPositiveButton(String t,Button b) {yes=t;positive=b;return this;}
            Builder setNegativeButton(String t,Button b) {no=t;negative=b;return this;}
            Builder setNeutralButton(String t,Button b) {neutral=b;return this;}
            AlertDialog show() {ui();last=this;if (yes.equals("prepare_retry")) retries++;return new AlertDialog();}
        }
    }
    static class TextView { void setText(String s) {ui();} }
    static class LinearLayout {
        static int VERTICAL=1;
        LinearLayout(Activity a) {ui();}
        void setOrientation(int n) {} void addView(Object v) {}
    }
    static class ProgressBar {void setMax(int n) {} void setProgress(int n) {ui();}}
    static class Ui {
        static TextView body(Activity a,String text) {return new TextView();}
        static ProgressBar progress(Activity a) {return new ProgressBar();}
        static void add(LinearLayout box,Object v,int n) {}
        static PadFocus.Builder sheet(Activity a,String title,LinearLayout box) {
            backing=true;
            if (test.equals("during-backup")) check(SaveWork.take("one"),"save blocked");
            return new PadFocus.Builder(a);
        }
        static PadFocus.Builder explain(Activity a,String title,String msg,String text) {return new PadFocus.Builder(a).setTitle(title).setMessage(msg);}
    }
    static class Toast {static int LENGTH_LONG=1; static Toast makeText(Activity a,String s,int n){ui();return new Toast();} void show(){}}
    static class Settings {static String ACTION_MANAGE_UNKNOWN_APP_SOURCES="", ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION="", ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION="";}
    static class Uri {static String parse(String s) {return s;}}
    static class Build {static class VERSION {static int SDK_INT=34;}}
    static class Intent {
        static String EXTRA_INTENT="more"; static int FLAG_ACTIVITY_NEW_TASK=1;
        Intent(String... s) {}
        Intent setPackage(String p) {return this;}
        Intent addFlags(int n) {return this;}
        int getIntExtra(String k,int d) {return k.equals("session") ? resultId : status;}
        String getStringExtra(String k) {return null;}
        Intent getParcelableExtra(String k,Class<?>... c) {return test.equals("missing-prompt") ? null : confirm;}
    }
    static class IntentFilter {IntentFilter(String s) {}}
    static abstract class BroadcastReceiver {abstract void onReceive(Context c,Intent i);}
    static class PendingIntent {
        static int FLAG_UPDATE_CURRENT=1, FLAG_MUTABLE=2;
        static PendingIntent getBroadcast(Context c,int id,Intent i,int flags) {return new PendingIntent();}
        Object getIntentSender() {return this;}
    }
    static BroadcastReceiver rx;
    static Intent confirm=new Intent();
    static int status=1;
    static PackageInstaller pi=new PackageInstaller();
    static class PackageInstaller {
        static final String EXTRA_STATUS="status", EXTRA_STATUS_MESSAGE="message", EXTRA_SESSION_ID="session";
        static final int STATUS_FAILURE=0,STATUS_PENDING_USER_ACTION=1,STATUS_SUCCESS=2,STATUS_FAILURE_ABORTED=3;
        static class SessionInfo {
            final int id; final String name;
            SessionInfo(int id,String name) {this.id=id;this.name=name;}
            boolean isActive() {return id==7;}
            int getSessionId() {return id;}
            String getAppPackageName() {return name;}
        }
        int left=-1;
        List<SessionInfo> getMySessions() {
            List<SessionInfo> all=new ArrayList<>(List.of(new SessionInfo(7,"test"),new SessionInfo(8,"helper")));
            if (left!=-1) all.add(new SessionInfo(left,"test"));
            return all;
        }
        static class SessionParams {
            static final int MODE_FULL_INSTALL=1,USER_ACTION_REQUIRED=1;
            SessionParams(int kind) {}
            void setAppPackageName(String name) {check(name.equals("test"),"wrong package");}
            void setSize(long n) {check(n==data.length,"wrong size");}
            void setRequireUserAction(int mode) {check(mode==USER_ACTION_REQUIRED,"no confirmation");}
        }
        int createSession(SessionParams params) throws IOException {
            if (test.equals("no-space")) throw new IOException("out of space");
            check(left==-1, "unfinished session left behind");
            staged.reset();
            created++;
            return left=41+created;
        }
        Session openSession(int id) throws IOException {return new Session();}
        void abandonSession(int id) {check(id==left && id!=-1,"wrong session"); left=-1; abandoned++;}
        static class Session implements AutoCloseable {
            public void close() {}
            OutputStream openWrite(String name,long offset,long len) {
                return new OutputStream() {
                    @Override public void write(int b) {throw new AssertionError();}
                    @Override public void write(byte[] b,int p,int n) {mainWrite|=Thread.currentThread()==main; staged.write(b,p,n);}
                };
            }
            void fsync(OutputStream o) throws IOException {
                mainSync=Thread.currentThread()==main;
                switch (test) {
                    case "late-game" -> game=true;
                    case "late-launch" -> returningFromPlay=true;
                    case "late-worker" -> pack=true;
                    case "late-permission" -> allowed=false;
                    case "late-background" -> resumed=false;
                    case "late-lock" -> lock=SaveStore.lock(other);
                    case "late-destroy" -> died=true;
                    case "late-gone" -> Files.delete(apk.toPath());
                    case "late-save-backup" -> restore(new File(folder,"player"));
                    case "late-save" -> check(SaveWork.take("one"),"save blocked");
                    case "late-account-backup" -> {
                        Files.writeString(Files.createDirectories(new File(folder+"_user_"+"a".repeat(32)).toPath()).resolve("new"), "new");
                        Files.writeString(ExitWatch.record(null).toPath(),"state=stopped");
                    }
                    case "copy-error" -> throw new IOException("out of space");
                }
            }
            void commit(Object sender) {
                check(Arrays.equals(staged.toByteArray(),data),"partial copy");
                if (test.equals("commit-error")) throw new IllegalStateException();
                committed++;
            }
        }
    }
    static boolean gone(Activity a) {return a.isFinishing() || a.isDestroyed();}
    static void msg(Activity a,String title,String text) {ui();}
    static class UpdateBackupUi {
        static List<UpdateBackup.Item> items(Context c) {
            if (test.equals("list-error") || test.equals("probe-error")) throw new IllegalStateException();
            return List.of(new UpdateBackup.Item("one","One","",folder,folder,dest,access),
                           new UpdateBackup.Item("one","One","user",other,folder,dest,access));
        }
        BACKUPS
    }
    FIELDS
    INSTALL
    static void answer(MainActivity a,int reply) throws Exception {
        status=reply;
        if (reply!=PackageInstaller.STATUS_PENDING_USER_ACTION && pi.left==resultId) pi.left=-1;
        rx.onReceive(a,new Intent()); drain();
    }

    // Every exit must allow a second request. An answer to the first session is no answer to the new one.
    static void again(MainActivity a) throws Exception {
        game=pack=prepare=copying=importing=export=returningFromPlay=died=false;
        if (SaveWork.busy("one")) SaveWork.give("one");
        access=allowed=resumed=true;
        if (lock!=null) {lock.close(); lock=null;}
        if (!apk.exists()) Files.write(apk.toPath(),data);
        int old=created, count=committed, before=prompts;
        test="retry of "+test;
        resume(a); drain();
        if (pending()==null || test.equals("retry of late-destroy")) backupThenInstall(a,apk);
        else {
            check(PadFocus.last.yes.equals("prepare_retry") && PadFocus.last.no.equals("common_cancel"), "exit left no Retry/Cancel");
            PadFocus.last.positive.press(null,0);
        }
        drain();
        check(created==old+1 && committed==count+1 && apk.equals(pending()),"fresh install blocked");
        resultId=41+created;
        if (old>0) {
            resultId--;
            answer(a,PackageInstaller.STATUS_FAILURE_ABORTED);
            check(apk.equals(pending()),"stale failure cancelled the retry");
            resultId++;
        }
        answer(a,PackageInstaller.STATUS_PENDING_USER_ACTION);
        check(prompts==before+1,"no fresh prompt");
        answer(a,PackageInstaller.STATUS_SUCCESS);
        check(pending()==null && !apk.exists(),"success did not release download");
    }

    public static void main(String[] args) throws Exception {
        test=args[0];
        MainActivity a=new MainActivity();
        new Random(4).nextBytes(data);
        Files.write(apk.toPath(),data);
        Files.createDirectories(folder.toPath());
        File owned=new File(folder,"player");
        Files.writeString(owned.toPath(),"original");
        Thread.setDefaultUncaughtExceptionHandler((thread,error)->{error.printStackTrace();System.exit(1);});
        resume(a);
        switch (test) {
            case "game", "retry", "later" -> game=true;
            case "launch" -> returningFromPlay=true;
            case "clean-31" -> Build.VERSION.SDK_INT=31;
            case "worker" -> pack=true;
            case "cached" -> cached=true;
            case "prepare" -> prepare=true;
            case "copy" -> copying=true;
            case "import" -> importing=true;
            case "save" -> check(SaveWork.take("one"),"save blocked");
            case "export" -> export=true;
            case "permission", "permission-backup", "denied", "gone-permission", "cancel-permission" -> allowed=false;
            case "both-permissions" -> access=allowed=false;
            case "locked-permission" -> { allowed=false; lock=SaveStore.lock(folder); }
            case "all-files", "denied-access", "refused", "late-refusal" -> access=false;
            case "interrupted" -> pi.left=40;
            case "locked" -> lock=SaveStore.lock(other);
        }
        backup=test.endsWith("backup") || !access || test.equals("list-error");
        backupThenInstall(a,apk);
        drain();
        if (test.equals("cancel-permission")) {
            PadFocus.last.negative.press(null,0);
            resume(a); drain();
            check(created==0 && pending()==null && !apk.exists(),"install after Cancel");
            again(a); return;
        }
        if (test.equals("both-permissions")) {
            check(!dest.exists() && PadFocus.last.title.equals("settings_allow_installs"),"asked for access first");
            PadFocus.last.positive.press(null,0);
            Files.writeString(owned.toPath(),"after install permission");
            allowed=true; resume(a); drain();
            check(settings==1 && !dest.exists() && created==0,"copied before access");
        }
        if (test.equals("gone-permission")) {
            PadFocus.last.positive.press(null,0);
            Files.delete(apk.toPath()); allowed=true; resume(a);
            drain(); check(committed==0 && pending()==null,"missing download");
        }
        if (!access) {
            check(committed==0 && PadFocus.last.neutral!=null,"missing access question");
            if (test.equals("denied-access")) {
                PadFocus.last.positive.press(null,0);
                resume(a); drain();
                check(settings==1 && committed==0 && PadFocus.last.neutral!=null,"access refusal lost the question");
                PadFocus.last.negative.press(null,0);
                check(pending()==null,"Cancel after access refusal");
            } else if (test.equals("all-files") || test.equals("both-permissions")) {
                PadFocus.last.positive.press(null,0);
                Files.writeString(owned.toPath(),"new save");
                access=true; resume(a);
                drain();
                check(committed==1 && UpdateBackup.unchangedSince(folder,dest)!=null,"stale after All files access");
            } else {
                if (test.equals("late-refusal")) {
                    Files.createDirectories(other.toPath());
                    Files.writeString(new File(other,"save").toPath(),"late");
                }
                PadFocus.last.neutral.press(null,0); drain();
                if (test.equals("late-refusal")) {
                    check(committed==0 && PadFocus.last.yes.equals("settings_update_anyway"),"new refusal not shown");
                    PadFocus.last.positive.press(null,0); drain();
                }
                check(committed==1,"explicitly allowed omission was ignored");
            }
            if (committed>0) {
                answer(a,PackageInstaller.STATUS_PENDING_USER_ACTION);
                check(prompts==1,"no prompt after access choice");
                answer(a,PackageInstaller.STATUS_FAILURE_ABORTED);
            }
            again(a); return;
        }
        if (test.equals("early-failure")) {
            check(committed==1,"did not reach the installer");
            answer(a,PackageInstaller.STATUS_FAILURE);
            check(prompts==0 && pending()==null,"failed session kept a pending install");
            again(a); return;
        }
        if (List.of("aborted","failure","no-installer","missing-prompt","stale","interrupted").contains(test)) {
            check(committed==1 && apk.equals(pending()),"not committed");
            if (test.equals("interrupted")) check(abandoned==1,"did not abandon only our interrupted update");
            if (test.equals("stale")) {
                resultId=100; answer(a,PackageInstaller.STATUS_PENDING_USER_ACTION);
                check(prompts==0 && apk.equals(pending()),"other session took focus"); resultId=42;
            }
            answer(a,PackageInstaller.STATUS_PENDING_USER_ACTION);
            if (test.equals("no-installer") || test.equals("missing-prompt")) check(prompts==0 && retries==1,"missing installer");
            else {
                check(prompts==1,"missing confirmation");
                answer(a,PackageInstaller.STATUS_PENDING_USER_ACTION);
                check(prompts==1,"two prompts");
                answer(a,test.equals("failure")?PackageInstaller.STATUS_FAILURE:PackageInstaller.STATUS_FAILURE_ABORTED);
            }
            again(a); return;
        }
        if (test.equals("permission") || test.equals("permission-backup") || test.equals("denied")) {
            check(committed==0 && created==0 && !dest.exists() && PadFocus.last.positive!=null,"backup or install before permission");
            PadFocus.last.positive.press(null,0);
            check(settings==1,"no permission screen");
            allowed=!test.equals("denied");
            prepare=test.equals("permission");
            if (test.equals("permission-backup")) Files.writeString(owned.toPath(),"changed");
            resume(a); drain();
        }
        if (test.equals("later")) {
            resume(a); drain();
            check(retries==1,"two Retry dialogs for one pause");
            PadFocus.last.negative.press(null,0);
            game=false;resume(a);drain();
            check(pending()==null && !apk.exists(),"Cancel held the next download");
        }
        if (test.equals("retry")) {
            check(committed==0 && PadFocus.last!=null && PadFocus.last.positive!=null,"no retry while held");
            check(apk.equals(pending()),"download unprotected while deferred");
            game=false; PadFocus.last.positive.press(null,0); drain();
        }
        if (test.startsWith("confirm") || test.startsWith("clean") || test.equals("cached") || test.equals("cached-game") || test.equals("retry") || test.equals("permission-backup")) {
            check(committed==1 && created==1,"idle install did not commit exactly once");
            if (test.equals("confirm")) game=true;
            if (test.equals("confirm-launch")) returningFromPlay=true;
            if (test.equals("confirm-worker")) pack=true;
            if (test.equals("confirm-lock")) lock=SaveStore.lock(other);
            if (test.equals("confirm-gone")) Files.delete(apk.toPath());
            if (test.equals("confirm-save-backup")) restore(owned);
            if (test.equals("confirm-return-save-backup")) {
                resumed=false;
                Files.writeString(owned.toPath(),"replaced");
                resumed=true; resume(a);
            }
            if (test.equals("confirm-save")) check(SaveWork.take("one"),"save blocked");
            if (test.equals("confirm-prepare")) prepare=true;
            if (test.equals("confirm-background")) resumed=false;
            if (test.equals("confirm-permission")) allowed=false;
            rx.onReceive(a,new Intent()); drain();
            check(prompts==(test.startsWith("confirm")?0:1),"unsafe or missing confirmation");
            if (test.startsWith("confirm") && !test.equals("confirm-gone")) check(retries==1,"no retry at confirmation");
            if (test.equals("permission-backup")) {
                try (var files=Files.walk(dest.toPath())) {
                    check(files.filter(x->x.endsWith("player")).anyMatch(x->{
                        try {return Files.readString(x).equals("changed");} catch(IOException e){throw new UncheckedIOException(e);}
                    }),"stale backup after permission");
                }
            }
        } else if (test.equals("thread")) {
            check(committed==1,"no commit");
            check(!mainWrite && !mainSync, "APK write or sync on main thread");
        } else {
            check(committed==0,"installer committed despite "+test);
            if (test.equals("copy-error")) check(abandoned==1,"leaked installer session");
            if (!test.startsWith("late-") && !test.equals("copy-error") && !test.equals("commit-error"))
                check(created==0,"staging started while busy");
            if (test.startsWith("late-") || test.equals("copy-error")) check(created==1,"did not reach the copy");
        }
        String expected=test.equals("permission-backup")?"changed":test.endsWith("-save-backup")?"replaced":"original";
        check(Files.readString(owned.toPath()).equals(expected),"save changed");
        if (test.equals("thread")) {
            answer(a,PackageInstaller.STATUS_PENDING_USER_ACTION);
            check(prompts==1,"missing prompt");
        }
        if (prompts>0) answer(a,PackageInstaller.STATUS_FAILURE_ABORTED);
        if (test.equals("late-destroy")) a=new MainActivity();
        boolean newAccount = test.equals("late-account-backup");
        again(a);
        check(Files.readString(owned.toPath()).equals(expected),"retry changed the save");
        if (backup) check(UpdateBackup.unchangedSince(folder,dest)!=null,"retry used a stale save");
        if (newAccount) check(UpdateBackup.unchangedSince(new File(folder+"_user_"+"a".repeat(32)),dest)!=null,"missed the new account");
    }
}
'''


def build():
    updater = (SRC / 'Updater.java').read_text()
    backup = (SRC / 'UpdateBackupUi.java').read_text()
    fields = updater.split('static void seen(Context', 1)[1].split('\n', 1)[1].split('/** A message for the player', 1)[0]
    body = HARNESS.replace('BACKUPS', backup[backup.index('private static String label('):backup.rindex('}')])
    home = (SRC / 'MainActivity.java').read_text()
    methods = ('boolean canInstall()', 'boolean preparing()')
    body = body.replace('CAN_INSTALL', '\n'.join(home[home.index(m):].split('\n', 1)[0] for m in methods))
    saves = (SRC / 'SaveWork.java').read_text()
    busy = saves[saves.index('private static final Set<String> busy'):saves.index('/**', saves.index('static synchronized void give('))]
    body = body.replace('SAVE_WORK', busy).replace('FIELDS', fields)
    body = body.replace('\n    INSTALL\n', '\n' + updater[updater.index('private static void backupThenInstall('):updater.index('    static String channel(')] + '\n')
    keys = sorted(set(re.findall(r'R\.string\.(\w+)', body)))
    strings = (SRC.parents[3] / 'res/values/strings.xml').read_text()
    for key in keys:
        if f'name="{key}"' not in strings:
            raise AssertionError(key)
    return body.replace('STRINGS', ''.join('static String %s="%s";' % (k, k) for k in keys))


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Install(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.base = Path(tmp.name)
        file = cls.base / 'Check.java'
        file.write_text(build())
        sources = [SRC / (s + '.java') for s in ('UpdateBackup', 'SaveStore', 'CopyPlan', 'Pace')]
        subprocess.run(['javac', '-d', cls.base, file, *sources], check=True)

    def cases(self, *names):
        for name in names:
            with self.subTest(case=name), tempfile.TemporaryDirectory() as tmp:
                p = subprocess.run(['java', '-cp', self.base, 'dev.nxnative.android.Updater', name], cwd=tmp, text=True, capture_output=True, timeout=15)
                self.assertEqual(p.returncode, 0, p.stdout + p.stderr)

    def test_activity_and_service(self):
        self.cases('game', 'launch', 'worker', 'prepare', 'save', 'export', 'copy', 'import', 'locked', 'no-processes', 'cached-game',
                   'gpu_prepare', 'nx_convert', 'oodle', 'converting', 'process-error', 'unknown-process', 'live-cached')

    def test_backup(self):
        self.cases('during-backup', 'after-backup', 'late-save-backup', 'late-account-backup', 'confirm-save-backup',
                   'confirm-return-save-backup', 'late-refusal', 'refused', 'list-error', 'probe-error')

    def test_permission(self):
        self.cases('permission', 'denied', 'permission-backup', 'gone-permission', 'all-files', 'denied-access',
                   'both-permissions', 'cancel-permission', 'locked-permission')

    def test_during_copy_and_confirmation(self):
        self.cases('late-game', 'late-launch', 'late-worker', 'late-lock', 'late-permission', 'late-background', 'late-destroy', 'confirm', 'confirm-launch', 'confirm-worker', 'confirm-lock', 'confirm-save', 'confirm-prepare')

    def test_worker_and_recovery(self):
        self.cases('thread', 'copy-error', 'clean', 'clean-31', 'cached', 'retry', 'later', 'no-space', 'commit-error',
                   'late-save', 'late-gone', 'confirm-gone', 'confirm-background', 'confirm-permission')

    def test_installer_returns(self):
        self.cases('aborted', 'failure', 'early-failure', 'no-installer', 'missing-prompt', 'stale', 'interrupted')


if __name__ == '__main__':
    unittest.main()
