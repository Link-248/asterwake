"""The game's audio focus on Android (AudioFocus.java with app/src/jvmtest's AudioFocusJvmTest): a permanent loss (another app playing while the game is minimized)
gets no gain from Android, so the return to the game asks for the focus again; otherwise the sound stayed suspended (Native.audioInterrupt) with the game running.
A permanent loss while the game is on screen (another app playing on a second screen or in split screen) has no return to wait for, so it does not suspend the sound.
With Settings › Play with other apps' sound on (off by default) the game asks for no focus and plays beside other apps' sound; a phone call still interrupts it, through the audio mode.
The JVM part is skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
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
        self.assertIn('Native.audioInterrupt(AudioFocus.interrupts(m))', on)              # the mode listener goes through AudioFocus
        self.assertIn('addOnModeChangedListener(', on)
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
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            c = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(SRC), str(TEST)], capture_output=True, text=True)
            self.assertEqual(c.returncode, 0, c.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.AudioFocusJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
