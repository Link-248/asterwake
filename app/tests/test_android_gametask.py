"""The game's task (platform/android/README.md, "The game's task"; docs/reference/threads.md, "Two game instances"): GameActivity has a task affinity of its own and leaves
Recents when it finishes, its screen's finish ends the :game process, a screen for another game while one runs says "stop it first" (RunGuard, on the JVM with
app/src/jvmtest's RunGuardJvmTest), and Stop goes through the activity's own end. The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/RunGuardJvmTest.java'


class Wiring(unittest.TestCase):

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_frontend_stop(self):
        """Follow a direct start through the game and the wait. Android chooses which task the wait uncovers."""
        def method(name, signature):
            src = (SRC / (name + '.java')).read_text()
            i = src.index(signature)
            return src[i:src.index('\n    }', i) + 6]

        program = (SRC / 'ProgramLaunch.java').read_text()
        self.assertIn('static final String RETURN_TO_FRONTEND = "return_to_frontend";', program)
        game = (SRC / 'GameActivity.java').read_text()
        attach = game[game.index('if (hostRunning) {', game.index('void showGame(')):game.index('hud.progress(id);')]
        src = """
import java.util.HashMap;
class Screen {
    static class Bundle extends HashMap<String,Object> {}
    static class Intent {
        static int FLAG_ACTIVITY_NEW_TASK, FLAG_ACTIVITY_NO_ANIMATION;
        Bundle extras = new Bundle();
        Bundle getExtras() { return extras; }
        String component;
        Intent(Screen s, Class<?> c) {}
        Intent addFlags(int flags) { return this; }
        Intent putExtra(String k, Object v) { extras.put(k, v); return this; }
        String getStringExtra(String k) { return extras.get(k) instanceof String ? (String)extras.get(k) : null; }
        boolean getBooleanExtra(String k, boolean d) { return Boolean.TRUE.equals(extras.get(k)); }
        Intent getComponent() { return this; }
        String getClassName() { return component; }
    }
    static class Game { String titleId, name, gameDir, packDir; }
    static class GameReturn { static void remember(Screen s, String... args) {} }
    static class Programs { static String OLD_PID = "pid"; }
    static class PrepareLine { static boolean carried; static void carryOn(Object c) { carried = true; } }   // the paused preparation goes on without Home
    static class LowerEnd { static boolean closed; static void close() { closed = true; } }
    Intent input = new Intent(this, null), output;
    Intent getIntent() { return input; }
    String getPackageName() { return "test"; }
    void startActivity(Intent i) { output = i; }
    boolean finished;
    void finish() { finished = true; }
    static class FrontendLaunch extends Screen {
        """ + method('FrontendLaunch', 'private void play(Game g)') + """
    }
    static class GameActivity extends Screen {
        boolean stopping, hostRunning;
        Intent runIntent;
        void attachScreen() {
            """ + attach + """
            }
        }
        """ + method('GameActivity', 'void backToHome()').replace('android.os.Process.myPid()', '42').replace('android.util.Log.w', 'System.err.printf') + """
    }
    static class ProgramLaunch extends Screen {
        static String END = "game_end", RETURN_TO_FRONTEND = "return_to_frontend";
        boolean showedHome;
        void home() { showedHome = true; LowerEnd.close(); finish(); }
        void resolve() { throw new AssertionError(); }
        """ + method('ProgramLaunch', 'void ended()') + """
    }
    static String failures = "";
    static void check(String alias, Object extra, boolean stop, boolean home, boolean... replacement) {
        FrontendLaunch f = new FrontendLaunch();
        f.input.component = "test." + alias;
        f.input.putExtra("return_to_frontend", extra);
        f.play(new Game());
        GameActivity g = new GameActivity();
        g.input = f.output;
        if (replacement.length > 0) {
            g.hostRunning = true;
            g.runIntent = g.input;
            g.input = new Intent(g, null).putExtra("return_to_frontend", replacement[0]);
            g.attachScreen();
        }
        g.stopping = stop;
        g.backToHome();
        ProgramLaunch p = new ProgramLaunch();
        p.input = g.output;
        LowerEnd.closed = PrepareLine.carried = false;
        p.ended();
        if (!p.finished || !LowerEnd.closed || p.showedHome != home || PrepareLine.carried == home)
            failures += alias + " " + extra + " " + stop + " replacement=" + java.util.Arrays.toString(replacement) + ", ";
    }
    public static void main(String[] args) {
        check("Launch", null, true, true);
        check("Launch", "false", true, true);
        check("Launch", "true", false, true);
        for (String alias : new String[]{"RecentGame", "Open", "FrontendLaunch"}) check(alias, "true", true, true);
        check("Launch", "true", true, false);
        check("Launch", "true", true, false, false);  // a replacement screen resumes the original run
        check("Launch", null, true, true, true);
        check("Launch", true, true, false);
        check("Launch", false, true, true);
        check("Launch", 1, true, true);
        check("Open", true, true, true);
        check("Launch", null, true, true);
        assert failures.isEmpty() : failures;
    }
}
"""
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / 'Screen.java'
            path.write_text(src)
            subprocess.run(['javac', '-d', d, str(path)], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'Screen'], check=True)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class ResumedBeforeStart(unittest.TestCase):
    # onResume returns before Native.lifecycle(3) while the game has not started (the readiness check of a first start after an install comes first). The host then never
    # learned the screen was resumed, and the first Pause > Continue left the game OutOfFocus for good (runtime/shell/launcher.c suspend_apply: InFocus only when resumed):
    # Ocarina of Time stopped its frames at a loading screen and waited for focus that never came. hostSetup, which every start and attach runs, sends it

    def test_leave_during_shader_check(self):
        """Complete the shader callback on either side of the return. Count native starts and audio setup at their call sites."""
        g = (SRC / 'GameActivity.java').read_text()
        setup = (SRC / 'GpuSetup.java').read_text()
        callback = setup[setup.index('layerReady = true;'):setup.index('});', setup.index('layerReady = true;'))]
        start = g[g.index('void start() {'):g.index('String id = getIntent()', g.index('void start() {'))]
        launched = g[g.index('if (stopped) pauseAfterReturn();', g.index('int r = Native.start(')):g.index('devices.startRumble(id);')]
        ready = g[g.index('started = true;', g.index('int r = Native.start(')):g.index('hostSetup();', g.index('int r = Native.start('))]
        audio = (SRC / 'GameAudio.java').read_text()
        focus = audio[audio.index('    void resumeFocus()'):audio.index('    void release()')]
        events = g[g.index('@Override protected void onStart()'):g.index('@Override public void onConfigurationChanged(')]
        src = '''
class Activity {
    protected void onStart() {} protected void onStop() {} protected void onPause() {} protected void onResume() {}
}
class Screen extends Activity {
    boolean started, stopped, paused, hostInBackground, loadingFiles, layerReady, startPending, awaitingHelper, destroyed, changing, finishing, noPause;
    Screen act = this, gpu = this;
    boolean layerReady() { return layerReady; }
    boolean awaitingHelper() { return awaitingHelper; }
    int starts, audioSetups, lastWindowPresent;
    Object focus, audioMode;
    Screen controls = this, pausedView = this, audio, devices = this, sound = this;
    AudioFocus focusState = new AudioFocus();
    static class Native {
        static String events = "";
        static void lifecycle(int n) { events += n; }
        static void motionStart() {} static void motionStop() {} static void audioVolume(int g) {}
        static void motionRotation(int r) {} static void audioInterrupt(boolean b) {} static void note(String s) {}
    }
    static class Prefs {
    }
    ''' + launcher_src.settings('static class', PAUSE_ON_RETURN='Boolean false', VOLUME='Integer 0') + '''    static class AppVolume { static int gain(int n) { return n; } }
    static class ScreenRecording { static void watch(Object a) {} static void unwatch(Object a) {} }
    static class GameHold { static void start(Screen s) {} static void stop() {} }
    static class GameReturn { static void homeInRecents(Screen s, boolean b) {} }
    static class GameUpscaler { static void shown(Screen s, String id) {} }
    static class ThorLowerScreen { static void release(Screen s) {} }
    static class WebPage { static void running(boolean b) {} }
    static class View { static int VISIBLE = 1; }
    boolean isDestroyed() { return destroyed; } boolean isFinishing() { return finishing; }
    boolean isChangingConfigurations() { return changing; } boolean editing() { return false; }
    boolean getBooleanExtra(String k, boolean d) { return noPause; }
    Screen getDisplay() { return this; } int getRotation() { return 0; } Screen getIntent() { return this; }
    boolean requestFocus() { Native.events += "focus"; focusState.requested(true); return true; } int getMode() { return 0; }
    String titleId() { return ""; } void trackPlayTime(boolean b) {} void updatePlayTime() {}
    void lowerScreen() { Native.events += "cover"; }
    void resumeMotion() {} void pauseMotion() {} void setVisibility(int n) { Native.events += "view"; }
    void hostSetup() { audioSetups++; if (resumedNow) Native.lifecycle(3); }
    void complete() {
        ''' + callback + '''
    }
    ''' + start + '''
        starts++;
        ''' + launched + ready + '''
        hostSetup();
    }
    ''' + focus + events + '''
    void show() { onStart(); onResume(); }
    void leave() { onPause(); onStop(); }
    public static void main(String[] args) {
        Screen normal = new Screen(); normal.show(); normal.complete();
        assert normal.starts == 1 && normal.audioSetups == 1 && !normal.paused;
        normal.audio = normal; normal.focus = normal;
        normal.leave();
        assert normal.focusState.changed(AudioFocus.LOSS, false);
        Native.events = ""; normal.show();
        assert Native.events.equals("focuscover23") : Native.events;
        normal.leave(); Native.events = ""; normal.show();
        assert Native.events.equals("cover23") : Native.events;
        Native.events = ""; normal.onPause(); normal.onResume();
        assert Native.events.equals("03") : Native.events;
        for (int mode = 0; mode < 4; mode++) for (boolean early : new boolean[]{true, false}) {
            Screen s = new Screen(); Setting.PAUSE_ON_RETURN.now = mode != 1; s.noPause = mode == 2; s.changing = mode == 3;
            Native.events = "";
            s.show(); s.leave();
            if (early) s.complete();
            assert s.starts == 0 && s.audioSetups == 0 : "while stopped: starts=" + s.starts + " audio=" + s.audioSetups;
            s.show();
            if (!early) s.complete();
            assert s.starts == 1 && s.audioSetups == 1;
            assert Native.events.equals(mode == 0 ? "4view3" : "3") && s.paused == (mode == 0) : Native.events;
            s.leave(); s.show(); assert s.starts == 1;
        }
        Screen shade = new Screen(); Setting.PAUSE_ON_RETURN.now = true; shade.show(); shade.onPause(); shade.complete();
        assert shade.starts == 0; shade.onResume(); assert shade.starts == 1 && !shade.paused;
        Screen gone = new Screen(); gone.show(); gone.leave(); gone.complete(); gone.finishing = true; gone.show();
        assert gone.starts == 0;
    }
}
'''
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'Screen.java'
            p.write_text('package dev.nxnative.android;\n' + src)
            subprocess.run(['javac', '-d', d, p, SRC / 'AudioFocus.java'], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.Screen'], check=True)


class Guard(unittest.TestCase):
    def test_run_guard(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', d, str(SRC / 'RunGuard.java'), str(TEST)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.RunGuardJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith('ok '), r.stdout)


if __name__ == '__main__':
    unittest.main()
