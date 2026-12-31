"""A source scan on a Mac can use the same length checks as the installed package."""
import os
import subprocess
import sys
import unittest
from unittest.mock import patch

import test_split_pieces  # noqa: F401 (prepare paths)
import piece_lengths


@unittest.skipUnless(sys.platform == 'darwin', 'requires a Mac')
class HostChains(unittest.TestCase):
    def setUp(self):
        self.addCleanup(piece_lengths.native.cache_clear)
        piece_lengths.native.cache_clear()

    def test_source_checkout_uses_filter_once(self):
        try:
            subprocess.run(['/usr/bin/xcode-select', '-p'], capture_output=True, timeout=5, check=True)
        except (OSError, subprocess.SubprocessError):
            self.skipTest('requires developer tools')
        with patch.dict(os.environ):
            os.environ.pop('DM_AES_LIB', None)
            function = piece_lengths.native()
            self.assertIsNotNone(function)
            self.assertIs(function, piece_lengths.native())

    def test_missing_override_uses_portable_reader(self):
        with patch.dict(os.environ, DM_AES_LIB='/missing/lengths.dylib'):
            self.assertIsNone(piece_lengths.native())

    def test_no_developer_tools_uses_portable_reader(self):
        with patch.dict(os.environ), patch('subprocess.run', side_effect=OSError('no developer tools')):
            os.environ.pop('DM_AES_LIB', None)
            self.assertIsNone(piece_lengths.native())


if __name__ == '__main__':
    unittest.main()
