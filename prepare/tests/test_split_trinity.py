"""A Trinity file system with one zero-filled pack and one readable pack, inside a .nup."""
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'app/tests')]; import prepare  # noqa: E702 (its folders)
from test_nup import write_nup
import game_freak, scan_cache, scan_files, shader_archives, shader_blob


class Trinity(unittest.TestCase):
    def test_zero_pack_leaves_the_next_pack_readable(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        arc = root / 'base/romfs/arc'
        arc.mkdir(parents=True)
        # Pack root, hash vector and file vector. The file table stores the length and data of one uncompressed member.
        pack = bytearray(96)
        struct.pack_into('<I4H3I', pack, 0, 12, 8, 12, 4, 8, 8, 12, 20)
        struct.pack_into('<IQ', pack, 28, 1, 0x22)
        struct.pack_into('<II', pack, 40, 1, 20)
        struct.pack_into('<7H', pack, 48, 14, 20, 0, 0, 0, 8, 16)
        struct.pack_into('<I4xQII3s', pack, 64, 16, 3, 4, 3, b'abc')
        # Unsorted offsets, with two index entries sharing the readable pack.
        offsets = (16 + len(pack), 16, 16 + len(pack))
        index = struct.pack('<I4H3I3Q', 12, 8, 8, 0, 4, 8, 4, len(offsets), *offsets)
        (arc / 'data.trpfs').write_bytes(game_freak.ONEPACK + struct.pack('<Q', 16 + 2 * len(pack)) + bytes(len(pack)) + pack + index)

        # Descriptor root with vectors of hashes, pack names, file infos and pack infos. Both pack infos share their size table.
        desc = bytearray(176)
        struct.pack_into('<I6H5I', desc, 0, 16, 12, 20, 4, 8, 12, 16, 12, 16, 32, 40, 48)
        struct.pack_into('<I2Q', desc, 36, 2, 0x11, 0x22)
        struct.pack_into('<3I', desc, 56, 2, 92 - 60, 104 - 64)
        struct.pack_into('<3I', desc, 68, 2, 128 - 72, 144 - 76)
        struct.pack_into('<3I', desc, 80, 2, 160 - 84, 160 - 88)
        struct.pack_into('<I3s', desc, 92, 3, b'bad')
        struct.pack_into('<I4s', desc, 104, 4, b'good')
        struct.pack_into('<3H', desc, 116, 6, 16, 8)
        for table, value in ((128, 0), (144, 1), (160, len(pack))):
            struct.pack_into('<I4xQ', desc, table, table - 116, value)
        (arc / 'data.trpfd').write_bytes(desc)
        dump = write_nup(root, root / 'Game.nup', '--raw')
        rel = 'arc/data.trpfs'
        path = f'{dump}:base/romfs/{rel}'
        jobs, taken = shader_archives.trpfs_jobs([(path, rel)])
        self.assertEqual(taken, {path, path[:-1] + 'd'})
        with patch.object(shader_archives, 'scan_blob', wraps=shader_blob.scan_blob) as scan:
            bad, *good = [scan_files.scan_file(job) for job in jobs]
        self.assertEqual(bad[3], ('unreadable', 'arc/data.trpfs: pack at 0x10: ValueError: missing file hashes'))
        self.assertEqual(good, [(rel, {}, set(), {})] * 2)
        self.assertEqual(scan.call_args.args[:2], (b'abc', '/arc/data.trpfs#good#0000000000000022'))
        self.assertEqual(scan.call_count, 2)
        again, _ = shader_archives.trpfs_jobs([(path, rel)])
        self.assertEqual(scan_cache.scan_digest([], jobs, sources=[]), scan_cache.scan_digest([], again, sources=[]))


if __name__ == '__main__': unittest.main()
