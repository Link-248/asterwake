"""The Android app's split outputs (app/src/ondevice Outputs.java): the split writes into split/ in place and the folder counts as complete only once a
marker is written after every output is synced, so Prepare never renames a folder on shared storage (MediaProvider may refuse that with EPERM,
BananaNative issue #1) and a stop at any point never leaves cut tables accepted. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

SRC = launcher_src.APP / 'ondevice/java/dev/nxnative/android/Outputs.java'
TEST = launcher_src.APP / 'jvmtest/java/dev/nxnative/android/OutputsJvmTest.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class SplitOutputs(unittest.TestCase):
    def test_marker(self):
        tmp = Path(tempfile.mkdtemp(prefix='outputs_'))
        try:
            classes = tmp / 'classes'
            main = launcher_src.APP / 'main/java/dev/nxnative/android'
            shared = [str(main / (name + '.java')) for name in ('ShaderLibs', 'Pace', 'ShaderFailures', 'Words')]
            subprocess.run(['javac', '-d', str(classes), str(SRC), str(TEST), *shared], check=True)
            work = tmp / 'work'; work.mkdir()
            r = subprocess.run(['java', '-cp', str(classes), 'dev.nxnative.android.OutputsJvmTest', str(work)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('all ok', r.stdout)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    unittest.main()
