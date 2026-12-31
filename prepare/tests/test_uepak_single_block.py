"""uepak.Pak: a version 11 entry of one block reads whole, whatever its 6-bit block size says (Unreal Engine 4.26 cuts it to 2 KB steps, 5.6 stores 0). Made-up entries only."""
import struct
import sys
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import uepak


class SingleBlock(unittest.TestCase):
    def read(self, field, extra=b''):
        data = bytes(range(256)) * 60 + b'end'   # 15,363 bytes: seven whole 2 KB steps and a rest
        z = zlib.compress(data)
        p = uepak.Pak.__new__(uepak.Pak)
        p.path, p.files, p.methods, p.version, p.header_size = 'a.pak', {'f': 0}, ['Zlib'], 11, 0
        p.enc = struct.pack('<I', field | 1 << 6 | 1 << 23 | 7 << 29) + extra + struct.pack('<III', 0, len(data), len(z))
        p.entry = lambda path: p._encoded_entry(path)[0]
        p.read_at = lambda at, n, enc: (bytes(53 + 20) + z)[at:at + n]
        return p.read('f') == data

    def test_block_size_field(self):
        for name, field, extra in (('cut to 2 KB steps', 15363 >> 11, b''), ('zero', 0, b''), ('64 KB', 32, b''), ('written out', 0x3f, struct.pack('<I', 15363))):
            with self.subTest(name): self.assertTrue(self.read(field, extra))


if __name__ == '__main__': unittest.main()
