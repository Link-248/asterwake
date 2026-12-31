"""What a Prepare remembers of a game's files: those without shaders (prepare_split.py may_hold) and their first bytes (romfs.py saved_heads). A run that uses it writes
what a run from nothing writes, and a changed file is searched. Each run is a process of its own that starts the tool as the phone does: as __main__, the .nup through a
descriptor (DM_NUP_FD)."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
with patch.dict(os.environ, DM_GAME='0400486024DEC000'):
    from test_split_targeted import bnsh, ps, vs
import nup
import profile_guess
import romfs

RUN = '''
import os, runpy, sys
path = os.environ['TEST_NUP']
os.environ['DM_NUP_FD'] = f'{os.open(path, os.O_RDONLY)}:{path}'
before = len(os.listdir('/dev/fd'))
sys.argv = sys.argv[1:]
sys.path.insert(0, os.path.dirname(sys.argv[0]))
runpy.run_path(sys.argv[0], run_name='__main__')
print('left open:', len(os.listdir('/dev/fd')) - before)
'''
FILES = 150   # enough for the file workers (prepare_split.MIN_FILES)


def nso():
    """A minimal main: three empty segments"""
    import struct
    head = bytearray(0x100)
    head[:4] = b'NSO0'
    struct.pack_into('<IIII', head, 0x10, 0x100, 0, 0, 0)
    struct.pack_into('<IIII', head, 0x20, 0x100, 0, 0, 0)
    struct.pack_into('<IIII', head, 0x30, 0x100, 0, 0, 0)
    head[0x40:0x44] = b'\1\2\3\4'
    return bytes(head)


@unittest.skipIf(sys.platform == 'win32', 'descriptors as the phone has them')
class KnownFiles(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.dump, self.cache, self.heads = self.root / 'dump', self.root / 'cache', self.root / 'heads'
        self.romfs = self.dump / 'base/romfs'
        for d in (self.romfs / 'a', self.dump / 'base/exefs'): d.mkdir(parents=True)
        (self.dump / 'base/exefs/main').write_bytes(nso())
        for i in range(FILES): (self.romfs / f'a/{i:03}.bin').write_bytes(b'BYML' + bytes([i]) * 900)
        for i in (3, 90): (self.romfs / f'a/{i:03}.bnsh').write_bytes(bnsh(vs(i), ps(i)))
        self.n = 0

    def pack(self):
        self.n += 1
        out = self.root / f'game{self.n}.nup'   # another name each time: what is remembered goes by content
        subprocess.run([sys.executable, '-B', REPO / 'prepare/formats/nup_pack.py', self.dump, out], check=True, capture_output=True)
        return out

    def split(self, package, cache=True, workers=3, heads=False):
        self.n += 1
        out = self.root / f'out{self.n}'
        (out / 'pkg').mkdir(parents=True)
        env = dict(os.environ, DM_GAME='0400486024DEC000', TEST_NUP=str(package), DM_PREPARE_HEADS=str(self.heads) if heads else '')
        p = subprocess.run([sys.executable, '-B', '-c', RUN, REPO / 'prepare/shaders/prepare_split.py', str(workers), str(self.cache) if cache else '', 'shader_split.py',
                            f'{package}:base/romfs', f'{package}:base/exefs/main', out / 'pkg', *(out / n for n in ('map', 'facts', 'pairs', 'pso'))],
                           env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(p.returncode, 0, p.stdout)
        self.assertIn('left open: 0', p.stdout)
        known = [l for l in p.stdout.splitlines() if 'known to hold no shader' in l]
        return {str(f.relative_to(out)): f.read_bytes() for f in out.rglob('*') if f.is_file()}, known[0].split()[1] if known else '0'

    def test_same_output_and_only_shader_files_searched_again(self):
        package = self.pack()
        plain, _ = self.split(package, cache=False, workers=1)
        self.assertIn(b'090.bnsh', plain['map'])
        self.assertEqual(self.split(package), (plain, '0'))
        self.assertEqual(self.split(package), (plain, str(FILES)))
        self.assertEqual(self.split(package, workers=1), (plain, str(FILES)))

    def test_an_update_searches_what_it_changed(self):
        self.split(self.pack())
        (self.romfs / 'a/007.bin').write_bytes(bnsh(vs(7), ps(7)))    # same path, now with shaders
        (self.romfs / 'a/008.bin').write_bytes(b'BYML other content')
        (self.romfs / 'a/new.bin').write_bytes(bnsh(vs(8), ps(8)))
        (self.romfs / 'a/009.bin').rename(self.romfs / 'a/moved.bin')
        package = self.pack()
        plain, _ = self.split(package, cache=False)
        self.assertIn(b'007.bin', plain['map'])
        self.assertIn(b'new.bin', plain['map'])
        self.assertEqual(self.split(package), (plain, str(FILES - 3)))
        self.assertEqual(self.split(package), (plain, str(FILES - 1)))

    def test_a_damaged_or_older_record_is_not_used(self):
        package = self.pack()
        plain, _ = self.split(package)
        record = self.cache / 'files-without-shaders'
        good = record.read_bytes()
        for bad in (b'', good[:20], bytes(32) + good[32:]):   # bytes(32): another version of the search
            record.write_bytes(bad)
            self.assertEqual(self.split(package), (plain, '0'))
            self.assertEqual(record.read_bytes(), good)

    def test_first_bytes_are_read_once_and_only_for_the_same_package(self):
        package = self.pack()
        root = f'{package}:base/romfs'
        with patch.dict(os.environ, DM_PREPARE_HEADS=str(self.heads)):
            first = list(profile_guess.romfs_files(root))
            self.assertEqual(len(first), FILES + 2)
            with patch.object(profile_guess, 'open', side_effect=AssertionError('opened again')):
                self.assertEqual(list(profile_guess.romfs_files(root)), first)
            self.assertEqual(self.split(package, heads=True), self.split(package, cache=False))
            (self.romfs / 'a/000.bin').write_bytes(b'ZZZZ')
            os.replace(self.pack(), package)
            self.assertIsNone(romfs.saved_heads())
            self.assertIn(('/a/000.bin', 4, b'ZZZZ'), list(profile_guess.romfs_files(root)))
            self.heads.write_text('[["cut')
            self.assertIsNone(romfs.saved_heads())

    def test_a_held_package_that_is_replaced_is_noticed(self):
        package = self.pack()
        with nup.held():
            path = f'{package}:base/romfs/a/000.bin'
            with romfs.open(path, 'rb') as f: self.assertEqual(f.read(4), b'BYML')
            (self.romfs / 'a/000.bin').write_bytes(b'ZZZZ')
            os.replace(self.pack(), package)
            romfs.refresh_mounts()
            with romfs.open(path, 'rb') as f: self.assertEqual(f.read(4), b'ZZZZ')


if __name__ == '__main__': unittest.main()
