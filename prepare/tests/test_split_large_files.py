"""No reader of the shader scan holds a large file in memory (Red Dead Redemption, 2026-12-24: its 6 GB archive did, and Android ended the preparation). Every file type scan_open
tells by its first bytes gets a large empty file; the independent archives come from the dispatch table, so a new reader is tried too. No game files."""
import contextlib, io, os, tempfile, tracemalloc, unittest
from unittest import mock

import prepare  # noqa: F401 (its folders)

with mock.patch.dict('os.environ', DM_GAME='01007BB017812000'):
    import scan_files, scan_windows, split_config
    from game_archives import PKZL, VZIP, ZIP
    from game_freak import ONEPACK
    from kpka import KPKA
    from kt_archive import IDRK, PDRK
    from mvgl import MVGL
    from shader_archives import CPK, CRA, SMASH_ARC
    from shader_resources import PDAT

SIZE, MOST = 64 << 20, 16 << 20
MAGICS = {magic: reader.__name__ for magic, reader in scan_files.ARCHIVES.items()}
# Also probe indexed files without a range job, including their fallback to the loose file scan.
for magic in (MVGL, ONEPACK, PDAT, ZIP, VZIP, PKZL, CRA, CPK, KPKA, SMASH_ARC, b'BDF3', b'\0\0\1\0', IDRK, PDRK):
    MAGICS[magic] = repr(magic)


class LargeFiles(unittest.TestCase):
    def peak(self, magic, name):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, name)
            with open(path, 'wb') as f: f.write(magic); f.truncate(SIZE)   # no disk space: the rest is a hole
            with mock.patch.object(split_config, 'LARGE_FILE', 1 << 20), mock.patch.object(scan_windows, 'SCAN_WINDOW', 1 << 20), contextlib.redirect_stdout(io.StringIO()):
                tracemalloc.start()
                try: scan_files.scan_file((path, name)); return tracemalloc.get_traced_memory()[1]
                finally: tracemalloc.stop()

    def test_none_is_read_whole(self):
        self.assertGreater(len(MAGICS), 15)
        for magic, what in MAGICS.items():
            with self.subTest(what): self.assertLess(self.peak(magic, 'big.bin'), MOST)
        with self.subTest('unknown'): self.assertLess(self.peak(b'\1\2\3\4', 'big.bin'), MOST)
        with self.subTest('chunked zlib'): self.assertLess(self.peak(b'\0\0\1\0', 'big.gz'), MOST)

    def test_same_bytes_either_way(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'f'); data = os.urandom(5000)
            with open(path, 'wb') as f: f.write(data)
            for large in 1 << 20, 100:
                with mock.patch.object(split_config, 'LARGE_FILE', large): b = scan_windows.whole(path)
                self.assertEqual((b[:], len(b), b[4999], b.find(data[4000:4010])), (data, 5000, data[4999], data.find(data[4000:4010])))


if __name__ == '__main__': unittest.main()
