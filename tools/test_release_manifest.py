"""release_manifest.py: the manifest of a release, from a small APK, source archive and support APK."""
import argparse
import io
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path

from dm.tools import release_manifest

BADGING = """package: name='dev.example.app' versionCode='7' versionName='1.2.3'
sdkVersion:'33'
targetSdkVersion:'35'
"""


class Manifest(unittest.TestCase):
    def test_badging(self):
        self.assertEqual(release_manifest.badging(BADGING), {'package': 'dev.example.app', 'version_code': 7, 'min_sdk': 33, 'target_sdk': 35})
        with self.assertRaises(ValueError):
            release_manifest.badging('')

    def test_it_records_the_assets_libraries_hosts_and_sources(self):
        with tempfile.TemporaryDirectory() as folder:
            apk, source, npu = Path(folder, 'a.apk'), Path(folder, 's.tar.gz'), Path(folder, 'n.apk')
            with zipfile.ZipFile(apk, 'w') as z:
                for name in ('classes.dex', 'assets/a', 'lib/arm64-v8a/libnxhost_generic.so'):
                    z.writestr(name, b'x')
            with tarfile.open(source, 'w:gz') as tar:
                info = tarfile.TarInfo('p/file')
                info.size = 1
                tar.addfile(info, io.BytesIO(b'x'))
            npu.write_bytes(b'npu')
            args = argparse.Namespace(apk=apk, source=source, npu=npu, npu_url='https://example.invalid/n.apk', tag='v1.2.3', commit='c', tree='t')
            app = release_manifest.badging(BADGING)
            found = release_manifest.manifest(args, app, app)
        self.assertEqual(sorted(found['packaged_input_hashes']), ['assets/a', 'lib/arm64-v8a/libnxhost_generic.so'])
        self.assertEqual((found['hosts'], found['version'], found['archived_source_entries']), (['generic'], '1.2.3', 1))
        self.assertEqual(found['optional_npu']['size'], 3)


if __name__ == '__main__':
    unittest.main()
