"""Exercise the phone's private report excerpts, diagnosis and offline queue on a stock JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src

ROOT = Path(__file__).resolve().parents[2]
ANDROID = launcher_src.APP
PKG = Path('java/dev/nxnative/android')


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class ReportsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.TemporaryDirectory(prefix='report-tests-')
        cls.addClassCleanup(cls.work.cleanup)
        cls.classes = Path(cls.work.name) / 'classes'
        src = [ANDROID / 'main' / PKG / (name + '.java') for name in
               ('ReportLog', 'LogWindow', 'PrepareFacts', 'ReportQueue', 'ReportEvidence', 'ExitTrace', 'LogDigest', 'ExitNotice', 'Words')]
        src.append(ANDROID / 'jvmtest' / PKG / 'ReportJvmTest.java')
        subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', cls.classes, *src], check=True)

    def exercise(self, case):
        with tempfile.TemporaryDirectory(dir=self.work.name) as tmp:
            subprocess.run(['java', '-Xmx96m', '-cp', self.classes, 'dev.nxnative.android.ReportJvmTest',
                            case, tmp, ROOT / 'tools'], check=True, timeout=60)

    def test_redact(self):
        self.exercise('redact')

    def test_trace(self):
        self.exercise('trace')

    def test_scope(self):
        self.exercise('scope')

    def test_prepare(self):
        self.exercise('prepare')

    def test_large(self):
        self.exercise('large')

    def test_evidence(self):
        self.exercise('evidence')

    def test_queue(self):
        self.exercise('queue')
