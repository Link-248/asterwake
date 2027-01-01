"""Game frame tickets and visibility of the apps offered on the lower screen."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

REPO = Path(__file__).resolve().parents[2]


class ThorWindow(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_present_tickets(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'ticket'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-I', REPO / 'runtime',
                            Path(__file__).with_name('present_ticket.c'), '-o', exe], check=True)
            subprocess.run([exe], check=True)

    def test_launcher_query(self):
        manifest = ET.parse(REPO / 'app/src/main/AndroidManifest.xml')
        name = '{http://schemas.android.com/apk/res/android}name'
        self.assertIn('android.intent.category.LAUNCHER', [c.get(name) for c in manifest.findall('queries/intent/category')])


if __name__ == '__main__':
    unittest.main()
