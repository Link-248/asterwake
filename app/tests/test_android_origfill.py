"""Rebuild a pack's original code runs from a compressed or plain module. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

APP = launcher_src.APP
SRC = APP / 'main/java/dev/nxnative/android'
TEST = APP / 'jvmtest/java/dev/nxnative/android/OrigFillJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class OrigFillJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            stub = Path(d)
            (stub / 'Context.java').write_text('package android.content; public class Context {}')
            (stub / 'Log.java').write_text('''package android.util;
public class Log {
    public static int i(String tag, String message) { return 0; }
    public static int w(String tag, String message) { return 0; }
}''')
            (stub / 'CompanionFile.java').write_text('''package dev.nxnative.android;
class CompanionFile {
    static java.io.File active(android.content.Context c, String id) { throw new AssertionError(); }
}''')
            (stub / 'BuildConfig.java').write_text('''package dev.nxnative.android;
class BuildConfig {
    static final String NX_FPS_PLANS = "", NX_PROFILES = "", NX_DMSH_VK_CHAIN = "",
        NX_DMSH_VK_ABI = "";
}''')
            srcs = [SRC / f'{n}.java' for n in ('OrigFill', 'BuildCheck', 'Pack', 'DumpLayout', 'RomfsCheck', 'Nup', 'Npdm', 'Nsp', 'Pace', 'NspCrypto',
                                                'Nacp', 'Zstd', 'Frontend', 'Profile', 'VersionExtras', 'ShaderLibs', 'ShaderFailures', 'Streams', 'Words')]
            r = subprocess.run(['javac', '-Xlint:all,-serial,-try', '-Werror', '-encoding', 'UTF-8', '-d', d, *stub.glob('*.java'), *srcs, TEST],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-ea', f'-Djava.io.tmpdir={d}', '-cp', d, 'dev.nxnative.android.OrigFillJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'origfill: OK')


if __name__ == '__main__':
    unittest.main()
