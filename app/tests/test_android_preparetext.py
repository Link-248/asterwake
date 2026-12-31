"""Prepare's words for the player on the JVM (app/src/main PrepareText.java, Profile.missing): javac compiles them with a stub BuildConfig and
app/src/jvmtest's PrepareTextJvmTest. Main texts carry no file path or tool output (those go to the card's Details); a failure offers Retry, Try anyway or
nothing; the progress line never says "0 of 0"; a job of a game the APK does not include gets one sentence and no Retry. Also that the launcher keeps to it: the job
card hides Retry and Play for such a job, and the service refuses to run it. An APK whose translator does not match its own tools gets its own offer (FIX_UPDATE):
the tool's refusal and PrepareText's match are the same text, and the card hides Retry for that install. Skipped without a JDK (the source checks run anyway)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

WORDS = launcher_src.APP / 'main/java/dev/nxnative/android/Words.java'   # the pure classes' text (Words), compiled with them
SRC = launcher_src.APP / 'main/java/dev/nxnative/android'
ONDEVICE = launcher_src.APP / 'ondevice/java/dev/nxnative/android'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/PrepareTextJvmTest.java'
STUB = '''package dev.nxnative.android;
public final class BuildConfig {
    public static final String NX_FPS_PLANS = "";
    public static final String NX_PROFILES = "040074A01BF12000\\tDonkey Kong Bananza\\t22852\\tabcdef012345\\t458752 main=aa";
}
'''


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Words(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory(prefix='preparetext_') as t:
            stub = Path(t) / 'BuildConfig.java'
            stub.write_text(STUB)
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', t, str(WORDS), str(SRC / 'PrepareText.java'), str(SRC / 'Frontend.java'), str(SRC / 'Profile.java'), str(SRC / 'VersionExtras.java'), str(SRC / 'Streams.java'), str(stub), str(TEST)], check=True)
            r = subprocess.run(['java', '-cp', t, 'dev.nxnative.android.PrepareTextJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertRegex(r.stdout, r'^ok \d+')

    def test_progress_jvm(self):
        with tempfile.TemporaryDirectory(prefix='prepareprogress_') as t:
            test = TEST.with_name('PrepareProgressJvmTest.java')
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', t, str(WORDS), str(ONDEVICE / 'PrepareProgress.java'), str(test)], check=True)
            subprocess.run(['java', '-cp', t, 'dev.nxnative.android.PrepareProgressJvmTest'], check=True)


if __name__ == '__main__':
    unittest.main()
