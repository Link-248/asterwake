#!/usr/bin/env python3
"""Camelot's archive reader (prepare/formats/cra.py, ported from nxnative b6dbb851) on synthetic data: the file table and the code that locates it, the scramble and its checksum, NARC members and the packing kinds.
The real archive's 8,671 files passing the game's own checksums is the check of the key and the variants; this keeps the layouts from drifting without the game's files."""
import atexit, io, os, shutil, struct, subprocess, sys, tempfile, unittest, zlib
from unittest import mock
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import cra, scan_jobs
from prepare.tests.split_samples import block, deflate
import boot_nro, hashlib, shader_archives, shader_exefs
from test_boot_nro import put


def adrp_add(at, reg, target):
    d = ((target & ~0xfff) - (at & ~0xfff)) >> 12
    return [0x90000000 | (d & 3) << 29 | (d >> 2 & 0x7ffff) << 5 | reg, 0x91000000 | (target & 0xfff) << 10 | reg << 5 | reg]


def mov_w(reg, imm): return 0x52800000 | imm << 5 | reg


def enc(i, s): return bytes((i - c) & 0x7f for c in s.encode()) + b'\0'


class Image:
    """An NRO with the code index_of looks for and a table of (prefix owner, prefix length, own text, suffix, size, offset)"""
    TABLE, SUMS, NAMES, SUFFIX = 0x10000, 0x18000, 0x19000, 0x19100

    def __init__(self, rows, sums=None):
        n = len(rows); d = bytearray(0x20000)
        d[0x10:0x14] = b'NRO0'
        code_end = 0x1000
        struct.pack_into('<I', d, 0x24, code_end)
        words = [0] * 8
        at = 0x100
        words = adrp_add(at, 10, self.TABLE) + [mov_w(12, 0x12), 0x78e1d948, 0x1b0c2028, mov_w(13, n * 2)]
        struct.pack_into(f'<{len(words)}I', d, at, *words)
        at = 0x200
        words = adrp_add(at, 9, self.SUMS) + [0xd28e6aa8, 0xf2aaaca8]
        struct.pack_into(f'<{len(words)}I', d, at, *words)
        at = 0x300
        words = [0x39c00d29, 0x37f801a9, 0x92401d29] + adrp_add(at + 12, 10, self.NAMES) + [0xf869794a]
        struct.pack_into(f'<{len(words)}I', d, at, *words)
        o = self.TABLE + 2 * n
        for i, (back, plen, text, sfx, size, off) in enumerate(rows):
            struct.pack_into('<h', d, self.TABLE + i * 2, o - (self.TABLE + i * 18 + 2 * n))
            rec = bytearray(13)
            struct.pack_into('<HBb', rec, 0, back, plen, sfx)
            struct.pack_into('<I', rec, 4, size ^ 0xff00ff00)
            rec[8:13] = ((off ^ 0xff00ff00ff) & 0xffffffffff).to_bytes(5, 'little')
            body = bytes(rec) + enc(i, text)
            d[o:o + len(body)] = body; o += len(body)
        struct.pack_into('<Q', d, self.NAMES, self.SUFFIX)
        d[self.SUFFIX:self.SUFFIX + 6] = enc(0, '.narc')
        for i, c in enumerate(sums or []): struct.pack_into('<I', d, self.SUMS + i * 4, c)
        self.bytes = bytes(d)


class Table(unittest.TestCase):
    def test_paths(self):
        rows = [(0, 0, '', -1, 0, 0), (0, 0, 'shader/font/$', 0, 0x20, 0x100), (1, 7, 'grass/$', -1, 0x10, 0x200)]
        idx = cra.Index(Image(rows).bytes)
        self.assertEqual((idx.table, idx.count, idx.sums, idx.names), (Image.TABLE, 3, Image.SUMS, Image.NAMES))
        fs = idx.files()
        self.assertEqual([e[1] for e in fs], ['shader/font/font.narc', 'shader/grass/grass'])   # the empty record is left out; '$' is the folder holding it
        self.assertEqual((fs[0][2], fs[0][3], fs[1][2], fs[1][3]), (0x20, 0x100, 0x10, 0x200))

    def test_no_table(self):
        d = bytearray(0x2000); d[0x10:0x14] = b'NRO0'; struct.pack_into('<I', d, 0x24, 0x1000)
        with self.assertRaises(cra.Error): cra.Index(bytes(d))
        with self.assertRaises(cra.Error): cra.Index(bytes(0x100))


class Layout2021(unittest.TestCase):
    """Mario Golf: Super Rush's older layout, through the split's own jobs: the search knew only the newer one and stopped at the archive"""
    def test_the_split_finds_and_reads_its_files(self):
        path, plain, table = 'shader/font.bin', bytes(range(40)), 0x4000
        raw = cra.plain_2021(path, plain.translate(cra.REV8)).translate(cra.REV8)   # (its own inverse, but for the order of the bits and the keys)
        d = bytearray(0x5000); d[0x10:0x14] = b'NRO0'; struct.pack_into('<I', d, 0x24, 0x1000)
        words = adrp_add(0x100, 10, table) + [0xb8a07800 | 10 << 5, mov_w(9, 0x2eca), 0x72a00000 | 0xce46 << 5 | 9]
        struct.pack_into(f'<{len(words)}I', d, 0x100, *words)
        struct.pack_into('<2i', d, table, -8, -40)   # two records right after the table: the empty first one and the file
        rec = table + 40
        struct.pack_into('<II', d, rec + 4, len(raw) ^ cra.SIZE_2021, zlib.crc32(plain) ^ cra.SUM_2021)
        d[rec + 0xc:rec + 0x11] = (16 ^ cra.OFF_2021).to_bytes(5, 'little')
        d[rec + 0x11:rec + 0x12 + len(path)] = bytes(cra.REV8[c ^ 2] for c in path.encode()) + b'\0'
        with tempfile.TemporaryDirectory() as t:
            archive = Path(t) / '42'; archive.write_bytes(b'CRA.' + bytes(12) + raw)
            big, rest = scan_jobs.scan_jobs([(str(archive), '42')], nros=[('nro0.nro', bytes(d))])
            self.assertEqual(rest, [])
            (_, _, (entry,)), = big
            self.assertEqual(entry[1], path)
            with open(archive, 'rb') as f: self.assertEqual(cra.read(f, entry), plain)

    def test_an_archive_without_its_table_costs_only_itself(self):
        with tempfile.TemporaryDirectory() as t:
            archive, other = Path(t) / '42', Path(t) / 'other.bin'; archive.write_bytes(b'CRA.' + bytes(60)); other.write_bytes(bytes(64))
            files = [(str(archive), '42'), (str(other), 'other.bin')]
            big, rest = scan_jobs.scan_jobs(files)
        self.assertEqual(rest, files)
        (_, rel, (kind, why)), = big
        self.assertEqual((rel, kind), ('42', 'unreadable')); self.assertIn('holds its file table', why)


class Scramble(unittest.TestCase):
    def test_stem(self):
        self.assertEqual(cra.stem('shader/font/font.narc'), int.from_bytes(b'font', 'big'))   # 4 at most
        self.assertEqual(cra.stem('a/bc_d.x'), int.from_bytes(b'bc', 'big'))                  # up to the first '_' or '.'
        self.assertEqual(cra.stem('a/grasses'), int.from_bytes(b'gras', 'big'))
        self.assertEqual(cra.stem('objshake.rx'), int.from_bytes(b'objs', 'big'))

    def test_block_and_checksum(self):
        raw = bytes(range(48))
        for path in ('a/one', 'a/two', 'a/three', 'b/four', 'b/five', 'b/six', 'c/seven', 'c/eight', 'd/nine', 'd/ten'):
            plain, total = cra.unscramble(path, raw)
            self.assertEqual(len(plain), 48)
            self.assertNotEqual(plain, raw)
            self.assertEqual(plain[:16], cra.unscramble(path, raw[:16])[0])     # blocks do not depend on each other
            sum_of = sum(struct.unpack_from('<Q', cra.unscramble(path, raw[i:i + 16])[0], 0 if cra.key(path) & 1 else 8)[0] for i in range(0, 48, 16)) & cra.M64
            self.assertEqual(total, sum_of)                                     # the sum is of the xored word, wherever the variant writes it
        self.assertEqual(sorted({cra.key(p) & 7 for p in map(str, range(200))}), list(range(8)))   # all 8 variants occur

    def test_read_checks(self):
        path = 'x/file'; raw = bytes((i * 7) & 0xff for i in range(32))
        plain, total = cra.unscramble(path, raw)
        good = (0, path, 25, 16, ((total >> 32) ^ total) & 0xffffffff, cra.LAYOUT)
        f = io.BytesIO(bytes(16) + raw)
        self.assertEqual(cra.read(f, good), plain[:25])
        self.assertEqual(cra.head(f, good), cra.unscramble(path, raw[:16])[0])
        with self.assertRaises(cra.Error): cra.read(f, (0, path, 25, 16, good[4] ^ 1, cra.LAYOUT))


_libcra = []


def libcra():
    """A build of libcra (prepare/formats/cra_unscramble.c, as platform/android/ondevice/build.sh builds it, with this machine's cc) in a temporary folder, made once;
    None without a compiler"""
    if not _libcra:
        lib = None
        if shutil.which('cc'):
            tmp = tempfile.mkdtemp(); atexit.register(shutil.rmtree, tmp, True)
            lib = os.path.join(tmp, 'libcra.dylib' if sys.platform == 'darwin' else 'libcra.so')
            src = os.path.join(os.path.dirname(os.path.abspath(cra.__file__)), 'cra_unscramble.c')
            r = subprocess.run(['cc', '-dynamiclib' if sys.platform == 'darwin' else '-shared', '-fPIC', '-O2', '-Wall', '-Werror', '-o', lib, src], capture_output=True, text=True)
            if r.returncode: raise AssertionError(f'libcra does not build:\n{r.stdout}{r.stderr}')
        _libcra.append(lib)
    return _libcra[0]


class Native(unittest.TestCase):
    """libcra (DM_CRA_LIB; libcra.so in the APK): the phone's split runs in one process, and the Python unscramble was 77 % of its time. It must give
    the Python's bytes and sum for every variant, whole blocks only (a tail shorter than a block is left out, as in Python)"""
    def setUp(self):
        self.lib = libcra()
        if not self.lib: self.skipTest('no C compiler for libcra')

    def both(self, path, raw):
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop(cra.CRA_LIB_ENV, None)
            py = cra.unscramble(path, raw)
        with mock.patch.dict(os.environ, {cra.CRA_LIB_ENV: self.lib}):
            c = cra.unscramble(path, raw)
        return py, c

    def test_same_as_python(self):
        paths = {}
        for p in (f'a/f{i}.narc' for i in range(400)):
            paths.setdefault(cra.key(p) & 7, p)
        self.assertEqual(sorted(paths), list(range(8)))
        raw = bytes((i * 131 + 7 * (i >> 8)) & 0xff for i in range(16 * 300 + 5))   # a 5-byte tail
        for v, p in sorted(paths.items()):
            for n in (0, 16, 16 * 300 + 5):
                py, c = self.both(p, raw[:n])
                self.assertEqual(c, py, f'variant {v}, {n} bytes')
                self.assertIsInstance(c[0], bytes)

    def test_native_is_used(self):   # a DM_CRA_LIB that does not load is an Error, never a quiet fallback to Python
        with mock.patch.dict(os.environ, {cra.CRA_LIB_ENV: os.path.join(tempfile.gettempdir(), 'no-such-libcra.so')}):
            with self.assertRaises(cra.Error): cra.unscramble('a/b', bytes(16))

def narc(members):
    fat = b'BTAF' + struct.pack('<II', 12 + 8 * len(members), len(members)); data = b''
    for m in members:
        fat += struct.pack('<II', len(data), len(data) + len(m)); data += m + bytes(-len(m) & 15)
    fnt = b'BTNF' + struct.pack('<I', 8)
    img = b'GMIF' + struct.pack('<I', 8 + len(data)) + data
    return b'NARC\xfe\xff\0\0' + struct.pack('<IHH', 16 + len(fat) + len(fnt) + len(img), 16, 3) + fat + fnt + img


class Members(unittest.TestCase):
    def test_narc(self):
        self.assertEqual(cra.narc_members(narc([b'abc', b'', b'0123456789abcdefg'])), [b'abc', b'', b'0123456789abcdefg'])
        with self.assertRaises(cra.Error): cra.narc_members(b'SARC' + bytes(32))
        with self.assertRaises(cra.Error): cra.narc_members(narc([b'abc'])[:40])

    def test_kinds(self):
        text = b'BNSH\0\0\0\0 shaders shaders shaders shaders ' * 40
        lz4d = b'\x94\0\0\0' + struct.pack('<I', len(text)) + block(text)
        self.assertEqual(cra.undo(lz4d), text)
        z = cra.zstd_mod().compress(text)
        self.assertEqual(cra.undo(b'Z\0\0\0' + struct.pack('<I', len(text)) + z), text)
        raw = deflate(text)
        self.assertEqual(cra.undo(b'\x30' + struct.pack('>I', len(text)) + bytes(11) + raw), text)
        self.assertEqual(cra.undo(b'\x70' + struct.pack('>I', 3) + bytes(11) + b'abc'), b'abc')
        chunks = [lz4d, b'Z\0\0\0' + struct.pack('<I', len(text)) + z]
        body = b''.join(x + bytes(-len(x) & 15) for x in chunks)
        head = b'MMMM' + struct.pack('<II', 2 * len(text), 2) + b''.join(struct.pack('<I', len(x)) for x in chunks)
        self.assertEqual(cra.undo(head + bytes(-len(head) & 15) + body), text + text)
        self.assertEqual(cra.undo(b'FRES plain'), b'FRES plain')          # anything else is the member itself
        self.assertEqual(cra.undo(b'\x10not zlib, sixteen bytes or more'), b'\x10not zlib, sixteen bytes or more')

    def test_lz(self):
        # A flag byte holds 8 items from its high bit after negation (1 a match); a distance 0 ends. 'abcd', then 3 more at distance 4 (length in the low nibble), then the end
        flags = -0b00001100 & 0xff
        s = bytes([flags]) + b'abcd' + bytes([0x43, 0x00]) + bytes([0x00, 0x00])
        self.assertEqual(cra.lz_undo(b'\x50\0\0\0' + struct.pack('>I', 7) + s, 8), b'abcdabc')
        self.assertEqual(cra.undo(b'\x50\0\0\0' + struct.pack('>I', 7) + s), b'abcdabc')
        with self.assertRaises(cra.Error): cra.lz_undo(bytes([0x80]) + bytes([0x93, 0x00]), 0)   # before the start of the output
        # Length forms: low nibble 0 is the next byte + 16, low nibble 1 two bytes + 0x110
        s = bytes([flags]) + b'abcd' + bytes([0x40, 0x00, 0x05]) + bytes([0, 0])
        self.assertEqual(cra.lz_undo(s, 0), (b'abcd' * 7)[:4 + 21])
        s = bytes([flags]) + b'abcd' + bytes([0x41, 0x00, 0x05, 0x01]) + bytes([0, 0])
        self.assertEqual(len(cra.lz_undo(s, 0)), 4 + 5 + 0x11 + 0x100 + 0xff)
        # A flag byte 0 is 8 literals
        self.assertEqual(cra.lz_undo(bytes([0]) + b'12345678' + bytes([0x80]) + bytes([0, 0]), 0), b'12345678')


def nrr(hashes):   # a version 1 NRR (nro_collect.nrr_hashes)
    d = bytearray(0x4c0 + 8); d[:4] = b'NRR0'; d[5] = 1
    struct.pack_into('<II', d, 0x4c0, len(d), len(hashes))
    for h in hashes: d += h
    return bytes(d)


class RuntimeNros(unittest.TestCase):
    def dump(self, t, registered, decoded):
        """<t>/romfs with an NRR registering `registered`, <t>/exefs/main of a build boot_nro knows that decodes to `decoded`"""
        rom, exe = os.path.join(t, 'romfs'), os.path.join(t, 'exefs')
        os.makedirs(os.path.join(rom, '.nrr')); os.makedirs(exe)
        put(os.path.join(exe, 'main'), b'NSO0' + bytes(0x3c) + bytes.fromhex('ab' * 16) + bytes(0x10))
        put(os.path.join(rom, '.nrr', 'a.nrr'), nrr([hashlib.sha256(b).digest() for b in registered]))
        return rom, os.path.join(exe, 'main')

    def patched(self, decoded):
        return [mock.patch.dict(boot_nro.BUILDS, {'ab' * 16: ('test', 0, [])}),
                mock.patch.object(boot_nro, 'nros', lambda d, n: [(f'main part {i}', b) for i, b in enumerate(decoded)] if n == 'main' else [])]

    def run_with(self, patches, fn):
        for p in patches: p.start()
        try: return fn()
        finally:
            for p in reversed(patches): p.stop()

    def test_boot_stub_nro_without_dm_nro_dir(self):
        code, stray = Image([(0, 0, '', -1, 0, 0)]).bytes, b'not registered'
        with tempfile.TemporaryDirectory() as t, mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop('DM_NRO_DIR', None)
            rom, main = self.dump(t, [code], [code, stray])
            got = self.run_with(self.patched([code, stray]), lambda: shader_exefs.runtime_nros(rom, main))
        self.assertEqual([b for _, b in got], [code])   # registered only: the stray decode is not the game's

    def test_names_follow_the_collector(self):   # nro_collect.py names them nro<i> in hash order: the map's source column must be the desktop split's
        a, b = b'NRO first' + bytes(8), b'NRO second' + bytes(8)
        with tempfile.TemporaryDirectory() as t, mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop('DM_NRO_DIR', None)
            rom, main = self.dump(t, [a, b], [a, b])
            got = self.run_with(self.patched([a, b]), lambda: shader_exefs.runtime_nros(rom, main))
        order = sorted([a, b], key=lambda x: hashlib.sha256(x).digest())
        self.assertEqual(got, [('nro0.nro', order[0]), ('nro1.nro', order[1])])

    def test_no_nrr_no_nro(self):
        with tempfile.TemporaryDirectory() as t, mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop('DM_NRO_DIR', None)
            rom, main = self.dump(t, [], [b'x'])
            os.remove(os.path.join(rom, '.nrr', 'a.nrr'))
            self.assertEqual(self.run_with(self.patched([b'x']), lambda: shader_exefs.runtime_nros(rom, main)), [])

    def test_dm_nro_dir_wins(self):
        with tempfile.TemporaryDirectory() as t:
            rom, main = self.dump(t, [b'boot'], [b'boot'])
            d = os.path.join(t, 'collected'); os.makedirs(d)
            put(os.path.join(d, 'nro0.nro'), b'collected')
            with mock.patch.dict(os.environ, {'DM_NRO_DIR': d}):
                got = self.run_with(self.patched([b'boot']), lambda: shader_exefs.runtime_nros(rom, main))
        self.assertEqual(got, [('nro0.nro', b'collected')])

    def test_cra_table_from_the_given_nros(self):
        rows = [(0, 0, '', -1, 0, 0), (0, 0, 'shader/font/$', 0, 0x20, 0x100)]
        with tempfile.TemporaryDirectory() as t:
            arc = os.path.join(t, '42'); put(arc, shader_archives.CRA + bytes(0x400))
            with mock.patch.dict(os.environ, {}, clear=False):
                os.environ.pop('DM_NRO_DIR', None)
                jobs, arcs = shader_archives.cra_jobs([(arc, '42')], nros=[('main part 0', Image(rows).bytes)])
        self.assertEqual(arcs, {arc})
        self.assertEqual([e[1] for _, _, es in jobs for e in es], ['shader/font/font.narc'])

    def test_scan_jobs_passes_the_nros(self):   # the split's main reaches cra_jobs through scan_jobs
        rows = [(0, 0, '', -1, 0, 0), (0, 0, 'shader/font/$', 0, 0x20, 0x100)]
        with tempfile.TemporaryDirectory() as t:
            arc = os.path.join(t, '42'); put(arc, shader_archives.CRA + bytes(0x400))
            with mock.patch.dict(os.environ, {}, clear=False):
                os.environ.pop('DM_NRO_DIR', None)
                big, todo = scan_jobs.scan_jobs([(arc, '42')], nros=[('main part 0', Image(rows).bytes)])
        self.assertTrue(any(j[0] == arc for j in big), big)


if __name__ == '__main__':
    unittest.main()
