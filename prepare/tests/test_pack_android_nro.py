"""prepare/pack/pack_android.py's NROs (the modules a game loads at run time with nn::ro): collected from the dump by prepare/formats/nro_collect.py into the work folder (reused while
its inputs are unchanged), rewritten with the modules, and listed in the pack's nro.tsv, which the host reads beside the modules (loader.c preload_nros). The phone's pack step
(--keep-code) checks that every NRO's rewrite finished, as it does for the modules."""
import errno
import hashlib
import os
import importlib.util
import random
import struct
import tempfile
import sys
import unittest
import zlib
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
from prepare.tests.test_pack_android import module_files  # noqa: E402

spec = importlib.util.spec_from_file_location('pack_android', REPO / 'prepare/pack/pack_android.py')
assert spec and spec.loader
pack_android = importlib.util.module_from_spec(spec); spec.loader.exec_module(pack_android)


def nro(text=0x2000, tag=b'x'):
    d = bytearray(0x100); d[0x10:0x14] = b'NRO0'; struct.pack_into('<I', d, 0x18, len(d)); struct.pack_into('<II', d, 0x20, 0, text); d[0x80:0x81] = tag; d[0x81:] = random.Random(0).randbytes(0x7f)
    return bytes(d)


def nrr(hashes):
    d = bytearray(0x348); d[:4] = b'NRR0'; struct.pack_into('<II', d, 0x340, len(d), len(hashes))
    return bytes(d) + b''.join(hashes)


class Collect(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); self.addCleanup(self.tmp.cleanup)
        t = Path(self.tmp.name)
        self.exe, self.rom, self.work = t / 'game/exefs', t / 'game/romfs', t / 'work'
        self.exe.mkdir(parents=True); self.rom.mkdir(); (self.exe / 'main').write_bytes(b'NSO0' + bytes(0x100))
        self.body = nro()
        (self.rom / 'mod.nro').write_bytes(self.body); (self.rom / 'game.nrr').write_bytes(nrr([hashlib.sha256(self.body).digest()]))

    def collect(self): return pack_android.collect_nros(self.exe, self.rom, self.work, in_process=True)

    def test_collected_once_then_reused(self):
        got = self.collect()
        self.assertEqual(list(got), ['nro0']); self.assertEqual(got['nro0'].read_bytes(), self.body)
        with mock.patch.object(pack_android, 'run_in_process', side_effect=AssertionError('collected again')): self.assertEqual(list(self.collect()), ['nro0'])

    def test_new_nrr_collects_again(self):
        self.collect()
        other = nro(tag=b'y'); (self.rom / 'two.nro').write_bytes(other)
        (self.rom / 'game.nrr').write_bytes(nrr([hashlib.sha256(self.body).digest(), hashlib.sha256(other).digest()]))
        self.assertEqual(sorted(self.collect()), ['nro0', 'nro1'])

    def test_no_nrr_no_nros(self):
        (self.rom / 'game.nrr').unlink()
        self.assertEqual(self.collect(), {})
        self.assertFalse((self.work / 'android-nro').exists())

    def test_no_folder_rename(self):
        """A folder renamed under /storage/emulated may be refused with EPERM by MediaProvider (issues #1, #296): the collection must not rename one"""
        real = os.replace
        def replace(src, dst, *a, **kw):
            if os.path.isdir(src): raise PermissionError(errno.EPERM, 'Operation not permitted', str(src), None, str(dst))
            return real(src, dst, *a, **kw)
        with mock.patch.object(pack_android.os, 'replace', replace), mock.patch.object(pack_android.os, 'rename', replace), \
             mock.patch.object(pack_android.shutil, 'move', side_effect=AssertionError('folder moved')), \
             mock.patch.object(Path, 'rename', lambda self, t: replace(self, t)), mock.patch.object(Path, 'replace', lambda self, t: replace(self, t)):
            got = self.collect()
        self.assertEqual(list(got), ['nro0']); self.assertEqual(got['nro0'].read_bytes(), self.body)
        self.assertEqual(pack_android.collected_nros(self.work), self.work / 'android-nro')

    def test_unfinished_collection_is_redone(self):
        self.collect()
        (self.work / 'android-nro.key').unlink()   # stopped after nro_collect.py wrote its files, before the marker
        self.assertIsNone(pack_android.collected_nros(self.work), 'a collection without its key is not used')
        (self.work / 'android-nro' / 'stale.nro').write_bytes(b'old')
        (self.work / 'android-nro.partial').mkdir(); (self.work / 'android-nro.partial' / 'nro.tsv').write_text('# old\n')   # left by the earlier rename
        self.assertEqual(list(self.collect()), ['nro0'])
        self.assertFalse((self.work / 'android-nro' / 'stale.nro').exists()); self.assertFalse((self.work / 'android-nro.partial').exists())
        self.assertTrue((self.work / 'android-nro.key').is_file())

    def test_missing_nro_does_not_stop_the_pack(self):
        """Nintendo 64 Classics registers a module it does not ship; the console starts the game all the same"""
        gone = hashlib.sha256(b'nowhere').digest()
        (self.rom / 'game.nrr').write_bytes(nrr([hashlib.sha256(self.body).digest(), gone]))
        self.assertEqual(list(self.collect()), ['nro0'])
        self.assertEqual((self.work / 'android-nro/missing.tsv').read_text(), f'{gone.hex()}\tgame.nrr\n')

    def test_damaged_collection_is_an_error(self):
        (self.rom / 'game.nrr').write_bytes(nrr([b'x' * 32])[:-40])   # the hash table's count and the file do not fit: no hash at all
        with self.assertRaises(pack_android.Error): self.collect()
        self.assertIsNone(pack_android.collected_nros(self.work), 'a failed collection is not used')

    def packed(self, name, data):   # the only copy of the registered NRO is inside this file; the name says nothing
        (self.rom / 'mod.nro').unlink(); (self.rom / name).write_bytes(data)
        got = self.collect()
        self.assertEqual([p.read_bytes() for p in got.values()], [self.body])
        return (self.work / 'android-nro/nro.tsv').read_text()

    def test_zlib_archive(self):   # Nintendo 64 Classics' .dtz
        self.assertIn('zlib title.bin+0x7', self.packed('title.bin', zlib.compress(b'a title' + self.body + b'more')))

    def test_zlib_archive_of_a_smaller_window(self):   # begins with 68 81, not 78
        c = zlib.compressobj(wbits=14)
        self.assertIn('zlib title.bin+0x7', self.packed('title.bin', c.compress(b'a title' + self.body) + c.flush()))

    def test_zlib_without_end_is_left(self):   # 64 MiB of zeros in 64 KiB: unpacked in pieces, and only up to the limit
        import nro_collect
        with mock.patch.object(nro_collect, 'UNPACKED_MAX', 8 << 20): self.assertIsNone(nro_collect.packed(zlib.compress(bytes(64 << 20))))

    def test_out_of_memory_is_searched_again(self):
        (self.rom / 'mod.nro').unlink(); (self.rom / 'title.bin').write_bytes(zlib.compress(self.body))
        with mock.patch('decomp.yaz0', side_effect=MemoryError), mock.patch.object(zlib, 'decompressobj', side_effect=MemoryError): self.assertEqual(self.collect(), {})
        self.assertEqual((self.work / 'android-nro/unread.tsv').read_text(), 'title.bin\n')
        self.assertIsNotNone(pack_android.collected_nros(self.work), 'what was found is used meanwhile')
        self.assertEqual(list(self.collect()), ['nro0'])

    def test_a_search_cut_short_takes_no_module_from_the_pack(self):
        got = self.collect(); coll, out = self.work / 'android-nro', self.work / 'pack'; out.mkdir()
        self.assertEqual(list(got), ['nro0']); pack_android.place_nros(coll, out); before = (out / 'nro.tsv').read_bytes()
        (coll / 'nro.tsv').write_text('# name\tsha256\tsize\tnrr\twhere\n'); pack_android.keep_nros(coll, out)   # everything read: the module is gone from the game
        (coll / 'unread.tsv').write_text('title.bin\n'); (coll / 'missing.tsv').write_text('ab' * 32 + '\tgame.nrr\n')
        pack_android.keep_nros(coll, out)   # another module was not found; the pack's own is no longer registered: an update dropped it
        (coll / 'missing.tsv').write_text(hashlib.sha256(self.body).hexdigest() + '\tgame.nrr\n')
        with self.assertRaisesRegex(pack_android.Error, '1 module'): pack_android.keep_nros(coll, out)
        self.assertEqual((out / 'nro.tsv').read_bytes(), before)

    def test_zlib_archive_whose_first_bytes_show_the_module(self):   # stored blocks: NRO0 lies in the file's head, as in an LZ4 block
        self.body += random.Random(1).randbytes(70000 - len(self.body)); self.body = self.body[:0x18] + struct.pack('<I', len(self.body)) + self.body[0x1c:]
        (self.rom / 'game.nrr').write_bytes(nrr([hashlib.sha256(self.body).digest()]))
        self.assertIn('zlib title.bin+0x7', self.packed('title.bin', zlib.compress(b'a title' + self.body, 0)))

    def test_yaz0(self):   # Breath of the Wild, Switch 2 edition
        groups = b''.join(b'\xff' + self.body[i:i + 8] for i in range(0, len(self.body), 8))
        self.assertIn('yaz0 a.bin', self.packed('a.bin', b'Yaz0' + struct.pack('>I', len(self.body)) + bytes(8) + groups))

    def test_lz4_block(self):   # Super Mario Sunshine in 3D All-Stars
        self.body = self.body[:0x80] + bytes(0x60) + self.body[0xe0:]
        (self.rom / 'game.nrr').write_bytes(nrr([hashlib.sha256(self.body).digest()]))
        block = b'\xff' + bytes([0x81 - 15]) + self.body[:0x81] + b'\x01\0' + bytes([0x5f - 19]) + b'\xf0' + bytes([0x20 - 15]) + self.body[0xe0:]   # literals, a run of zeros, literals
        self.assertIn('lz4 b.bin', self.packed('b.bin', struct.pack('>I', len(self.body)) + block))

    def test_lz4_block_with_the_magic_where_a_module_has_it(self):   # eight bytes, a run of zeros: NRO0 lands at +0x10 of the packed file
        self.body = b'\0\0\0\0\0\x20\x30\0' + bytes(8) + self.body[0x10:-0x21] + bytes(13) + self.body[-20:]
        (self.rom / 'game.nrr').write_bytes(nrr([hashlib.sha256(self.body).digest()]))
        rest = self.body[0x18:-0x20]   # (its last bytes: a run again, and literals)
        data = struct.pack('>I', len(self.body)) + b'\x84' + self.body[:8] + b'\x01\0' + b'\x40NRO0\x0c\0' + b'\xf8' + bytes([len(rest) - 15]) + rest + b'\x01\0' + b'\xf0\x05' + self.body[-20:]
        self.assertEqual(data[0x10:0x14], b'NRO0')
        self.assertIn('lz4 b.bin', self.packed('b.bin', data))

    def test_an_archive_with_the_first_releases_table(self):   # Super Smash Bros. Ultimate 1.0.0: its table is no zstd frame, so the archive is searched like any other file
        import nro_collect, smash_arc, struct
        head = smash_arc.MAGIC + struct.pack('<4Q', 0x38, 0x38, 0x38, 0x38) + bytes(16) + struct.pack('<4I', 0x40, 0x40, 0x40, 0x40) + bytes(0x40)
        self.packed('data.arc', head + nro_collect.zstd_mod().compress(nro()))

    def test_zstd_with_the_games_dictionary(self):   # Tears of the Kingdom, Switch 2 edition
        import nro_collect
        zstd = nro_collect.zstd_mod()
        zd = zstd.train_dict([self.body[:0x80] + random.Random(k % 9).randbytes(90) + str(k).encode() * 9 for k in range(400)], 2048)
        name = b'nro.zsdic\0\0\0'; data_at = 0x14 + 12 + 16 + 8 + len(name)
        sarc = b'SARC' + struct.pack('<HHIII', 0x14, 0xfeff, data_at + len(zd.dict_content), data_at, 0x100) + b'SFAT' + struct.pack('<HHI', 12, 1, 0x65) \
            + struct.pack('<IIII', 0, 1 << 24, 0, len(zd.dict_content)) + b'SFNT' + struct.pack('<HH', 8, 0) + name + zd.dict_content
        (self.rom / 'Pack').mkdir(); (self.rom / 'Pack/ZsDic.pack.zs').write_bytes(zstd.compress(sarc))
        self.assertIn('zstd c.nro.zs', self.packed('c.nro.zs', zstd.compress(self.body, zstd_dict=zd)))

    def test_the_search_shows_how_far_it_is(self):   # Tears of the Kingdom has 296,917 files: minutes without a word looked stuck
        import contextlib, io
        for k in range(3): (self.rom / f'a{k}').write_bytes(bytes(0x80))
        (self.rom / 'z').write_bytes(bytes(0x40) + self.body); (self.rom / 'mod.nro').unlink(); said = io.StringIO(); clock = iter(range(0, 1000, 2))
        with contextlib.redirect_stdout(said), mock.patch('time.monotonic', side_effect=lambda: next(clock)): self.assertEqual(self.collect()['nro0'].read_bytes(), self.body)
        self.assertIn('stage: looking through the game files for its modules (1)', said.getvalue()); self.assertRegex(said.getvalue(), r'stage: searching the game files for its modules \d+ %')

    def test_the_search_ends_with_the_last_module(self):   # and starts at the files named like one
        import contextlib, io
        for k in range(3): (self.rom / f'a{k}').write_bytes(bytes(0x80))
        (self.rom / 'z.nro.zs').write_bytes(bytes(0x40) + self.body); (self.rom / 'mod.nro').unlink(); said = io.StringIO(); clock = iter(range(0, 1000, 2))
        with contextlib.redirect_stdout(said), mock.patch('time.monotonic', side_effect=lambda: next(clock)): self.assertEqual(self.collect()['nro0'].read_bytes(), self.body)
        self.assertNotIn('searching the game files', said.getvalue(), 'the first file searched held the only one')

    def test_chance_matches_do_no_harm(self):
        for name, data in (('a', b'Yaz0' + bytes(0x80)), ('b', b'\x78\x9c' + b'\xff' * 0x80), ('c', b'\0\0\1\0\xf0NRO0' + bytes(0x80))): (self.rom / name).write_bytes(data)
        (self.rom / 'mod.nro').unlink()
        self.assertEqual(self.collect(), {})


class Manifest(unittest.TestCase):
    def test_placed_and_checked(self):
        with tempfile.TemporaryDirectory() as d:
            coll, out = Path(d) / 'coll', Path(d) / 'pack'; coll.mkdir(); out.mkdir()
            (coll / 'nro.tsv').write_text('# name\tsha256\tsize\tnrr\twhere\nnro0\t' + 'ab' * 32 + '\t256\tgame.nrr\tloose mod.nro\nrefused\t' + 'cd' * 32 + '\t9\tgame.nrr\tloose eos.nro (EOS)\n')
            pack_android.place_nros(coll, out)
            self.assertEqual((out / 'nro.tsv').read_text(), (coll / 'nro.tsv').read_text())
            self.assertEqual(pack_android.pack_nros(out), ['nro0'], 'a refused row has no files')
            self.assertEqual(pack_android.unfinished_nros(out), ['nro0 (nro0.patched.bin and nro0.android.key missing)'])
            files = module_files('nro0', 'test')
            (out / 'nro0.patched.bin').write_text(files['nro0.patched.bin']); (out / 'nro0.android.key').write_text('k\n')
            self.assertIn('nro0.fixups.tsv', str(pack_android.unfinished_nros(out)))
            (out / 'nro0.fixups.tsv').write_text(files['nro0.fixups.tsv'])
            self.assertEqual(pack_android.unfinished_nros(out), [])
            for off, value in ((0x30, 0), (0x34, 0x4000)):
                with (out / 'nro0.patched.bin').open('r+b') as f:
                    f.seek(0x30); f.write(struct.pack('<II', 0x200, 0))
                    f.seek(off); f.write(struct.pack('<I', value))
                self.assertIn('nro0.patched.bin', str(pack_android.unfinished_nros(out)))
            pack_android.place_nros(None, out)
            self.assertFalse((out / 'nro.tsv').exists(), 'a game without NROs leaves no manifest behind')

    def test_refused_only_pack(self):
        # Pack an already rewritten main and one registered module exporting the online SDK entry point.
        with tempfile.TemporaryDirectory() as d:
            root = Path(d).resolve(); out = root / 'pack'; out.mkdir()
            exe, rom = root / 'base/exefs', root / 'base/romfs'
            exe.mkdir(parents=True); rom.mkdir()
            meta = bytearray(0x100); meta[:4] = b'META'; meta[12] = 1
            struct.pack_into('<II', meta, 0x70, 0x80, 0x20); meta[0x80:0x84] = b'ACI0'
            struct.pack_into('<Q', meta, 0x90, 0x0100000000000000)
            (exe / 'main.npdm').write_bytes(meta); (exe / 'main').write_bytes(b'NSO0' + bytes(0x100))
            (root / 'game.tsv').write_text('modules\tmain\n')
            key = pack_android.rewrite_key(exe / 'main', pack_android.game.Game(root))
            (out / 'main.android.key').write_text(key); (out / 'main.patched.bin').write_bytes(b'kept')
            body = bytearray(nro()); body[0x80:] = bytes(0x80)
            struct.pack_into('<I', body, 4, 0x60); struct.pack_into('<4sI', body, 0x60, b'MOD0', 0x10)
            struct.pack_into('<6Q', body, 0x70, 6, 0xa0, 5, 0xd0, 0, 0)
            struct.pack_into('<IBBH', body, 0xb8, 1, 16, 0, 1); body[0xd1:0xe4] = b'EOS_Platform_Create'
            sha = hashlib.sha256(body).digest()
            (rom / 'sdk.nro').write_bytes(body); (rom / 'game.nrr').write_bytes(nrr([sha]))
            argv = ['pack_android.py', str(root), '--out', str(out), '--code-only', '--in-process']
            # Only the tool version check needs these imports when all code is current.
            deps = {'capstone': mock.Mock(cs_version=lambda: (5,)), 'lz4': mock.Mock(), 'lz4.block': mock.Mock()}
            with mock.patch.dict(sys.modules, deps), mock.patch.object(sys, 'argv', argv), mock.patch.object(pack_android.game, 'prepared_dir', return_value=root), \
                    mock.patch.object(pack_android, 'module_problem', return_value=None):   # b'kept' stands for a whole module
                pack_android.main()
                coll = pack_android.collected_nros(pack_android.work_dir(out, 0x0100000000000000))
                self.assertIn('refused\t' + sha.hex(), (coll / 'nro.tsv').read_text())
                self.assertTrue((out / 'nro.tsv').is_file())
                self.assertEqual((out / 'nro.tsv').read_bytes(), (coll / 'nro.tsv').read_bytes())
                self.assertEqual(pack_android.pack_nros(out), [])
                self.assertEqual((out / 'main.patched.bin').read_bytes(), b'kept')
                (rom / 'game.nrr').unlink(); pack_android.main()
                self.assertFalse((out / 'nro.tsv').exists())

    def test_nro_text_size(self):
        with tempfile.TemporaryDirectory() as d:
            f = Path(d) / 'nro0.nro'; f.write_bytes(nro(text=0x4321000))
            self.assertEqual(pack_android.nso_text_size(f), 0x4321000)


class Split(unittest.TestCase):
    """The shader split reads a CRA archive's file table from the game's NROs (shader_split.py, DM_NRO_DIR): the collected ones, when the work folder has them"""
    def split_env(self, with_nros):
        with tempfile.TemporaryDirectory() as d:
            work = Path(d) / 'work'; (work / 'android-nro').mkdir(parents=True)
            if with_nros: (work / 'android-nro' / 'nro.tsv').write_text('# name\n'); (work / 'android-nro.key').write_text('k\n')
            seen = {}
            def run(argv, env=None, **kw): seen.update(env or {}); return mock.Mock(returncode=1)
            a = mock.Mock(shader_python=None); g = mock.Mock(id='0400D4201C6EA000', dir=Path(d) / 'profile')
            with mock.patch.object(pack_android, 'shader_python', return_value='py'), mock.patch.object(pack_android.subprocess, 'run', run), \
                 mock.patch.dict(pack_android.os.environ, {}, clear=False), self.assertRaises(pack_android.Error):
                pack_android.os.environ.pop('DM_NRO_DIR', None)
                pack_android.split_shaders(a, g, Path(d) / 'v', work / 'android-shaders' / 'pkg', nros=pack_android.collected_nros(work))
            return seen

    def test_collected_nros_reach_the_split(self):
        self.assertEqual(Path(self.split_env(True)['DM_NRO_DIR']).name, 'android-nro')

    def test_no_nros_no_switch(self):
        self.assertNotIn('DM_NRO_DIR', self.split_env(False))


if __name__ == '__main__':
    unittest.main()
