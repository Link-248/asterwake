"""prepare/formats/nup.py, the NUP reader (platform/android/NUP.md), against files written by the clean-room writer prepare/formats/nup_pack.py: raw, zstd, empty and shared (dedup) files,
the package selectors and paths after them, romfs.py's views of a package (read, seek, mmap), damaged files refused (SPEC §6.1), and the tools that take a game folder
(gamedump.py, pack_android.py) giving the same result from the folder and from the .nup of it. No game files needed."""
import contextlib
import hashlib
import io
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
sys.path[:0] = [str(Path(__file__).resolve().parent)]   # other folders' tests import this one
import launcher_src

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'app/tests')]; import prepare  # noqa: F401 (its folders)
import nup
import romfs
import gamedump
import nso

TID = 0x040074A01BF12000   # Donkey Kong Bananza: a profile in titles (modules main sdk)
VER = 458752
DLC = TID + 0x1001


def have_zstd():
    try: nup.zstd(); return True
    except nup.Error: return False


def npdm(tid):
    d = bytearray(0x100)
    d[:4] = b'META'
    struct.pack_into('<II', d, 0x70, 0x80, 0x20)
    d[0x80:0x84] = b'ACI0'
    struct.pack_into('<Q', d, 0x90, tid)
    return bytes(d)


def module(tag):
    """A valid NSO whose text differs by tag: three uncompressed segments on pages from 0 with their hashes (as test_nso.make_nso, without lz4)"""
    hdr, body, mo = bytearray(0x100), b'', 0
    hdr[:4] = b'NSO0'; hdr[0x40:0x60] = hashlib.sha256(tag).digest()
    text = bytearray(bytes(range(256)) * 20 + tag); struct.pack_into('<I', text, 4, 0x100); struct.pack_into('<4si', text, 0x100, b'MOD0', 0x2f00)   # its dynamic section at 0x3000, the data
    for i, s in enumerate((bytes(text), b'read-only ' * 300, b'\x01\x02' * 0x900)):
        struct.pack_into('<III', hdr, 0x10 + i * 0x10, 0x100 + len(body), mo, len(s)); struct.pack_into('<I', hdr, 0x60 + 4 * i, len(s))
        hdr[0xa0 + 0x20 * i:0xc0 + 0x20 * i] = hashlib.sha256(s).digest()
        body += s; mo = (mo + len(s) + 0xfff) & ~0xfff
    struct.pack_into('<I', hdr, 0xc, 0x38); struct.pack_into('<I', hdr, 0x3c, 0x5000)
    return bytes(hdr + body)


BIG = bytes(range(256)) * 4096 + b'tail'   # 1 MiB + 4: compresses (zstd), and is larger than the SMALL the streaming tests set


def dump(root):
    """A folder dump (gamedump.py's layout) with every kind of file the writer stores: compressible (zstd), incompressible (raw), empty, equal files (one extent)"""
    rnd = hashlib.sha256(b'seed').digest() * 64   # 2 KiB that zstd does not shrink much: stored raw
    for v, sub in ((0, 'base'), (VER, f'updates/{VER}')):
        d = root / sub
        (d / 'exefs').mkdir(parents=True); (d / 'romfs/Shader/deep/er').mkdir(parents=True); (d / 'romfs/Empty').mkdir()
        (d / 'exefs/main').write_bytes(module(b'main%d' % v)); (d / 'exefs/sdk').write_bytes(module(b'sdk'))
        (d / 'exefs/main.npdm').write_bytes(npdm(TID)); (d / 'exefs/.listing').write_text('dump tool listing')
        (d / 'romfs/a.txt').write_text(f'version {v}\n' * 100)
        (d / 'romfs/random.bin').write_bytes(rnd)
        (d / 'romfs/zero').touch()
        (d / 'romfs/Shader/big.bin').write_bytes(BIG)
        (d / 'romfs/Shader/deep/er/same1').write_bytes(b'same bytes ' * 50); (d / 'romfs/Shader/deep/er/same2').write_bytes(b'same bytes ' * 50)
    (root / f'updates/{VER}/romfs/only_in_update').write_text('new')
    (root / 'dlc/040074a01bf13001/0/romfs').mkdir(parents=True)
    (root / 'dlc/040074a01bf13001/0/romfs/dlcfile').write_text('dlc ' * 10)


def write_nup(src, out, *args):
    r = subprocess.run([sys.executable, str(REPO / 'prepare/formats/nup_pack.py'), str(src), str(out), *args], capture_output=True, text=True)
    if r.returncode: raise AssertionError(r.stdout + r.stderr)
    return out


class SplitDamage(unittest.TestCase):
    def test_sha256_after_a_split_stops(self):
        import split_android
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        arc = root / 'base/romfs/arc'
        arc.mkdir(parents=True)
        (arc / 'data.trpfs').write_bytes(b'0123456789')
        dump = write_nup(root, root / 'Game.nup', '--raw')
        paths = [f'{dump}:base/romfs']
        self.assertIsNone(split_android.damaged_file(paths))
        n = nup.open_nup(dump)
        with dump.open('r+b') as f:
            f.seek(n.record(n.node('base/romfs/arc/data.trpfs'))[1] + 4)
            f.write(bytes(2))
        self.assertEqual(split_android.damaged_file(paths), 'Game.nup:base/romfs/arc/data.trpfs')
        why = '[RED] cannot read the pack'
        argv = ['split', str(arc), 'main', 'pkg', 'map', 'facts', 'pairs', 'pso', paths[0]]
        with mock.patch.object(sys, 'argv', argv), mock.patch.object(split_android, 'reading', True), \
                self.assertRaisesRegex(SystemExit, r'\[RED\] The \.nup is damaged: Game\.nup:base/romfs/arc/data\.trpfs'):
            split_android.stopped(why)
        with mock.patch.object(split_android, 'reading', False), mock.patch.object(split_android, 'damaged_file') as verify, self.assertRaises(SystemExit) as stopped:
            split_android.stopped(why)
        self.assertEqual(stopped.exception.code, why)
        verify.assert_not_called()

    def test_a_failed_checksum_check_preserves_the_stop_reason(self):
        import split_android
        with mock.patch.object(sys, 'argv', ['split', 'romfs', 'main']), mock.patch.object(split_android, 'reading', True), \
                mock.patch.object(split_android, 'damaged_file', side_effect=OSError('read failed\n[RED] unrelated diagnostic')), \
                contextlib.redirect_stderr(io.StringIO()) as err, contextlib.redirect_stdout(io.StringIO()) as out, \
                self.assertRaises(SystemExit) as stopped:
            split_android.stopped('decoder stopped')
        self.assertEqual(stopped.exception.code, 1)
        self.assertEqual(err.getvalue(), '[RED] decoder stopped\n')
        self.assertNotIn('\n[RED]', out.getvalue())


class Fixture(unittest.TestCase):
    raw_only = False

    @classmethod
    def setUpClass(cls):
        cls.td = tempfile.TemporaryDirectory()
        cls.root = Path(cls.td.name).resolve()
        cls.dump = cls.root / 'Game'; dump(cls.dump)
        if not cls.raw_only and not have_zstd(): raise unittest.SkipTest('no zstd module (Python 3.14 or backports.zstd)')
        cls.nup = write_nup(cls.dump, cls.root / 'Game.nup', *(['--raw'] if cls.raw_only else []))

    @classmethod
    def tearDownClass(cls): cls.td.cleanup()

    def tree(self, top):   # {relative path: bytes or None for a directory} under a romfs.Path or a folder
        out = {}
        for p in sorted(top.rglob('*')):
            out[p.relative_to(top).as_posix()] = None if p.is_dir() else p.read_bytes()
        return out


class Read(Fixture):
    def test_packages_and_codecs(self):
        n = nup.open_nup(self.nup)
        self.assertEqual([(p.selector, p.title_id, p.version) for p in n.packages], [('base', TID, 0), (f'update/{VER}', TID, VER), (f'addon/{DLC:016x}', DLC, 0)])
        codecs = {nup.FILE.unpack_from(n.toc, n.o_file + nup.FILE.size * i)[6] for i in range(n.nf)}
        self.assertEqual(codecs, {nup.RAW, nup.ZSTD})   # random.bin and the empty files raw, the rest zstd
        k = n.node(f'update/{VER}/romfs/Shader/deep/er/same1'); k2 = n.node(f'update/{VER}/romfs/Shader/deep/er/same2')
        self.assertEqual(n.record(k)[1:3], n.record(k2)[1:3])   # one extent for equal files
        self.assertEqual(n.read(n.node('base/romfs/zero')), b'')
        self.assertTrue(all(n.verify(n.node(f'update/{VER}/romfs/{f}')) for f in ('a.txt', 'random.bin', 'zero', 'Shader/big.bin')))
        self.assertFalse((romfs.Path(f'{self.nup}:base/exefs') / '.listing').exists())   # the writer leaves dump-tool listings out (SPEC §6.3)

    def test_same_tree_as_the_folders(self):
        for sel, folder in (('base', 'base'), (f'update/{VER}', f'updates/{VER}'), (f'addon/{DLC:016x}', 'dlc/040074a01bf13001/0')):
            for sub in ('exefs', 'romfs'):
                if not (self.dump / folder / sub).is_dir(): continue
                want = {k: v for k, v in self.tree(self.dump / folder / sub).items() if not k.endswith('.listing')}
                self.assertEqual(self.tree(romfs.Path(f'{self.nup}:{sel}/{sub}')), want, f'{sel}/{sub}')

    def test_selectors(self):
        n = nup.open_nup(self.nup)
        self.assertEqual(n.select('').kind, nup.UPDATE); self.assertEqual(n.select(None).version, VER)   # no selector: the highest update
        self.assertEqual(n.select('base').kind, nup.BASE)
        self.assertEqual(n.select(f'addon/{DLC:016X}').title_id, DLC)   # hex in either case
        for bad in ('update/1', 'addon/0000000000000001'):
            with self.assertRaisesRegex(nup.Error, 'no package'): n.select(bad)
        for bad in ('updates/458752', 'update/x', 'addon/123', 'base/'):
            with self.assertRaisesRegex(nup.Error, 'not a package selector'): n.select(bad)
        self.assertEqual(nup.split(f'/a/b.nup:c/x.nup:update/{VER}/romfs'), ('/a/b.nup:c/x.nup', f'update/{VER}/romfs'))   # at the last '.nup:'
        self.assertIsNone(nup.split('/a/b/romfs'))
        self.assertEqual(nup.default_romfs(self.nup), f'{self.nup}:update/{VER}/romfs')
        self.assertEqual(nup.default_romfs(f'{self.nup}:base'), f'{self.nup}:base/romfs')
        self.assertEqual(nup.default_romfs(f'{self.nup}:base/romfs'), f'{self.nup}:base/romfs')
        self.assertEqual(nup.default_romfs(self.dump / 'base/romfs'), str(self.dump / 'base/romfs'))
        root = romfs.Path(f'{self.nup}:')
        self.assertEqual(sorted(p.name for p in root.iterdir()), ['addon', 'base', 'update'])
        self.assertEqual([p.name for p in (root / 'update').iterdir()], [str(VER)])
        self.assertTrue(romfs.Path(f'{self.nup}:update/{VER}/exefs/main').is_file())
        self.assertFalse(romfs.Path(f'{self.nup}:update/1/romfs').exists())
        self.assertFalse(romfs.Path(f'{self.nup}:base/romfs/only_in_update').exists())
        self.assertEqual(romfs.Path(f'{self.nup}:addon/{DLC:016x}/romfs/dlcfile').read_text(), 'dlc ' * 10)
        self.assertEqual(romfs.os.listdir(f'{self.nup}:addon/{DLC:016x}'), ['romfs'])   # an add-on has no exefs

    def test_streams_seek_and_mmap(self):
        for small in (nup.SMALL, 1000):   # in memory, and streamed (a seek back starts the frame again)
            with mock.patch.object(nup, 'SMALL', small):
                p = f'{self.nup}:update/{VER}/romfs/Shader/big.bin'
                self.assertEqual(romfs.os.path.getsize(p), len(BIG))
                with romfs.open(p, 'rb') as f:
                    f.seek(1000); self.assertEqual(f.read(10), BIG[1000:1010])
                    f.seek(5); self.assertEqual(f.read(3), BIG[5:8])
                    f.seek(-4, 2); self.assertEqual(f.read(), b'tail')
                    f.seek(len(BIG) + 7); self.assertEqual(f.read(), b'')
                    with romfs.mmap.mmap(f.fileno(), 0, access=romfs.mmap.ACCESS_READ) as m:   # a zstd file through a temporary file
                        self.assertEqual(len(m), len(BIG)); self.assertEqual(m[:], BIG); self.assertEqual(m.find(b'tail'), len(BIG) - 4)
                    f.seek(2); self.assertEqual(f.read(2), BIG[2:4])
                with romfs.open(f'{self.nup}:update/{VER}/romfs/a.txt') as f: self.assertEqual(f.readline(), f'version {VER}\n')
        with romfs.open(f'{self.nup}:base/romfs/random.bin', 'rb') as f, romfs.mmap.mmap(f.fileno(), 0, access=romfs.mmap.ACCESS_READ) as m:   # raw: the .nup's own pages
            self.assertEqual(m[:], (self.dump / 'base/romfs/random.bin').read_bytes())
        with self.assertRaises(OSError): romfs.open(f'{self.nup}:base/romfs/a.txt', 'wb')
        with self.assertRaises(IsADirectoryError): romfs.open(f'{self.nup}:base/romfs', 'rb')
        with self.assertRaises(FileNotFoundError): romfs.open(f'{self.nup}:base/romfs/missing', 'rb')

    def test_rewriter_reads_a_plain_copy(self):   # nso.py is one of the rewriter's files (pack_android.REWRITER): it stays as it is, the module is copied out for it
        import pack_android
        out = self.root / 'rsrc'; self.addCleanup(shutil.rmtree, out, True)
        src = romfs.Path(f'{self.nup}:update/{VER}/exefs/main'); plain = self.dump / f'updates/{VER}/exefs/main'
        f = pack_android.rewriter_src(src, out, 'main')
        self.assertTrue(f.is_file() and f.name == 'main' and f.read_bytes() == plain.read_bytes())
        self.assertEqual(nso.read(f).image, nso.read(plain).image)
        self.assertEqual(pack_android.rewriter_src(plain, out, 'main'), plain)   # a folder module is read where it is

    def test_magic_read_decodes_a_prefix(self):   # a 4-byte read (shader_split.py zip_jobs' probe) decompresses up to the read's end, not the whole file
        p = f'{self.nup}:update/{VER}/romfs/Shader/big.bin'
        for peek in (nup.PEEK, 4096):
            with mock.patch.object(nup, 'PEEK', peek), mock.patch.object(nup._Zstd, '_load', autospec=True, side_effect=nup._Zstd._load) as load:
                if peek >= io.DEFAULT_BUFFER_SIZE:   # buffered: the reader asks for its whole buffer
                    with romfs.open(p, 'rb') as f: self.assertEqual(f.read(4), BIG[:4])
                with romfs.open(p, 'rb', buffering=0) as f:
                    self.assertEqual(f.read(4), BIG[:4]); self.assertLessEqual(len(f.head), 4)
                    f.seek(100); self.assertEqual(f.read(8), BIG[100:108])   # past the prefix kept: decoded again further, still not whole
                self.assertEqual(load.call_count, 0)
                with romfs.open(p, 'rb', buffering=0) as f:   # read on to the end: the whole file is loaded once and the prefix dropped
                    self.assertEqual(f.read(4), BIG[:4]); self.assertEqual(f.read(), BIG[4:]); self.assertIsNone(f.head)
                self.assertEqual(load.call_count, 1)
                with romfs.open(p, 'rb', buffering=0) as f:   # chunks that run past PEEK: the same bytes as one read
                    got = b''
                    while b := f.read(3000): got += b
                    self.assertEqual(got, BIG)
        with romfs.open(f'{self.nup}:update/{VER}/romfs/a.txt', 'rb') as f: self.assertEqual(f.read(4), b'vers')   # a read that reaches the end loads the file as before


class RawOnly(Fixture):
    raw_only = True

    def test_no_zstd_module_needed(self):   # a raw-only file reads with no zstd module at all; a zstd file then names the missing module
        code = ('import sys; sys.modules["compression.zstd"] = None; sys.modules["backports"] = None; sys.path.insert(0, sys.argv[1]); import prepare, romfs, nup\n'
                'p = romfs.Path(sys.argv[2] + ":update/458752/romfs"); print(sum(len(f.read_bytes()) for f in p.rglob("*") if f.is_file()))\n')
        r = subprocess.run([sys.executable, '-I', '-c', code, str(REPO), str(self.nup)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(int(r.stdout), sum(f.stat().st_size for f in (self.dump / f'updates/{VER}/romfs').rglob('*') if f.is_file()))
        n = nup.open_nup(self.nup)
        self.assertEqual({nup.FILE.unpack_from(n.toc, n.o_file + nup.FILE.size * i)[6] for i in range(n.nf)}, {nup.RAW})


class Damaged(Fixture):
    def bad(self, data, name):
        p = self.root / name; p.write_bytes(data); self.addCleanup(p.unlink)
        return p

    def test_one_complete_frame_per_extent(self):
        z = nup.zstd()
        data = z.compress(BIG, options={z.CompressionParameter.checksum_flag: 1})
        for name, frame, size in (('cut', data[:-1], len(BIG)), ('longer', data, len(BIG) - 1),
                                  ('shorter', data, len(BIG) + 1), ('extra', data + z.compress(b''), len(BIG))):
            path = self.bad(frame, name)
            for small in (0, nup.SMALL):
                with self.subTest(name=name, small=small), mock.patch.object(nup, 'SMALL', small):
                    with nup._Zstd(path, 0, len(frame), size) as r, self.assertRaisesRegex(nup.Error, 'zstd extent'):
                        r.seek(size - 1)
                        r.read(1)
                    with nup._Zstd(path, 0, len(frame), size) as r, self.assertRaisesRegex(nup.Error, 'zstd extent'):
                        r.fileno()

    def test_frame_without_content_size(self):
        z = nup.zstd()
        data = z.compress(BIG, options={z.CompressionParameter.content_size_flag: 0})
        path = self.bad(data, 'stream')
        for small in (0, nup.SMALL):
            with self.subTest(small=small), mock.patch.object(nup, 'SMALL', small), nup._Zstd(path, 0, len(data), len(BIG)) as r:
                self.assertEqual(r.read(4), BIG[:4])
                self.assertEqual(r.read(), BIG[4:])

    def toc_fixed(self, d):   # the TOC's SHA-256 written again after a change to it, so the check after the hash is the one that refuses
        toc_size = struct.unpack_from('<Q', d, 0x10)[0]
        d[0x18:0x38] = hashlib.sha256(d[0x80:0x80 + toc_size]).digest()
        return d

    def test_refused(self):
        good = bytearray(self.nup.read_bytes()); n = nup.open_nup(self.nup)
        cases = [('truncated', good[:-100], 'bytes, the superblock says'), ('short', good[:0x40], 'shorter than its superblock'),
                 ('magic', b'NUQ' + good[3:], 'not a NUP file'), ('major', b'NUP\x02' + good[4:], 'format 2')]
        d = bytearray(good); d[0x80 + 0x40] ^= 1; cases.append(('toc hash', d, 'SHA-256'))
        d = bytearray(good); struct.pack_into('<I', d, 0x4C, 2); cases.append(('sb flags', d, 'unknown superblock flags'))
        f0 = next(i for i in range(n.nf) if n.record(n.nd + i)[0])   # a file with content
        d = bytearray(good); d[0x80 + n.o_file + nup.FILE.size * f0 + 0x40] = 3; cases.append(('codec', self.toc_fixed(d), 'unknown codec 3'))
        d = bytearray(good); d[0x80 + n.o_pkg + 0x18] = 5; cases.append(('kind', self.toc_fixed(d), 'unknown kind 5'))
        d = bytearray(good); d[0x80 + n.o_pkg + 0x19] = 2; cases.append(('pkg flags', self.toc_fixed(d), 'unknown flags'))
        d = bytearray(good); struct.pack_into('<Q', d, 0x80 + n.o_file + nup.FILE.size * f0 + 0x10, len(good) - 8)
        cases.append(('extent', self.toc_fixed(d), 'extent out of the blob region'))
        d = bytearray(good); struct.pack_into('<I', d, 0x80 + n.o_pkg + 0x10, n.nd + 5); cases.append(('dir index', self.toc_fixed(d), 'out of range'))
        for name, data, msg in cases:
            with self.subTest(name), self.assertRaisesRegex(nup.Error, msg): nup.Nup(self.bad(bytes(data), f'{name}.nup'))

    def test_toc_anywhere_after_the_header(self):
        good = self.nup.read_bytes(); n = nup.open_nup(self.nup); size = len(n.toc)
        gap = bytearray(good[:0x80] + bytes(0x100) + good[0x80:])   # everything after the header moved up
        struct.pack_into('<QQ', gap, 0x38, n.blob + 0x100, len(gap)); struct.pack_into('<Q', gap, 8, 0x180)
        for at in [n.o_pkg + nup.PKG.size * i + 0x20 for i in range(len(n.packages))] + [n.o_file + nup.FILE.size * i + 0x10 for i in range(n.nf)]:
            off, = struct.unpack_from('<Q', gap, 0x180 + at)
            if off: struct.pack_into('<Q', gap, 0x180 + at, off + 0x100)
        gap[0x18:0x38] = hashlib.sha256(gap[0x180:0x180 + size]).digest()
        last = bytearray(good + bytes(-len(good) % 16) + n.toc); last[0x80:0x80 + size] = bytes(size)
        struct.pack_into('<Q', last, 0x40, len(last)); struct.pack_into('<Q', last, 8, len(last) - size)
        for name, data in (('gap', gap), ('last', last)):
            with self.subTest(name):
                m = nup.Nup(self.bad(bytes(data), f'toc-{name}.nup'))
                self.assertEqual([p.selector for p in m.packages], [p.selector for p in n.packages])
                for i in range(n.nf): self.assertEqual(m.read(n.nd + i), n.read(n.nd + i))
        first = min(n.record(n.nd + i)[1] for i in range(n.nf) if n.record(n.nd + i)[0])
        over = bytearray(good); over[first:first + size] = n.toc; struct.pack_into('<Q', over, 8, first); struct.pack_into('<Q', over, 0x40, len(over))
        early = bytearray(good); struct.pack_into('<Q', early, 8, 0x70)
        for name, data, msg in (('over', over, 'overlapping extents'), ('early', early, 'bad region bounds')):
            with self.subTest(name), self.assertRaisesRegex(nup.Error, msg): nup.Nup(self.bad(bytes(data), f'toc-{name}.nup'))

    def test_damaged_zstd_frame(self):   # a frame whose bytes are wrong: an Error (or zstd's own), never short data taken as the file
        d = bytearray(self.nup.read_bytes()); n = nup.open_nup(self.nup)
        size, off, stored, _, codec = n.record(n.node(f'update/{VER}/romfs/Shader/big.bin'))
        self.assertEqual(codec, nup.ZSTD)
        d[off + stored // 2:off + stored // 2 + 16] = bytes(16)
        p = self.bad(bytes(d), 'frame.nup'); m = nup.Nup(p)
        k = m.node(f'update/{VER}/romfs/Shader/big.bin')
        try: same = m.read(k) == BIG
        except Exception: same = False
        self.assertFalse(same and m.verify(k))

    def test_verify_names_every_damaged_file(self):   # Forgejo #291, #342: zeros over a run of extents (a cut or sparse copy): the CLI names each file, it does not stop at the first
        d = bytearray(self.nup.read_bytes()); n = nup.open_nup(self.nup)
        _, off, stored, _, _ = n.record(n.node(f'update/{VER}/romfs/Shader/big.bin'))
        d[off:off + stored] = bytes(stored)
        p = self.bad(bytes(d), 'hole.nup')
        r = subprocess.run([sys.executable, str(REPO / 'prepare/formats/nup.py'), str(p), 'verify', f'update/{VER}/romfs'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn('big.bin', r.stdout); self.assertRegex(r.stdout, r'\d+ files, [1-9]\d* bad')

    def test_extent_not_a_frame_says_what_it_holds(self):   # issue 445: "Unknown frame descriptor" alone did not say whether the copy or the writer was at fault
        good = self.nup.read_bytes(); n = nup.open_nup(self.nup)
        rel = f'update/{VER}/romfs/Shader/big.bin'
        _, off, stored, _, codec = n.record(n.node(rel)); self.assertEqual(codec, nup.ZSTD)
        for case, data, held in (('zeros', bytes(stored), 'zeros, not a zstd frame'), ('raw', BIG[:stored], 'bytes that are not a zstd frame \\(00 01 02 03'),
                                 ('middle', good[off:off + 16] + bytes(stored - 16), 'a zstd frame damaged after its start')):
            d = bytearray(good); d[off:off + stored] = data
            p = self.bad(bytes(d), f'{case}.nup'); m = nup.Nup(p)
            for small, peek in ((nup.SMALL, nup.PEEK), (nup.SMALL, 0), (1000, 0)):   # the prefix read, the whole load, the stream
                with self.subTest(case, small=small, peek=peek), mock.patch.object(nup, 'SMALL', small), mock.patch.object(nup, 'PEEK', peek), \
                        self.assertRaisesRegex(nup.Error, f"'big.bin', zstd extent at {off:#x} .*the extent holds {held}.*copy it again"):
                    with m.open(m.node(rel)) as f: f.read(4); f.read()


SWITCH = 0x010019A01E2F2000
EDITION = 0x040019A01E2F2001


def two_bases(root, reverse=False, second=EDITION, record=None, make_module=module, data_only=False, original=SWITCH,
              nested=False, compressed=False, missing=None):
    """Use a second version as a second base, keeping the writer and ordinary fixtures single-base."""
    src = root / 'source'
    for sub, tid, tag in [('base', original, 'original'), ('updates/1', second, 'edition'), (f'updates/{VER}', original, 'patch')]:
        d = src / sub
        (d / 'romfs').mkdir(parents=True)
        (d / 'romfs/which').write_text(tag)
        if data_only and tag == 'patch': continue
        (d / 'exefs').mkdir()
        meta = bytearray(npdm(tid))
        meta[0xc] = 1
        (d / 'exefs/main.npdm').write_bytes(meta)
        (d / 'exefs/main').write_bytes(make_module(tag.encode()))
    (src / f'dlc/{original + 0x1001:016x}/0/romfs').mkdir(parents=True)
    edition = src / 'updates/1'
    if missing: (edition / missing).unlink()
    if nested:
        # Put the package root inside the writer's RomFS so it can hold program/1/{exefs,romfs}.
        sub = edition / 'romfs/program/1'
        (sub / 'romfs').mkdir(parents=True)
        (edition / 'romfs/which').rename(sub / 'romfs/which')
        (edition / 'exefs').rename(sub / 'exefs')
    out = write_nup(src, root / 'Pair.nup', *([] if compressed else ['--raw']))
    b = bytearray(out.read_bytes())
    start = 0x80 + nup.TOC.size
    mid, end = start + nup.PKG.size, start + 2 * nup.PKG.size
    assert b[mid + 0x18] == nup.UPDATE and struct.unpack_from('<I', b, mid + 0x14)[0] == 1
    struct.pack_into('<IB', b, mid + 0x14, 0, nup.BASE)
    if nested:
        n = nup.Nup(out)
        sub = n.select('update/1').romfs
        struct.pack_into('<III', b, mid + 8, sub, n.find('program/1/exefs', sub), nup.NONE)
        struct.pack_into('<Q', b, mid, second)
    if record is not None: struct.pack_into('<Q', b, mid, record)
    if reverse: b[start:mid], b[mid:end] = b[mid:end], b[start:mid]
    write_toc(out, b)
    return out


def write_toc(out, b):
    b[0x18:0x38] = hashlib.sha256(b[0x80:0x80 + struct.unpack_from('<Q', b, 0x10)[0]]).digest()
    out.write_bytes(b)


def one_version(root, sub, tid, data='own', left_out=None):
    """A .nup of one package. data: its RomFS's one file, None for no RomFS. left_out: its exefs/ and romfs/ lie there in its root, and its record names only the exefs/"""
    d = root / 'src' / sub
    (d / 'exefs').mkdir(parents=True); (d / 'exefs/main').write_bytes(module(sub.encode())); meta = bytearray(npdm(tid)); meta[0xc] = 1; (d / 'exefs/main.npdm').write_bytes(meta)
    if data: (d / 'romfs').mkdir(); (d / 'romfs/which').write_text(data)
    if left_out is not None:   # inside the writer's RomFS, which becomes the package's root, as two_bases does
        inner = d / 'inner' / left_out; inner.mkdir(parents=True)
        for part in ('exefs', 'romfs'): (d / part).rename(inner / part)
        (d / 'inner').rename(d / 'romfs')
        shutil.copytree(d / 'romfs' / left_out / 'exefs', d / 'exefs')
    out = write_nup(root / 'src', root / 'Game.nup', '--raw')
    if left_out is not None:
        n, b = nup.Nup(out), bytearray(out.read_bytes()); top = n.packages[0].romfs
        struct.pack_into('<III', b, 0x80 + nup.TOC.size + 8, top, n.find(f'{left_out}/exefs'.lstrip('/'), top), nup.NONE)
        write_toc(out, b)
    return out


def data_fixtures(root):
    """Files whose record leaves out the data folder, an update without data beside the base's file, and files that hold no data at all"""
    for name, sub, tid, left_out in [('edition', 'base', EDITION, 'program/1'), ('game', 'base', SWITCH, 'program/0'), ('update', f'updates/{VER}', SWITCH, 'program/0'), ('root', 'base', SWITCH, '')]:
        one_version(root / name, sub, tid, left_out=left_out)
    one_version(root / 'beside', 'base', SWITCH, 'base')
    one_version(root / 'only-update', f'updates/{VER}', SWITCH, None)
    shutil.copy(root / 'only-update/Game.nup', root / 'beside/Update.nup')
    one_version(root / 'no-data', 'base', EDITION, None)
    return root


class DataLeftOut(unittest.TestCase):
    """Good files that were refused for missing data: the three readers find the RomFS beside the ExeFS the record names, and an update without data of its own uses the base's"""
    def setUp(self): self.root = data_fixtures(Path(self.enterContext(tempfile.TemporaryDirectory())).resolve())

    def test_tools(self):
        for name, selector in [('edition', 'base'), ('game', 'base'), ('update', f'update/{VER}'), ('root', 'base')]:
            with self.subTest(name):
                f = self.root / name / 'Game.nup'; n = nup.open_nup(f)
                self.assertEqual(n.read(n.node(f'{selector}/romfs/which')), b'own')
                gamedump.scan(f)
        game = self.root / 'beside/Game.nup'
        _, vers, _ = gamedump.scan(game)
        self.assertEqual([str(gamedump.version_part(game, vers, VER, part)) for part in ('exefs', 'romfs')],
                         [f'{self.root}/beside/Update.nup:update/{VER}/exefs', f'{game}:base/romfs'])
        for name in ('only-update', 'no-data'):
            with self.assertRaisesRegex(gamedump.Error, 'no RomFS'): gamedump.scan(self.root / name / 'Game.nup')

    @unittest.skipUnless(shutil.which('cc') or shutil.which('clang'), 'no C compiler')
    def test_host(self):
        tests = REPO / 'runtime/tests'
        subprocess.run(['make', '-C', str(tests), 'GAME=040074A01BF12000', 'build/t_nup_dump'], check=True, capture_output=True, text=True)
        for name, selector, folder in [('edition', 'base', 'base/romfs/program/1/romfs'), ('game', 'base', 'base/romfs/program/0/romfs'),
                                       ('update', f'update/{VER}', f'updates/{VER}/romfs/program/0/romfs'), ('root', 'base', 'base/romfs/romfs')]:
            with self.subTest(name):
                r = subprocess.run([str(tests / 'build/t_nup_dump'), f'{self.root / name}/Game.nup:{selector}', str(self.root / name / 'src' / folder)], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


class Editions(unittest.TestCase):
    def test_package_labels_are_not_program_ids(self):
        for label, reverse, nested in [(SWITCH, True, False), (0, False, False), (EDITION, True, True), (SWITCH, False, True)]:
            with self.subTest(label=label, reverse=reverse, nested=nested), tempfile.TemporaryDirectory() as tmp:
                f = two_bases(Path(tmp), reverse, record=label, nested=nested, compressed=nested and have_zstd())
                self.assertEqual(gamedump.scan(f)[0], SWITCH)
                n = nup.open_nup(f)
                self.assertEqual(n.select('program/1').title_id, EDITION)
                self.assertEqual(n.read(n.node('base/romfs/which')), b'original')
                self.assertEqual(n.read(n.node('program/1/romfs/which')), b'edition')

    def test_incomplete_pair(self):
        for missing in ['exefs/main', 'exefs/main.npdm']:
            with self.subTest(missing=missing), tempfile.TemporaryDirectory() as tmp:
                f = two_bases(Path(tmp), record=SWITCH, missing=missing)
                with self.assertRaisesRegex(nup.Error, 'exefs/main'):
                    nup.Nup(f)

    def test_pair_requires_matching_data_and_metadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            f = two_bases(Path(tmp), nested=True, record=SWITCH)
            n = nup.Nup(f)
            edition = 0x80 + n.o_pkg + nup.PKG.size
            update = edition + nup.PKG.size
            good = f.read_bytes()
            for offset, value, error in [
                    (edition + 8, struct.pack('<I', n.select('base').root), 'RomFS'),
                    (update, struct.pack('<Q', EDITION), 'update'),
                    (update + 0x18, bytes([nup.BASE]), '3 base packages'),
                    (n.record(n.node('program/1/exefs/main.npdm'))[1] + 0x90, bytes(8), 'SHA-256')]:
                with self.subTest(error=error):
                    b = bytearray(good)
                    b[offset:offset + len(value)] = value
                    write_toc(f, b)
                    with self.assertRaisesRegex(nup.Error, error): nup.Nup(f)

    def test_choose_by_program_not_order(self):
        for reverse in (True, False):
            with self.subTest(reverse=reverse), tempfile.TemporaryDirectory() as tmp:
                f = two_bases(Path(tmp).resolve(), reverse)
                app, versions, dlc = gamedump.scan(f)
                self.assertEqual((app, list(versions), list(dlc)), (SWITCH, [VER], [SWITCH + 0x1001]))
                n = nup.open_nup(f)
                self.assertEqual(n.select('base').title_id, SWITCH)
                self.assertEqual(n.default().version, VER)
                self.assertEqual(n.read(n.node('base/romfs/which')), b'original')
                self.assertEqual(n.read(n.node('program/1/romfs/which')), b'edition')
                ver, p = gamedump.program_dir(f, 1)
                self.assertEqual((ver, gamedump.program_id(p / 'exefs/main.npdm')), (0, EDITION))
                self.assertEqual((p / 'exefs/main').read_bytes(), module(b'edition'))
                self.assertIsNone(gamedump.program_dir(f, 2))

    def test_collection(self):   # programs of the application's own platform, and program 0 only in its update, as an imported base and update are
        with tempfile.TemporaryDirectory() as tmp:
            f = two_bases(Path(tmp).resolve(), second=SWITCH + 1, record=SWITCH + 1)
            n = nup.open_nup(f)
            self.assertEqual({p.selector: p.title_id for p in n.packages if p.kind != nup.ADDON}, {'base': SWITCH, 'program/1': SWITCH + 1, f'update/{VER}': SWITCH})
            b = bytearray(f.read_bytes())
            start = 0x80 + nup.TOC.size
            struct.pack_into('<IB', b, start + 0x14, VER - 1, nup.UPDATE)   # the first record: the original
            write_toc(f, b)
            n = nup.Nup(f)
            self.assertEqual([p.selector for p in n.packages if p.kind != nup.ADDON], [f'update/{VER - 1}', 'program/1', f'update/{VER}'])
            self.assertEqual(gamedump.scan(f)[0], SWITCH)
            self.assertEqual(n.read(n.node('program/1/romfs/which')), b'edition')

    def test_sibling_game_is_not_an_update(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            f = two_bases(root)
            src = root / 'source'
            (src / 'updates/1').rename(root / 'other')
            (src / f'updates/{VER}').rename(src / f'updates/{VER + 1}')
            write_nup(src, root / 'Sibling.nup', '--raw')
            self.assertEqual(list(gamedump.scan(f)[1]), [VER])

    def test_refuse_unrelated_duplicate_or_mislabeled(self):
        for tid, record in [(SWITCH, None), (EDITION + 0x2000, None), (SWITCH, EDITION),
                            (EDITION + 0x2000, SWITCH), (EDITION, EDITION + 0x2000)]:
            with self.subTest(tid=tid, record=record), tempfile.TemporaryDirectory() as tmp:
                f = two_bases(Path(tmp), second=tid, record=record)
                with self.assertRaisesRegex(gamedump.Error, 'base packages|program ID'):
                    gamedump.scan(f)


class Tools(Fixture):
    def test_pack_dump_scan(self):
        app, vers, dlc = gamedump.scan(self.nup)
        self.assertEqual((app, {v: str(p) for v, p in vers.items()}, {t: str(p) for t, p in dlc.items()}),
                         (TID, {VER: f'{self.nup}:update/{VER}'}, {DLC: f'{self.nup}:addon/{DLC:016x}/romfs'}))
        self.assertEqual(str(gamedump.version_dir(self.nup, vers, 0)), f'{self.nup}:base')
        self.assertEqual(gamedump.scan(self.dump)[0], app)

    def test_program_1_nup(self):   # BananaNative #356: a .nup of a folder whose base/ is a Switch 2 Edition's program 1 is that program's, as the folder is; its add-ons index as the folder's
        src = self.root / 'Edition'; self.addCleanup(shutil.rmtree, src, True)
        (src / 'base/exefs').mkdir(parents=True); (src / 'base/romfs').mkdir(); (src / 'dlc' / f'{DLC:016x}/0/romfs').mkdir(parents=True)
        (src / 'base/exefs/main').write_bytes(module(b'program 1')); (src / 'base/exefs/main.npdm').write_bytes(npdm(TID + 1))
        (src / 'base/romfs/a.txt').write_text('program 0\'s RomFS'); (src / 'dlc' / f'{DLC:016x}/0/romfs/dlcfile').write_text('dlc')
        n = write_nup(src, self.root / 'Edition.nup'); self.addCleanup(n.unlink)
        for s in (src, n):
            app, _, dlc = gamedump.scan(s)
            self.assertEqual((app, list(dlc), gamedump.dlc_index(DLC, app)), (TID + 1, [DLC], 1), s)
            self.assertEqual([str(r) for r in gamedump.split_addons(app, dlc)], [str(dlc[DLC])], s)

    def test_pack_android_same_pack(self):
        try: import capstone, lz4.block   # noqa: F401  (pack_android.py checks them before any work)
        except ImportError: self.skipTest('no capstone / lz4 (platform/android/environment.yml)')
        import pack_android
        def fake_rewrite(py, srcs, out, jobs, g, in_process=False, reuse=None):   # the rewriter's input as it reads it (nso.py), as its output
            for m, src in srcs.items():
                (out / f'{m}.patched.bin').write_bytes(bytes(nso.read(str(pack_android.rewriter_src(src, out, m))).image)); (out / f'{m}.android.key').write_text(pack_android.rewrite_key(src, g) + '\n')
            return []   # no parts for swap_in: the files are in the pack already
        packs = {}
        for tag, src in (('folder', self.dump), ('nup', self.nup)):
            out = self.root / f'pack-{tag}'; self.addCleanup(shutil.rmtree, out, True)
            argv = ['pack_android.py', str(src), '--out', str(out), '--no-shaders', '--in-process']
            with mock.patch.object(sys, 'argv', argv), mock.patch.object(pack_android, 'rewrite', fake_rewrite), mock.patch('sys.stdout', io.StringIO()):
                pack_android.main()
            packs[tag] = out
        rows = {t: (p / 'pack.tsv').read_text().splitlines() for t, p in packs.items()}
        self.assertIn(f'romfs\tupdates/{VER}/romfs', rows['folder']); self.assertIn('aoc\t1\tdlc/040074a01bf13001/0/romfs', rows['folder'])
        self.assertIn(f'romfs\tGame.nup:update/{VER}/romfs', rows['nup']); self.assertIn(f'aoc\t1\tGame.nup:addon/{DLC:016x}/romfs', rows['nup'])
        strip = lambda rs: [r for r in rs if not r.startswith(('romfs\t', 'aoc\t'))]
        self.assertEqual(strip(rows['nup']), strip(rows['folder']))
        for m in ('main', 'sdk'):
            self.assertEqual((packs['nup'] / f'{m}.patched.bin').read_bytes(), (packs['folder'] / f'{m}.patched.bin').read_bytes())
            self.assertEqual((packs['nup'] / f'{m}.android.key').read_text(), (packs['folder'] / f'{m}.android.key').read_text())   # the same input bytes


class Descriptor(Fixture):
    """A .nup read through a descriptor (DM_NUP_FD=<fd>:<path>, the phone's packer for a .nup picked with the file picker): the tools name it by a stand-in path where
    nothing is, and read the same bytes as from the file's own path"""
    def setUp(self):
        self.stand = self.root / 'picked' / '0123456789abcdef' / 'Game.nup'
        self.stand.parent.mkdir(parents=True, exist_ok=True)
        self.fd = os.open(self.nup, os.O_RDONLY)
        self.addCleanup(os.close, self.fd)
        env = mock.patch.dict(os.environ, {'DM_NUP_FD': f'{self.fd}:{self.stand}'})
        env.start(); self.addCleanup(env.stop)

    def test_reads_through_the_descriptor(self):
        self.assertFalse(self.stand.exists())
        self.assertTrue(nup.is_nup(self.stand))
        n = nup.open_nup(self.stand)
        self.assertEqual(n.path, str(self.stand))
        self.assertEqual([p.selector for p in n.packages], [p.selector for p in nup.open_nup(self.nup).packages])
        for sel in ('base/romfs', f'update/{VER}/romfs', f'update/{VER}/exefs', f'addon/{DLC:016x}/romfs'):
            self.assertEqual(self.tree(romfs.Path(f'{self.stand}:{sel}')), self.tree(romfs.Path(f'{self.nup}:{sel}')), sel)
        with romfs.open(f'{self.stand}:base/romfs/random.bin', 'rb') as f, romfs.mmap.mmap(f.fileno(), 0, access=romfs.mmap.ACCESS_READ) as m:
            self.assertEqual(m[:], (self.dump / 'base/romfs/random.bin').read_bytes())
        self.assertEqual(nup.default_romfs(str(self.stand)), f'{self.stand}:update/{VER}/romfs')
        self.assertEqual(os.lseek(self.fd, 0, os.SEEK_CUR), 0)   # every read is a pread of a duplicate: the descriptor's own position never moves
        self.assertEqual(os.fstat(self.fd).st_size, os.stat(self.nup).st_size)   # and it stays open

    def test_tools(self):
        app, vers, dlc = gamedump.scan(self.stand)
        self.assertEqual((app, {v: str(p) for v, p in vers.items()}, {t: str(p) for t, p in dlc.items()}),
                         (TID, {VER: f'{self.stand}:update/{VER}'}, {DLC: f'{self.stand}:addon/{DLC:016x}/romfs'}))
        self.assertEqual(romfs.Path(f'{self.stand}:update/{VER}/exefs/main').read_bytes(), (self.dump / f'updates/{VER}/exefs/main').read_bytes())

    def test_only_the_named_path(self):
        other = self.root / 'picked' / 'fedcba9876543210' / 'Game.nup'
        with self.assertRaises(FileNotFoundError): nup.open_nup(other)
        self.assertFalse(nup.is_nup(other))
        self.assertIsNone(nup.resolve(f'{other}:base/romfs'))
        with mock.patch.dict(os.environ, {'DM_NUP_FD': ''}):
            self.assertFalse(nup.is_nup(self.stand))
            self.assertIsNone(nup.fd_of(self.stand))
        with mock.patch.dict(os.environ, {'DM_NUP_FD': f'x:{self.stand}'}): self.assertIsNone(nup.fd_of(self.stand))
        self.assertEqual(nup.fd_of(self.root / 'picked' / '0123456789abcdef' / '.' / 'Game.nup'), self.fd)   # the same path, spelled otherwise

    def test_pack_android_same_pack(self):   # the phone's rewrite and pack steps from the stand-in path: the pack of the file itself
        try: import capstone, lz4.block   # noqa: F401
        except ImportError: self.skipTest('no capstone / lz4 (platform/android/environment.yml)')
        import pack_android
        def fake_rewrite(py, srcs, out, jobs, g, in_process=False, reuse=None):
            for m, src in srcs.items():
                (out / f'{m}.patched.bin').write_bytes(bytes(nso.read(str(pack_android.rewriter_src(src, out, m))).image)); (out / f'{m}.android.key').write_text(pack_android.rewrite_key(src, g) + '\n')
            return []   # no parts for swap_in: the files are in the pack already
        packs = {}
        for tag, src in (('file', self.nup), ('fd', self.stand)):
            out = self.root / f'pack-{tag}'; self.addCleanup(shutil.rmtree, out, True)
            argv = ['pack_android.py', str(src), '--out', str(out), '--no-shaders', '--in-process']
            with mock.patch.object(sys, 'argv', argv), mock.patch.object(pack_android, 'rewrite', fake_rewrite), mock.patch('sys.stdout', io.StringIO()):
                pack_android.main()
            packs[tag] = out
        rows = {t: [r for r in (p / 'pack.tsv').read_text().splitlines() if not r.startswith('packer\t')] for t, p in packs.items()}
        self.assertEqual(rows['fd'], rows['file'])
        for m in ('main', 'sdk'):
            self.assertEqual((packs['fd'] / f'{m}.patched.bin').read_bytes(), (packs['file'] / f'{m}.patched.bin').read_bytes())
            self.assertEqual((packs['fd'] / f'{m}.android.key').read_text(), (packs['file'] / f'{m}.android.key').read_text())


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
def block_fixtures(root):
    """Small, unencrypted fixtures for both readers. The writer itself stays raw or zstd."""
    data = b'A' * 4096 + bytes(range(256)) * 16 + b'C' * 197
    files = {'romfs/entry.utoc': data, 'romfs/tail': b'A' * 4096 + b'end',
             'exefs/main': module(b'blocks'), 'exefs/main.npdm': npdm(TID)}
    for name, content in files.items():
        path = root / 'src/base' / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
    raw = write_nup(root / 'src', root / 'raw.nup', '--raw')
    a = nup.open_nup(raw)
    b = bytearray(raw.read_bytes()[:a.blob])
    for name, content in files.items():
        parts = []
        for at in range(0, len(content), 4096):
            part = content[at:at + 4096]
            if part == b'A' * 4096 or part == b'C' * 197:
                # One literal, match at distance 1, five final literals.
                n, extra = divmod(len(part) - 25, 255)
                part = b'\x1f' + part[:1] + b'\1\0' + b'\xff' * n + bytes([extra, 0x50]) + part[:5]
            elif len(part) >= 26 and part[2:] == part[:-2]:   # the module's data segment, distance 2
                n, extra = divmod(len(part) - 26, 255)
                part = b'\x2f' + part[:2] + b'\2\0' + b'\xff' * n + bytes([extra, 0x50]) + part[-5:]
            parts.append(part)
        offsets = [16 + 8 * (len(parts) + 1)]
        for part in parts: offsets.append(offsets[-1] + len(part))
        b.extend(bytes(-len(b) % 16))
        r = 0x80 + a.o_file + 0x50 * (a.node('base/' + name) - a.nd)
        struct.pack_into('<QQ', b, r + 16, len(b), offsets[-1])
        b[r + 64] = 2
        if name == 'romfs/entry.utoc': rec, start, ends = r, len(b), offsets
        b.extend(struct.pack('<4sIII', b'LZ4B', 12, len(parts), 0))
        b.extend(struct.pack(f'<{len(offsets)}Q', *offsets))
        b.extend(b''.join(parts))
    struct.pack_into('<Q', b, 64, len(b))
    write_toc(root / 'blocks.nup', b)
    for name, pos, fmt, value in [
        ('unsupported', start, '4s', b'OTH2'), ('shift', start + 4, 'I', 11), ('shift-high', start + 4, 'I', 17),
        ('count', start + 8, 'I', 0xffffffff), ('flags', start + 12, 'I', 1), ('codec-flags', rec + 65, 'B', 1),
        ('first', start + 16, 'Q', ends[0] - 1), ('repeat', start + 24, 'Q', ends[0]),
        ('back', start + 32, 'Q', ends[1] - 1), ('overflow', start + 32, 'Q', 1 << 63),
        ('last', start + 40, 'Q', ends[3] - 1), ('partial', rec + 8, 'Q', 8193),
        ('empty', rec + 8, 'Q', 0), ('short', rec + 24, 'Q', 16), ('oversize', rec + 8, 'Q', (1 << 64) - 1),
        ('broken', start + ends[2] + 2, 'H', 0), ('short-output', start + ends[2] + 4, 'B', 1),
        ('short-tail', start + ends[2], '11s', b'\x2fCC\1\0\xac\x40CCCC'),   # correct size and digest, but only four final literals
        ('digest', start + ends[1], 'B', 42)]:
        bad = b.copy()
        struct.pack_into('<' + fmt, bad, pos, value)
        write_toc(root / (name + '.nup'), bad)
    # Over 4 GiB, including an offset beyond 32 bits. Only prefix and tail reads, so no digest of the hole is needed.
    count, size = 65537, (1 << 32) + 4
    first = 16 + 8 * (count + 1)
    b.extend(bytes(-len(b) % 16))
    start = len(b)
    struct.pack_into('<QQQ', b, rec + 8, size, start, first + size)
    struct.pack_into('<Q', b, 64, start + first + size)
    b.extend(struct.pack('<4sIII', b'LZ4B', 16, count, 0))
    for i in range(count): b.extend(struct.pack('<Q', first + i * 65536))
    b.extend(struct.pack('<Q', first + size) + b'head')
    sparse = root / 'sparse.nup'
    write_toc(sparse, b)
    with sparse.open('r+b') as f:
        f.seek(start + first + size - 4)
        f.write(b'tail')


class Lz4b(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(cls.enterClassContext(tempfile.TemporaryDirectory()))
        block_fixtures(cls.root)

    def test_seek_mmap_and_verify(self):
        path = self.root / 'blocks.nup'
        a = nup.open_nup(path)
        for k in range(a.nd, a.nd + a.nf): self.assertTrue(a.verify(k))
        for name in ('entry.utoc', 'tail'):
            data = (self.root / 'src/base/romfs' / name).read_bytes()
            with romfs.open(f'{path}:base/romfs/{name}', 'rb') as f:
                for off in (4093, 0, 8189, len(data) - 2, len(data) + 1):
                    f.seek(off)
                    self.assertEqual(f.read(17), data[off:off + 17])
                f.seek(-3, 2)
                with romfs.mmap.mmap(f.fileno(), 0, access=romfs.mmap.ACCESS_READ) as m:
                    self.assertEqual(m[:], data)
                self.assertEqual(f.read(), data[-3:])

    def test_large_random_reads(self):
        with mock.patch.object(nup, 'pread', wraps=nup.pread) as read:
            a = nup.Nup(self.root / 'sparse.nup')
            with a.open(a.node('base/romfs/entry.utoc')) as f:
                self.assertEqual(f.read(4), b'head')
                f.seek(-6, 2)
                self.assertEqual(f.read(12), b'\0\0tail')
                f.seek(0)
                self.assertEqual(f.read(4), b'head')
            self.assertLessEqual(max(call.args[1] for call in read.call_args_list), 65536)
            self.assertLess(sum(call.args[1] for call in read.call_args_list), 1 << 20)
        with romfs.open(f'{self.root}/sparse.nup:base/romfs/entry.utoc', 'rb') as f, \
                mock.patch.object(nup.tempfile, 'TemporaryFile', side_effect=AssertionError('staged a sparse file')), \
                romfs.byte_ranges(f) as data:
            self.assertEqual(data[2**32 - 2:2**32 + 4], b'\0\0tail')
            self.assertEqual(f.read(4), b'head')

    def test_picked_file(self):
        stand = self.root / 'picked.nup'
        with (self.root / 'blocks.nup').open('rb') as picked, \
                mock.patch.dict(os.environ, {'DM_NUP_FD': f'{picked.fileno()}:{stand}'}):
            with romfs.open(f'{stand}:base/romfs/entry.utoc', 'rb') as f:
                f.seek(8189)
                self.assertEqual(f.read(8), b'\xfd\xfe\xffCCCCC')
            self.assertEqual(picked.tell(), 0)

    def test_damaged(self):
        for path in self.root.glob('*.nup'):
            if path.stem in ('blocks', 'raw', 'sparse', 'unsupported'): continue
            with self.subTest(path.stem):
                if path.stem in ('broken', 'short-output', 'short-tail', 'digest'):
                    a = nup.Nup(path)
                    k = a.node('base/romfs/entry.utoc')
                    if path.stem == 'digest': self.assertFalse(a.verify(k))
                    else:
                        with a.open(k) as f:
                            self.assertEqual(f.read(4), b'AAAA')
                            f.seek(-1, 2)
                            with self.assertRaisesRegex(nup.Error, 'LZ4B block'): f.read()
                else:
                    with self.assertRaises(nup.Error): nup.Nup(path)

    def test_prepare_after_replacement(self):
        import pack_android
        tmp = Path(self.enterContext(tempfile.TemporaryDirectory()))
        path = tmp / 'game.nup'
        shutil.copyfile(self.root / 'unsupported.nup', path)
        with self.assertRaisesRegex(gamedump.Error, 'unsupported codec 2.*retry'): gamedump.scan(path)
        shutil.copyfile(self.root / 'blocks.nup', path)
        self.assertEqual(gamedump.scan(path)[0], TID)
        src = romfs.Path(f'{path}:base/exefs/main')
        plain = pack_android.rewriter_src(src, tmp / 'out', 'main')
        self.assertEqual(nso.read(plain).image, nso.read(self.root / 'src/base/exefs/main').image)


class Launcher(unittest.TestCase):
    """The launcher's side on the JVM: app/src/jvmtest NupJvmTest (its header) with Nup, Zstd, Pack, Profile and ShaderLibs and a stub BuildConfig: the reader,
    DM_ROMFS / DM_AOC_DIR rows, and which folders and .nup files Prepare starts from (Pack.isDump: an update, or the base game alone). The zstd fixtures need a Python with zstd"""
    STUB = '''package dev.nxnative.android;
public final class BuildConfig {
    public static final String NX_FPS_PLANS = "";
    public static final String NX_PROFILES = "040074A01BF12000\\tDonkey Kong Bananza\\t22852\\tabcdef012345\\t458752 main=aa\\n040015100B514001\\tEdition\\t1\\tabcdef012345\\t0 main=aa";
    public static final String NX_DMSH_VK_CHAIN = "6607c8d19abc";
    public static final String NX_DMSH_VK_ABI = "01b52a48538b";
}
'''

    def test_jvm(self):
        src = launcher_src.APP / 'main/java/dev/nxnative/android'
        t = Path(tempfile.mkdtemp(prefix='nupjvm_'))
        try:
            (t / 'BuildConfig.java').write_text(self.STUB)
            subprocess.run(['javac', '-d', str(t / 'classes')] + [str(src / f'{c}.java') for c in ('Nup', 'Npdm', 'Nsp', 'Pace', 'NspCrypto', 'NcaSections', 'Nacp', 'Zstd', 'Pack', 'DumpLayout', 'BuildCheck', 'RomfsCheck', 'Frontend', 'Profile', 'VersionExtras', 'Streams', 'ShaderLibs', 'ShaderFailures', 'PickedPath', 'CopyPlan', 'Words')]
                           + [str(launcher_src.APP / 'jvmtest/java/dev/nxnative/android/NupJvmTest.java'), str(t / 'BuildConfig.java')], check=True, capture_output=True, text=True)
            (t / 'run').mkdir()
            two_bases(t / 'run/pair', reverse=True)
            two_bases(t / 'run/bundled', original=0x010015100B514000, second=0x040015100B514001, record=0x010015100B514000)
            two_bases(t / 'run/shared', reverse=True, record=SWITCH, compressed=have_zstd())
            two_bases(t / 'run/nested', record=0, nested=True)
            two_bases(t / 'run/incomplete', record=SWITCH, missing='exefs/main.npdm')
            two_bases(t / 'run/unrelated', record=SWITCH, second=EDITION + 0x2000)
            two_bases(t / 'run/data', data_only=True)
            two_bases(t / 'run/duplicate', second=SWITCH)
            two_bases(t / 'run/collection', second=SWITCH + 1, record=SWITCH + 1)
            two_bases(t / 'run/mislabeled', second=SWITCH, record=EDITION)
            jvm = ['java', '-cp', str(t / 'classes'), 'dev.nxnative.android.NupJvmTest']
            block_fixtures(t / 'blocks')
            r = subprocess.run(['java', '-Xmx96m', *jvm[1:], 'blocks', str(t / 'blocks')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])
            r = subprocess.run(jvm + ['data', str(data_fixtures(t / 'data'))], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])
            r = subprocess.run(jvm + ['editions', str(t / 'run')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])
            r = subprocess.run(jvm + [str(REPO), str(t / 'run')] + ([sys.executable] if have_zstd() else []),
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])
            self.assertRegex(r.stdout, r'^ok \d+')
        finally: shutil.rmtree(t, ignore_errors=True)


if __name__ == '__main__':
    unittest.main()
