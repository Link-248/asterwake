"""Menu presses on the JVM, with a SoundPool that records the audio route and the cues it would play."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

MAIN = launcher_src.APP / 'main/java/dev/nxnative/android'
STUBS = {
    'content/Context': '''public class Context {
        public java.io.File getFilesDir() { return new java.io.File("."); }
        public java.io.File getCacheDir() { return getFilesDir(); }
        public String getPackageName() { return "test"; }
        public Context getContentResolver() { return this; }
        public java.io.InputStream openInputStream(android.net.Uri u) { throw new AssertionError(); }
    }''',
    'view/View': '''public record View(android.content.Context getContext, CharSequence getContentDescription) {}''',
    'app/Application': 'public class Application { public static String getProcessName() { return "test"; } }',
    'net/Uri': 'public class Uri {}',
    'os/SystemClock': 'public class SystemClock { public static long uptimeMillis() { return 500; } }',
    'util/Log': 'public class Log { public static void w(String tag, String msg) { throw new AssertionError(msg); } }',
    'media/AudioAttributes': '''public record AudioAttributes(int usage) {
        public static final int USAGE_GAME = 14, USAGE_ASSISTANCE_SONIFICATION = 13, CONTENT_TYPE_SONIFICATION = 4;
        public static class Builder {
            int usage;
            public Builder setUsage(int u) { usage = u; return this; }
            public Builder setContentType(int t) { return this; }
            public AudioAttributes build() { return new AudioAttributes(usage); }
        }
    }''',
    'media/SoundPool': '''public class SoundPool {
        public static class Builder {
            public Builder setMaxStreams(int n) { return this; }
            public Builder setAudioAttributes(AudioAttributes a) { System.out.println(a.usage() == AudioAttributes.USAGE_GAME ? "game" : "other"); return this; }
            public SoundPool build() { return new SoundPool(); }
        }
        public interface Listener { void done(SoundPool p, int id, int status); }
        Listener listener;
        java.util.List<String> names = new java.util.ArrayList<>();
        public void setOnLoadCompleteListener(Listener l) { listener = l; }
        public int load(String path, int priority) {
            names.add(new java.io.File(path).getName());
            listener.done(this, names.size(), 0);
            return names.size();
        }
        public void play(int id, float l, float r, int priority, int loop, float rate) {
            if (!(l > 0 && r > 0)) throw new AssertionError("silent cue");
            System.out.println(names.get(id - 1));
        }
        public void release() {}
    }''',
}

CHECK = '''package dev.nxnative.android;
import android.content.Context;
import android.view.View;
''' + launcher_src.settings(UI_SOUNDS='Boolean true', VOLUME='Integer 100') + '''class AppVolume { static float gain(int percent) { return percent / 100f; } }
class R { static class string { static final int common_back = 1; } }
class Tx { static String s(int id) { return "Back"; } }
class Check {
    public static void main(String[] args) {
        SOUND_PREFS
        Context c = new Context();
        UiSound.press(new View(c, "Open"));
        UiSound.press(new View(c, "Back"));
    }
}
'''


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class MenuSound(unittest.TestCase):
    def test_open_and_back_use_media_volume(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name, body in STUBS.items():
                path = Path(tmp, 'android', name + '.java')
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text('package android.' + path.parent.name + ';\n' + body)
            app = (MAIN / 'NxApp.java').read_text()
            hooks = '\n'.join(line for line in app.splitlines() if line.strip().startswith(('UiSound.on =', 'UiSound.volume =')))
            Path(tmp, 'Check.java').write_text(CHECK.replace('SOUND_PREFS', hooks))
            subprocess.run(['javac', '-d', tmp, MAIN / 'UiSound.java', *Path(tmp).rglob('*.java')], cwd=tmp, check=True)
            got = subprocess.check_output(['java', '-cp', tmp, 'dev.nxnative.android.Check'], cwd=tmp, text=True)
            self.assertEqual(got.splitlines(), ['game', 'ui2_select.wav', 'ui2_back.wav'])
            # Compare the samples after the WAV header, too. Two different files could both play silence.
            select, back = [Path(tmp, name).read_bytes()[44:] for name in got.splitlines()[1:]]
            self.assertTrue(any(select) and any(back))
            self.assertNotEqual(select, back)


if __name__ == '__main__':
    unittest.main()
