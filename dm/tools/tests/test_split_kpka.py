"""shader_split: the entry and block tables of an RE Engine PAK (kpka_entries, kpka_blocks), with and without the hash table between them. Synthetic files."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools/fuzz'))
import fuzz_shader_split as fz   # shader_split with a profile
ss = fz.ss
BLOCK = 0x80000
DATA = [bytes([i]) * BLOCK for i in (1, 2)]


def pak(features, pairs=0):
    """One entry, stored: over two blocks of a block table (0x20), else right after the tables. Header, entry, hash table (0x40), block table, data"""
    table = struct.pack('<II', pairs, 0) + bytes(range(16)) * pairs if features & 0x40 else b''
    at = 16 + 0x30 + len(table); blocks = b''; where = (at, 0)   # the entry's offset field and attributes
    if features & 0x20:
        blocks = struct.pack('<II', BLOCK, 2) + b''.join(struct.pack('<Q', at + 24 + i * BLOCK | BLOCK << 42) for i in range(2)); where = (0, ss.KPKA_IN_BLOCKS)
    entry = struct.pack('<6Q', 0x1122334455667788, where[0], 2 * BLOCK, 2 * BLOCK, where[1], 0)
    return struct.pack('<4sBBHII', b'KPKA', 4, 2, features, 1, 0) + entry + table + blocks + b''.join(DATA)


class Kpka(unittest.TestCase):
    def read(self, data):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / 're_chunk_000.pak.patch_001.pak'; p.write_bytes(data)
            e, = ss.kpka_entries(str(p))
            return ss.kpka_data(data, e, blocks=ss.kpka_blocks(str(p)))

    def test_block_table_after_the_entries(self):
        self.assertEqual(self.read(pak(0x20)), b''.join(DATA))

    def test_block_table_after_a_hash_table(self):
        for pairs in (0, 1, 5):
            with self.subTest(pairs=pairs): self.assertEqual(self.read(pak(0x60, pairs)), b''.join(DATA))

    def test_hash_table_without_a_block_table(self):
        self.assertEqual(self.read(pak(0x40, 3)), b''.join(DATA))

    def test_unknown_feature_is_refused(self):
        with self.assertRaises(SystemExit): self.read(pak(0xa0))

    def test_cut_tables_are_named(self):
        whole, hashes = pak(0x60, 2), 16 + 0x30
        blocks = hashes + 8 + 2 * 16
        for size, table in ((10, 'header'), (hashes - 1, 'entry table'), (hashes + 4, 'hash table'), (blocks - 1, 'hash table'), (blocks + 4, 'block table'), (blocks + 8 + 15, 'block table')):
            with self.subTest(size=size), self.assertRaisesRegex(SystemExit, f'ends inside its {table}'): self.read(whole[:size])


if __name__ == '__main__':
    unittest.main()
