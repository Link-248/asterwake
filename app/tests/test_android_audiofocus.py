"""The game's audio focus on Android (AudioFocus.java with app/src/jvmtest's AudioFocusJvmTest): a permanent loss (another app playing while the game is minimized)
gets no gain from Android, so the return to the game asks for the focus again; otherwise the sound stayed suspended (Native.audioInterrupt) with the game running.
A permanent loss while the game is on screen (another app playing on a second screen or in split screen) has no return to wait for, so it does not suspend the sound.
With Settings › Play with other apps' sound on (off by default) the game asks for no focus and plays beside other apps' sound; a phone call still interrupts it, through the audio mode.
The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'main/java/dev/nxnative/android/AudioFocus.java'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/AudioFocusJvmTest.java'
ACTIVITY = launcher_src.APP / 'main/java/dev/nxnative/android/GameActivity.java'
PREFS = launcher_src.APP / 'main/java/dev/nxnative/android/Prefs.java'
SETTINGS = launcher_src.APP / 'main/java/dev/nxnative/android/SettingsPage.java'


class Wiring(unittest.TestCase):
    def test_activity_uses_it(self):
        activity = ACTIVITY.read_text(encoding='utf-8')
        t = ACTIVITY.with_name('GameAudio.java').read_text(encoding='utf-8')
        self.assertIn('setOnAudioFocusChangeListener(this::focusChanged, ui)', t)
        self.assertIn('boolean intr = focusState.changed(f, !act.stopped());', t)   # the listener goes through AudioFocus, which is told whether the game is on screen
        self.assertIn('Native.audioInterrupt(intr);', t)
        self.assertIn('focusState.requested(g)', t)                          # every request's answer is recorded
        setup = activity[activity.index('private void hostSetup()'):activity.index('sound.watchRoute();')]
        focus = t[t.index('void start()'):t.index('void watchRoute()')]
        setup = setup.replace('sound.start();', focus)
        self.assertLess(setup.index('requestFocus()'), setup.index('lowerScreen()'))
        start = activity[activity.index('protected void onStart()'):activity.index('protected void onResume()')]
        start = start.replace('sound.resumeFocus();', t[t.index('void resumeFocus()'):t.index('boolean ready()')])
        self.assertIn('focusState.askAgain()', start)                        # the return asks again
        self.assertLess(start.index('focusState.askAgain()'), start.index('Native.lifecycle(2)'))   # before the host resumes the sound

    def test_play_with_other_apps_sound(self):
        # Off (the default): the focus above; on: no focus, and the audio mode stands in for a phone call
        activity = ACTIVITY.read_text(encoding='utf-8')
        t = ACTIVITY.with_name('GameAudio.java').read_text(encoding='utf-8')
        i = t.index('if (Setting.MIX_AUDIO.get(act)) {')
        on, off = t[i:t.index('// The callback first reports the devices', i)].split('} else {')
        self.assertIn('watchCalls();', on)
        self.assertNotIn('requestFocus()', on)                                              # on: no focus asked for
        self.assertIn('new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)', off)   # off: the request as before
        self.assertIn('if (requestFocus()) Native.audioInterrupt(false);', off)
        self.assertIn('sound.release();', activity[activity.index('void onDestroy()'):])
        self.assertIn('removeOnModeChangedListener(audioMode)', t)                          # the listener goes with the screen
        start = activity[activity.index('protected void onStart()'):activity.index('protected void onResume()')]
        start = start.replace('sound.resumeFocus();', t[t.index('void resumeFocus()'):t.index('boolean ready()')])
        self.assertIn('if (audio != null && audioMode != null) Native.audioInterrupt(AudioFocus.interrupts(audio.getMode()));', start)
        self.assertLess(start.index('AudioFocus.interrupts(audio.getMode())'), start.index('Native.lifecycle(2)'))   # the return follows the mode as it is now

    def test_constants_match_android(self):
        # AudioManager.AUDIOFOCUS_GAIN / _LOSS / _LOSS_TRANSIENT / _LOSS_TRANSIENT_CAN_DUCK
        t = SRC.read_text(encoding='utf-8')
        self.assertIn('GAIN = 1, LOSS = -1, LOSS_TRANSIENT = -2, LOSS_TRANSIENT_CAN_DUCK = -3', t)
        # AudioManager.MODE_NORMAL / _RINGTONE / _IN_CALL / _IN_COMMUNICATION / _CALL_SCREENING / _CALL_REDIRECT / _COMMUNICATION_REDIRECT
        self.assertIn('MODE_NORMAL = 0, MODE_RINGTONE = 1, MODE_IN_CALL = 2, MODE_IN_COMMUNICATION = 3, MODE_CALL_SCREENING = 4, MODE_CALL_REDIRECT = 5', t)
        self.assertIn('MODE_COMMUNICATION_REDIRECT = 6', t)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class AudioFocusJvm(unittest.TestCase):
    def test_audio_route_lifetime(self):
        """Finish background registration while the UI is releasing the screen, or deliver callbacks after it."""
        t = ACTIVITY.with_name('GameAudio.java').read_text(encoding='utf-8')
        fields = t[t.index('private AudioDeviceCallback route'):t.index('void start()')].removesuffix('public ')
        watch = t[t.index('void watchRoute()'):t.index('void resumeFocus()')].removesuffix('public ')
        release = t[t.index('void release()'):t.rindex('}')]
        source = '''
class Screen {
    static class Native { static int changes; static void audioRouteChanged() { changes++; } }
    static class AudioDeviceInfo {}
    abstract static class AudioDeviceCallback {
        abstract void onAudioDevicesAdded(AudioDeviceInfo[] d);
        abstract void onAudioDevicesRemoved(AudioDeviceInfo[] d);
    }
    static class Thread {
        static Runnable pending;
        Thread(Runnable work, String name) { pending = work; }
        void start() {}
        static void finish() { Runnable r = pending; pending = null; if (r != null) r.run(); }
    }
    static class Handler {
        Runnable posted;
        void post(Runnable r) { posted = r; }
        void drain() { if (posted != null) posted.run(); }
    }
    final Handler ui = new Handler();
    final Screen audio = this;
    Object focus;
    void abandonAudioFocusRequest(Object f) {}
    void stopWatchingCalls() {}
    AudioDeviceCallback active;
    int removed;
    void registerAudioDeviceCallback(AudioDeviceCallback cb, Handler h) {
        assert active == null;
        active = cb;
        cb.onAudioDevicesAdded(null);
    }
    void unregisterAudioDeviceCallback(AudioDeviceCallback cb) {
        if (active == cb) { active = null; removed++; }
        // The system has removed any current callback. Let registration finish
        // before the UI thread gets back from unregistering.
        Thread.finish();
    }
''' + fields + watch + release + '''
    public static void main(String[] args) {
        Screen first = new Screen();
        first.watchRoute(); first.release(); Thread.finish(); first.ui.drain();
        assert first.active == null && first.removed == 1 : "registration survived release";
        for (boolean ready : new boolean[]{true, false}) {
            Screen s = new Screen();
            s.watchRoute(); Thread.finish();
            AudioDeviceCallback old = s.active;
            assert Native.changes == 0;
            if (ready) { s.ui.drain(); old.onAudioDevicesAdded(null); assert Native.changes == 1; }
            s.release(); s.ui.drain(); old.onAudioDevicesRemoved(null);
            assert s.active == null && s.removed == 1 && Native.changes == (ready ? 1 : 0);
            Native.changes = 0;
        }
    }
}
'''
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'Screen.java'
            p.write_text(source, encoding='utf-8')
            subprocess.run(['javac', '-Xlint:all', '-Werror', str(p)], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'Screen'], check=True, timeout=10)

    def test_return_during_call(self):
        """Exercise the activity's requests and callbacks. A denied request gets no gain at hang-up."""
        t = ACTIVITY.with_name('GameAudio.java').read_text(encoding='utf-8')
        focus = t[t.index('private AudioManager audio;'):t.index('private AudioDeviceCallback route')]
        start = t[t.index('if (audio != null && focus != null && focusState.askAgain())'):t.index('boolean ready()')].rsplit('}', 1)[0]
        destroy = t[t.index('if (focus != null) audio.abandonAudioFocusRequest'):t.index('AudioDeviceCallback cb;', t.index('void release()'))]
        source = '''
package dev.nxnative.android;
class Screen {
    static class AudioFocusRequest {}
    static class AudioManager {
        static final int AUDIOFOCUS_LOSS = -1, AUDIOFOCUS_REQUEST_GRANTED = 1;
        interface OnModeChangedListener { void onModeChanged(int mode); }
        OnModeChangedListener listener;
        int mode, requests;
        boolean deny, endDuringRequest, endDuringRegistration;
        int requestAudioFocus(AudioFocusRequest f) {
            requests++;
            int result = deny || AudioFocus.interrupts(mode) ? 0 : 1;
            if (endDuringRequest) mode = AudioFocus.MODE_NORMAL;
            return result;
        }
        void abandonAudioFocusRequest(AudioFocusRequest f) {}
        int getMode() { return mode; }
        void addOnModeChangedListener(Object executor, OnModeChangedListener l) {
            assert listener == null;
            listener = l;
            if (endDuringRegistration) mode = AudioFocus.MODE_NORMAL;
        }
        void removeOnModeChangedListener(OnModeChangedListener l) { assert l == listener; listener = null; }
        void change(int m) { mode = m; if (listener != null) listener.onModeChanged(m); }
    }
    static class Native {
        static boolean interrupted;
        static void note(String s) {}
        static void audioInterrupt(boolean b) { interrupted = b; }
    }
    Object getMainExecutor() { return this; }
    boolean stopped;
    boolean stopped() { return stopped; }
    final Screen act = this;
    ''' + focus + '''
    Screen() { audio = new AudioManager(); focus = new AudioFocusRequest(); }
    void show() { stopped = false;
        ''' + start + '''
    }
    void destroy() {
        ''' + destroy + '''
    }
    public static void main(String[] args) {
        Screen s = new Screen();
        assert s.requestFocus();
        s.stopped = true;
        s.focusChanged(AudioFocus.LOSS);
        assert Native.interrupted;
        s.audio.change(AudioFocus.MODE_IN_CALL);
        s.show();
        assert Native.interrupted && s.audio.requests == 2;
        s.audio.change(AudioFocus.MODE_NORMAL);
        assert !Native.interrupted : "still silent after hang-up";
        assert s.audio.requests == 2 && s.focusState.askAgain() : "leave other players alone until the next return";

        s.audio.change(AudioFocus.MODE_RINGTONE);
        assert Native.interrupted;
        s.stopped = true;
        s.show();
        s.audio.change(AudioFocus.MODE_IN_CALL);
        assert Native.interrupted;
        AudioManager.OnModeChangedListener old = s.audio.listener;
        s.focusChanged(AudioFocus.GAIN);
        assert Native.interrupted : "an old gain cannot end the call";
        s.audio.change(AudioFocus.MODE_NORMAL);
        s.stopped = true;
        s.show();
        assert s.audio.listener == null && !s.focusState.askAgain();
        s.focusChanged(AudioFocus.LOSS_TRANSIENT);
        old.onModeChanged(AudioFocus.MODE_NORMAL);
        assert Native.interrupted : "an old mode callback overrode a fresh focus loss";
        s.focusChanged(AudioFocus.GAIN);
        s.focusChanged(AudioFocus.LOSS);
        assert !Native.interrupted : "permanent loss while visible still mixes";

        s.stopped = true;
        s.focusChanged(AudioFocus.LOSS);
        s.audio.deny = true;
        s.show();
        assert Native.interrupted && s.audio.listener == null : "unrelated refusal";
        s.audio.change(AudioFocus.MODE_IN_CALL);
        s.stopped = true;
        s.show();
        old = s.audio.listener;
        s.destroy();
        old.onModeChanged(AudioFocus.MODE_NORMAL);
        assert Native.interrupted : "callback after destruction";
        assert s.audio.listener == null;

        Screen edge = new Screen();
        edge.stopped = true;
        edge.focusChanged(AudioFocus.LOSS);
        edge.audio.change(AudioFocus.MODE_IN_CALL);
        edge.audio.endDuringRequest = true;
        edge.show();
        assert !Native.interrupted : "hang-up during the return request";
        edge.destroy();

        Screen race = new Screen();
        Native.interrupted = true;
        race.audio.change(AudioFocus.MODE_IN_CALL);
        race.audio.endDuringRegistration = true;
        assert !race.requestFocus() && !Native.interrupted : "hang-up during registration";
        race.destroy();

        Screen fresh = new Screen();
        fresh.audio.change(AudioFocus.MODE_RINGTONE);
        assert !fresh.requestFocus() && Native.interrupted : "starting during a call";
        fresh.audio.change(AudioFocus.MODE_IN_CALL);
        assert Native.interrupted;
        fresh.audio.change(AudioFocus.MODE_NORMAL);
        assert !Native.interrupted;
        fresh.destroy();
    }
}
'''
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'Screen.java'
            p.write_text(source, encoding='utf-8')
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, p, SRC], check=True)
            subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.Screen'], check=True)

    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            c = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(SRC), str(TEST)], capture_output=True, text=True)
            self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.AudioFocusJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
