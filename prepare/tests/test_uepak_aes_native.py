"""Build the packer's native AES on arm64 macOS and compare all three backends."""
import os
from pathlib import Path
import platform
import subprocess
import tempfile
import time
import unittest
from unittest.mock import patch

from prepare.tests.test_uepak_aes import CIPHER, KEY, PLAIN, REPO, uepak


@unittest.skipUnless(platform.system() == 'Darwin' and platform.machine() == 'arm64', 'requires arm64 macOS')
class NativeAes(unittest.TestCase):
    def setUp(self):
        uepak._android_aes.cache_clear()
        self.addCleanup(uepak._android_aes.cache_clear)

    def test_native_matches_python_and_commoncrypto(self):
        with tempfile.TemporaryDirectory() as tmp:
            lib = Path(tmp) / 'libnxaes.dylib'
            subprocess.run(['cc', '-dynamiclib', '-O2', '-Wall', '-Werror', '-march=armv8-a+crypto',
                            '-o', str(lib), str(REPO / 'prepare/formats/aes_ecb.c')], check=True)
            vectors = [(KEY, CIPHER, PLAIN)]
            for size in (16, 16 * 37, 4 * 1024 * 1024):
                key, data = os.urandom(32), os.urandom(size)
                vectors.append((key, data, uepak.aes_decrypt(key, data)))
            for key, data, expected in vectors:
                self.assertEqual(uepak.aes_decrypt(key, data), expected)
                start = time.perf_counter()
                self.assertEqual(uepak.aes_decrypt_py(key, data), expected)
                python_seconds = time.perf_counter() - start
                with (patch.dict(os.environ, DM_AES_LIB=str(lib)), patch.object(uepak.sys, 'platform', 'android'),
                      patch.object(uepak, 'aes_decrypt_py', side_effect=AssertionError('unexpected fallback'))):
                    before_bytes, before_seconds = uepak.aes_bytes, uepak.aes_seconds
                    self.assertEqual(uepak.aes_decrypt(key, data), expected)
                    self.assertEqual(uepak.aes_bytes - before_bytes, len(data))
                    self.assertGreater(uepak.aes_seconds, before_seconds)
                    if len(data) >= 4 * 1024 * 1024:
                        start = time.perf_counter()
                        for _ in range(50):
                            uepak.aes_decrypt(key, data)
                        native_seconds = (time.perf_counter() - start) / 50
                        mib = len(data) / (1024 * 1024)
                        print(f'\n{mib:g} MiB: native {mib / native_seconds:,.1f} MiB/s, '
                              f'Python {mib / python_seconds:.2f} MiB/s ({python_seconds / native_seconds:,.0f}×)')
                    self.assertEqual(uepak.aes_decrypt(key, b''), b'')
                    for bad_key, bad_data in ((key[:16], data), (key, data[:15])):
                        with self.assertRaises(ValueError):
                            uepak.aes_decrypt(bad_key, bad_data)

    def test_missing_library_uses_python(self):
        with (tempfile.TemporaryDirectory() as tmp,
              patch.dict(os.environ, DM_AES_LIB=str(Path(tmp) / 'missing.so')),
              patch.object(uepak.sys, 'platform', 'android')):
            self.assertIsNone(uepak._android_aes())
            self.assertEqual(uepak.aes_decrypt(KEY, CIPHER), PLAIN)


if __name__ == '__main__':
    unittest.main()
