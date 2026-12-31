"""Run the one-shot Service and Session lifecycle with scheduled Android callbacks on the JVM."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

APP = launcher_src.APP


@unittest.skipUnless(shutil.which('java') and shutil.which('javac'), 'requires a JDK with source-file launch')
class OodleProcess(unittest.TestCase):
    def test_cancel_before_hello_and_client_death(self):
        java = Path('java/dev/nxnative/android')
        source = (APP / 'ondevice' / java / 'OodleService.java').read_text()
        lifecycle = source[source.index('final class OodleService'):]
        a = lifecycle.index('    private static void serve(')
        b = lifecycle.index('    /** Owned by one serial split', a)
        lifecycle = (lifecycle[:a] + '    private static void serve(Bundle r, Messenger reply) {}\n'
                     '    private static void logEnd(Context c, Handler main, int pid) {}\n' +
                     lifecycle[b:]).replace('final class OodleService', 'static final class OodleService', 1)
        self.assertNotIn('BIND_AUTO_CREATE', lifecycle)
        name = 'OodleServiceJvmTest.java'
        fixture = (APP / 'jvmtest' / java / name).read_text()
        with tempfile.TemporaryDirectory() as td:
            test = Path(td) / name
            test.write_text(fixture.replace('// INSERT OodleService', lifecycle))
            result = subprocess.run(['java', '-XX:-UsePerfData', '-Djava.io.tmpdir=' + td, str(test)],
                                    capture_output=True, text=True, timeout=20)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__': unittest.main()
