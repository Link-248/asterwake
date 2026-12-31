"""prepare/formats/nsp.py and prepare/formats/nsp_extract.py: the plaintext NSP NSP Box writes (PFS0 of unsigned NCAs), against NSPs built here by a small writer written from the
layout in nsp.py's header: a game snapshot, a game with a version, a DLC, the folder dump they extract to (read by gamedump.scan), and what is refused (an encrypted NCA,
a patch, a damaged NCA, a stray file, an existing folder). No game files needed."""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock
sys.path[:0] = [str(Path(__file__).resolve().parent)]   # other folders' tests import this one
import launcher_src

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'prepare/tests'), str(REPO / 'app/tests')]; import prepare  # noqa: F401 (its folders)
from encrypted_nsp_fixture import Fixture
import nsp
import nsp_extract
import nup
import gamedump
import romfs as romfs_tool

TID = 0x0400AAAA00002000
DLC = TID + 0x1001
NONE = 0xFFFFFFFF


def align(n, a): return (n + a - 1) // a * a


def npdm(tid):
    d = bytearray(0x100)
    d[:4] = b'META'
    struct.pack_into('<II', d, 0x70, 0x80, 0x20)
    d[0x80:0x84] = b'ACI0'
    struct.pack_into('<Q', d, 0x90, tid)
    return bytes(d)


def pfs0(entries):
    names = b''.join(n.encode() + b'\0' for n, _ in entries)
    names += bytes(align(0x10 + 0x18 * len(entries) + len(names), 0x10) - (0x10 + 0x18 * len(entries) + len(names)))
    hdr, body, name_off = bytearray(struct.pack('<4sIII', b'PFS0', len(entries), len(names), 0)), b'', 0
    for n, d in entries:
        hdr += struct.pack('<QQII', len(body), len(d), name_off, 0)
        name_off += len(n.encode()) + 1
        body += d + bytes(align(len(d), 0x10) - len(d))
    return bytes(hdr) + names + body


def romfs(tree):
    """tree: {path: bytes}; the console's tables (no hash buckets: one bucket, everything chained, which nsp.py ignores)"""
    dirs = {'': {'dirs': [], 'files': []}}
    for p in sorted(tree):
        parts = p.split('/')
        for i in range(len(parts) - 1):
            d = '/'.join(parts[:i + 1])
            if d not in dirs:
                dirs[d] = {'dirs': [], 'files': []}
                dirs['/'.join(parts[:i])]['dirs'].append(d)
        dirs['/'.join(parts[:-1])]['files'].append(p)
    order = ['']
    def walk(d):
        for c in sorted(dirs[d]['dirs']): order.append(c); walk(c)
    walk('')
    doff, off = {}, 0
    for d in order:
        doff[d] = off; off += 0x18 + align(len(d.rsplit('/', 1)[-1].encode()) if d else 0, 4)
    dt = bytearray(off)
    foff, fo, data, fpos = {}, 0, b'', {}
    for d in order:
        for f in dirs[d]['files']:
            foff[f] = fo; fo += 0x20 + align(len(f.rsplit('/', 1)[-1].encode()), 4)
    ft = bytearray(fo)
    for d in order:
        n = d.rsplit('/', 1)[-1].encode() if d else b''
        kids = sorted(dirs[d]['dirs']); files = dirs[d]['files']
        sib = NONE
        parent = d.rsplit('/', 1)[0] if '/' in d else ''
        sibs = sorted(dirs[parent]['dirs']) if d else []
        if d and sibs.index(d) + 1 < len(sibs): sib = doff[sibs[sibs.index(d) + 1]]
        struct.pack_into('<6I', dt, doff[d], doff[parent] if d else 0, sib, doff[kids[0]] if kids else NONE, foff[files[0]] if files else NONE, NONE, len(n))
        dt[doff[d] + 0x18:doff[d] + 0x18 + len(n)] = n
        for i, f in enumerate(files):
            n = f.rsplit('/', 1)[-1].encode()
            data += bytes(align(len(data), 0x10) - len(data)); fpos[f] = len(data)
            struct.pack_into('<IIQQII', ft, foff[f], doff[d], foff[files[i + 1]] if i + 1 < len(files) else NONE, len(data), len(tree[f]), NONE, len(n))
            ft[foff[f] + 0x20:foff[f] + 0x20 + len(n)] = n
            data += tree[f]
    dhb, fhb = struct.pack('<I', NONE), struct.pack('<I', NONE)
    dhpos = 0x50; dtpos = dhpos + len(dhb); fhpos = dtpos + len(dt); ftpos = fhpos + len(fhb); datap = align(ftpos + len(ft), 0x10)
    return struct.pack('<10Q', 0x50, dhpos, len(dhb), dtpos, len(dt), fhpos, len(fhb), ftpos, len(ft), datap) + dhb + bytes(dt) + fhb + bytes(ft) + bytes(datap - ftpos - len(ft)) + data


def section(kind, payload):
    """(FS header, body) of a PFS0 (kind 1) or RomFS (kind 0) section: the payload follows a fake hash area at 0x200"""
    fh = bytearray(0x200)
    if kind == 1:
        struct.pack_into('<HBBB', fh, 0, 2, 1, 2, 1)
        struct.pack_into('<IIQQQQ', fh, 0x28, 0x10000, 2, 0, 32, 0x200, len(payload))
    else:
        struct.pack_into('<HBBB', fh, 0, 2, 0, 3, 1)
        struct.pack_into('<4sIII', fh, 8, b'IVFC', 0x20000, 32, 7)
        for i in range(6): struct.pack_into('<QQII', fh, 0x18 + 24 * i, 0 if i < 5 else 0x200, 0x200 if i < 5 else len(payload), 14, 0)
    return bytes(fh), bytes(0x200) + payload + bytes(align(len(payload), 0x200) - len(payload))


def nca(secs, tid, ctype):
    hdr = bytearray(0xC00)
    hdr[0x200:0x204] = b'NCA3'
    hdr[0x204:0x206] = bytes([0, ctype])
    struct.pack_into('<Q', hdr, 0x210, tid)
    body, off = b'', 0xC00
    for i, (fh, b) in enumerate(secs):
        struct.pack_into('<IIII', hdr, 0x240 + 16 * i, off // 512, (off + len(b)) // 512, 0, 0)
        hdr[0x400 + 0x200 * i:0x600 + 0x200 * i] = fh
        body += b; off += len(b)
    struct.pack_into('<Q', hdr, 0x208, off)
    return bytes(hdr) + body


def cnmt(tid, version, typ, records, extended=b''):   # records: (SHA-256, content, type[, program index])
    h = bytearray(0x20)
    struct.pack_into('<QIBBHHH', h, 0, tid, version, typ, 0, len(extended), len(records), 0)
    body = bytes(h) + extended + b''.join(d + d[:16] + len(n).to_bytes(5, 'little') + bytes([0, t, *(index or [0])]) for d, n, t, *index in records)
    return body + hashlib.sha256(body).digest()


def build(kind, tid, version, game=None, extra=None, patch=False, wrong_id=False, encode=None, programs=None):
    """An NSP: kind 'game' (Program + Control NCAs) or 'dlc' (a Data NCA); returns its bytes. programs: the game's other programs, {index: its RomFS files}"""
    ents, recs = [], []
    def add(blob, t, index=0):
        if encode: blob = encode(blob)
        d = hashlib.sha256(blob).digest()
        ents.append((d[:16].hex() + '.nca', blob)); recs.append((d, blob, t, index))
    if kind == 'game':
        ex = {'main': b'NSO0' + bytes(60), 'main.npdm': npdm(tid)}
        add(nca([section(1, pfs0(sorted(ex.items()))), section(0, romfs(game))], tid, 0), 1)
        control = bytearray(0x4000)
        for offset, value in [(0, b'Example Game'), (0x200, b'Example Publisher'), (0x3060, b'2.0.7'), (0x302C, struct.pack('<I', 0x10005))]:
            control[offset:offset + len(value)] = value
        files = {'control.nacp': control, 'icon_AmericanEnglish.dat': b'\xff\xd8\xff\xe0fixture\xff\xd9'}
        add(nca([section(0, romfs(files))], tid, 2), 3)
        for index, tree in (programs or {}).items():
            code = {'main': b'NSO0' + bytes([index]) * 60, 'main.npdm': npdm(tid + index)}
            add(nca([section(1, pfs0(sorted(code.items()))), section(0, romfs(tree))], tid + index, 0), 1, index)
        typ, ext = 0x80, struct.pack('<QII', tid + 0x800, 0, 0)
    else:
        add(nca([section(0, romfs(game))], tid + (1 if wrong_id else 0), 4), 2)
        typ, ext = 0x82, struct.pack('<QI', TID, 131072) + bytes(4)   # the game's version it asks for
    c = cnmt(tid, version, 0x81 if patch else typ, recs, ext)
    name = f'{"Application" if kind == "game" else "AddOnContent"}_{tid:016x}.cnmt'
    meta = nca([section(1, pfs0([(name, c)]))], tid, 1)
    if encode: meta = encode(meta)
    ents.append((hashlib.sha256(meta).digest()[:16].hex() + '.cnmt.nca', meta))
    ents += extra or []
    return pfs0(ents)


GAME0 = {'a.bin': b'hello' * 1000, 'sub/b.bin': b'', 'sub/deep/c.bin': bytes(range(256)), 'z.txt': b'z'}
GAME1 = dict(GAME0, **{'new.bin': b'new' * 40})
PROGRAMS = {1: {'menu.bin': b'program 1'}, 2: {'game/two.bin': b'program 2' * 300, 'e': b''}}
DLCT = {'dlc.bin': b'dlc data' * 500, 'x/y.bin': b'1'}


class Base(unittest.TestCase):
    def setUp(self):
        self.t = tempfile.TemporaryDirectory()
        self.dir = Path(self.t.name)
    def tearDown(self): self.t.cleanup()
    def nup_split(self, name):   # the same game as three .nup files of their own: the base, an update (a whole game of that version) and the DLC
        d = self.dir / name
        d.mkdir()
        for out, tid, ver, data in (('game', TID, 0, GAME0), ('update', TID, 131072, GAME1), ('dlc', DLC, 0, DLCT)):
            src = self.dir / f'{name}-{out}-dump'
            nsp_extract.extract(self.write(f'{name}-{out}.nsp', build('dlc' if out == 'dlc' else 'game', tid, ver, data)), src, say=lambda *a: None)
            subprocess.run([sys.executable, str(REPO / 'prepare/formats/nup_pack.py'), str(src), str(d / f'{out}.nup'), '--raw'], check=True, capture_output=True, text=True)
        return d

    def nup_beside(self, name):   # a .nup of the base (nup_pack.py of the folder nsp_extract.py unpacks GAME0 to), the DLC and an update as NSPs beside it
        d = self.dir / name
        d.mkdir()
        nsp_extract.extract(self.write('b.nsp', build('game', TID, 0, GAME0)), self.dir / (name + '-dump'), say=lambda *a: None)
        subprocess.run([sys.executable, str(REPO / 'prepare/formats/nup_pack.py'), str(self.dir / (name + '-dump')), str(d / 'game.nup'), '--raw'], check=True, capture_output=True, text=True)
        (d / 'update.nsp').write_bytes(build('game', TID, 131072, GAME1))
        (d / 'dlc.nsp').write_bytes(build('dlc', DLC, 0, DLCT))
        return d
    def write(self, name, data):
        p = self.dir / name
        p.write_bytes(data)
        return p


class Read(Base):
    def test_game(self):
        with nsp.open_nsp(self.write('g.nsp', build('game', TID, 0, GAME0)), verify=True) as n:
            (p,) = n.packages
            self.assertEqual((p.kind, p.id, p.version), (nsp.APPLICATION, TID, 0))
            self.assertEqual(sorted(p.files), sorted(['exefs/main', 'exefs/main.npdm', 'control/control.nacp', 'control/icon_AmericanEnglish.dat'] + ['romfs/' + k for k in GAME0]))
            for k, v in GAME0.items():
                off, size = p.files['romfs/' + k]
                self.assertEqual(bytes(n.read(off, size)), v)

    def test_dlc(self):
        with nsp.open_nsp(self.write('d.nsp', build('dlc', DLC, 0, DLCT)), verify=True) as n:
            (p,) = n.packages
            self.assertEqual((p.kind, p.id), (nsp.ADDON, DLC))
            self.assertEqual(sorted(p.files), ['romfs/dlc.bin', 'romfs/x/y.bin'])


class Programs(Base):
    """An application with more than one program: each reads as a package of its own, program 0 as the game, whatever the version"""
    def test_every_program_reads(self):
        for version, game in ((0, 'base'), (131072, 'update/131072')):
            with self.subTest(version=version):
                n = nup.open_nup(self.write(f'g{version}.nsp', build('game', TID, version, GAME0, programs=PROGRAMS)))
                self.assertEqual([(p.selector, p.title_id, p.version) for p in n.packages],
                                 [(game, TID, version), ('program/1', TID + 1, version), ('program/2', TID + 2, version)])
                self.assertEqual(n.read(n.node('program/2/romfs/game/two.bin')), PROGRAMS[2]['game/two.bin'])
                self.assertEqual(n.read(n.node('program/1/exefs/main.npdm')), npdm(TID + 1))
                self.assertEqual([c for c, _ in n.children('program')], ['1', '2'])
                app, vers, _ = gamedump.scan(n.path)
                self.assertEqual((app, list(vers)), (TID, [version] if version else []))
                found, folder = gamedump.program_dir(Path(n.path), 2)
                self.assertEqual((found, (folder / 'romfs/e').read_bytes()), (version, b''))
                self.assertIsNone(gamedump.program_dir(Path(n.path), 3))

    def test_program_of_another_title_refused(self):
        raw = bytearray(build('game', TID, 0, GAME0, programs={1: GAME0}))
        at = raw.index(struct.pack('<Q', TID + 1), raw.index(b'NCA3'))
        raw[at:at + 8] = struct.pack('<Q', TID + 0x2001)
        with self.assertRaisesRegex(nsp.Error, 'program ID'): nsp.open_nsp(self.write('x.nsp', bytes(raw)))


class Refused(Base):
    def refused(self, data, text, verify=True):
        with self.assertRaisesRegex(nsp.Error, text): nsp.open_nsp(self.write('x.nsp', data), verify=verify).close()

    def test_encrypted_nca(self):
        raw = bytearray(build('game', TID, 0, GAME0))
        at = bytes(raw).find(b'NCA3')
        raw[at:at + 4] = b'\x01\x02\x03\x04'
        self.refused(bytes(raw), 'encrypted|plain|name', verify=False)

    def test_patch_record(self): self.refused(build('game', TID, 0, GAME0, patch=True), 'Patch|record')
    def test_damaged_nca(self):
        raw = bytearray(build('game', TID, 0, GAME0))
        raw[raw.index(b'hello' * 10)] ^= 1
        self.refused(bytes(raw), 'does not match')
    def test_damaged_passes_without_verify(self):
        raw = bytearray(build('game', TID, 0, GAME0))
        raw[raw.index(b'hello' * 10)] ^= 1
        nsp.open_nsp(self.write('x.nsp', bytes(raw)), verify=False).close()
    def test_stray_file(self): self.refused(build('game', TID, 0, GAME0, extra=[('a' * 32 + '.nca', bytes(0xC00))]), 'no record names|encrypted|plain|name')
    def test_ticket(self): self.refused(build('game', TID, 0, GAME0, extra=[('x.tik', b'1')]), 'not NCAs')
    def test_wrong_program_id(self): self.refused(build('dlc', DLC, 0, DLCT, wrong_id=True), 'program ID')
    def test_not_pfs0(self): self.refused(bytes(0x400), 'PFS0')
    def test_truncated(self): self.refused(build('game', TID, 0, GAME0)[:200], 'outside|cut off|missing')


class Extract(Base):
    def run_extract(self, *nsps, out=None, **kw):
        out = out or self.dir / 'dump'
        for p in nsps: nsp_extract.extract(p, out, say=lambda *a: None, **kw)
        return out

    def test_versioned_game_and_dlc_make_a_dump(self):
        out = self.run_extract(self.write('g.nsp', build('game', TID, 131072, GAME1)), self.write('d.nsp', build('dlc', DLC, 0, DLCT)))
        v = out / 'updates/131072'
        for k, val in GAME1.items(): self.assertEqual((v / 'romfs' / k).read_bytes(), val)
        self.assertEqual((v / 'exefs/main.npdm').read_bytes(), npdm(TID))
        self.assertTrue((v / 'control/control.nacp').is_file() and any((v / 'meta').glob('*.cnmt')))
        self.assertEqual((out / f'dlc/{DLC:016X}/0/romfs/x/y.bin').read_bytes(), b'1')
        app, vers, dlc = gamedump.scan(out)   # the tools read it as any flattened dump
        self.assertEqual(app, TID)
        self.assertEqual(list(vers), [131072])
        self.assertEqual(list(dlc), [DLC])

    def test_version_zero_is_base(self):
        out = self.run_extract(self.write('g.nsp', build('game', TID, 0, GAME0)))
        self.assertEqual((out / 'base/romfs/a.bin').read_bytes(), GAME0['a.bin'])
        self.assertEqual(gamedump.scan(out)[0], TID)

    def test_existing_folder_kept(self):
        p = self.write('g.nsp', build('game', TID, 0, GAME0))
        out = self.run_extract(p)
        (out / 'base/romfs/a.bin').write_bytes(b'mine')
        with self.assertRaisesRegex(nsp_extract.Error, 'exists already'): self.run_extract(p, out=out)
        self.assertEqual((out / 'base/romfs/a.bin').read_bytes(), b'mine')

    def test_linked_output(self):
        dest = self.dir / 'dump'
        dest.mkdir()
        other = self.dir / 'other'
        other.mkdir()
        p = self.write('g.nsp', build('game', TID, 131072, GAME1))
        try: (dest / 'updates').symlink_to(other, target_is_directory=True)
        except OSError: self.skipTest('no directory links')
        for root in (dest, dest / 'updates'):
            with self.subTest(root=root), self.assertRaisesRegex(nsp_extract.Error, 'link'):
                self.run_extract(p, out=root)
        self.assertFalse(list(other.iterdir()))

    def test_old_partial(self):
        dest = self.dir / 'dump'
        old = dest / 'base.partial'
        old.mkdir(parents=True)
        (old / 'keep').write_bytes(b'earlier copy')
        self.run_extract(self.write('base.nsp', build('game', TID, 0, GAME0)))
        self.assertEqual((old / 'keep').read_bytes(), b'earlier copy')

    def test_all_programs_fit_before_writing(self):
        p = self.write('g.nsp', build('game', TID, 0, GAME0, programs=PROGRAMS))
        with nsp.open_nsp(p) as n:
            first = sum(size for _, size in n.packages[0].files.values())
        with mock.patch('shutil.disk_usage') as space:
            space.return_value.free = first + (64 << 20)
            with self.assertRaisesRegex(nsp_extract.Error, 'GiB free'): self.run_extract(p)
        self.assertFalse(any((self.dir / 'dump').rglob('*')))

    def test_copy_stopped_between_programs(self):
        p = self.write('g.nsp', build('game', TID, 0, GAME0, programs=PROGRAMS))
        copy = nsp.Nsp.copy_to
        def interrupted(n, off, size, file):
            if (off, size) in n.packages[1].files.values(): raise OSError('copy interrupted')
            copy(n, off, size, file)
        with mock.patch.object(nsp.Nsp, 'copy_to', interrupted), self.assertRaisesRegex(OSError, 'copy interrupted'):
            self.run_extract(p)
        self.assertFalse(any((self.dir / 'dump').rglob('*')))
        out = self.run_extract(p)
        self.assertEqual((out / 'base/program2/romfs/game/two.bin').read_bytes(), PROGRAMS[2]['game/two.bin'])

    def test_damaged_leaves_nothing(self):
        raw = bytearray(build('game', TID, 0, GAME0))
        raw[raw.index(b'hello' * 10)] ^= 1
        with self.assertRaises(nsp.Error): self.run_extract(self.write('g.nsp', bytes(raw)))
        self.assertFalse(any((self.dir / 'dump').rglob('*')))

    def test_cli(self):
        p = self.write('g.nsp', build('game', TID, 0, GAME0))
        self.assertEqual(nsp_extract.main([str(p), '--out', str(self.dir / 'o')]), 0)
        self.assertTrue((self.dir / 'o/base/exefs/main').is_file())
        self.assertEqual(nsp_extract.main([str(p), '--out', str(self.dir / 'o')]), 1)


class InPlace(Base):
    """An NSP read where it is, as a NUP file (nup.py's synthetic TOC): paths `<file>.nsp:update/<version>/romfs/...`, romfs.py, gamedump.scan, the descriptor"""
    def setUp(self):
        super().setUp()
        self.g = self.write('game.nsp', build('game', TID, 131072, GAME1))
        self.d = self.write('dlc.nsp', build('dlc', DLC, 0, DLCT))

    def test_packages_and_files(self):
        n = nup.open_nup(self.g)
        self.assertEqual([(p.selector, p.title_id, p.version) for p in n.packages], [('update/131072', TID, 131072)])
        for k, v in GAME1.items():
            self.assertEqual(n.read(n.node(f'update/131072/romfs/{k}')), v)
        self.assertEqual(n.read(n.node('update/131072/exefs/main.npdm')), npdm(TID))
        self.assertEqual(sorted(x for x, _ in n.children(n.node('update/131072/exefs'))), ['main', 'main.npdm'])
        self.assertEqual(nup.default_romfs(self.g), f'{self.g}:update/131072/romfs')

    def test_version_zero_is_base(self):
        g0 = self.write('g0.nsp', build('game', TID, 0, GAME0))
        self.assertEqual([(p.selector, p.flags) for p in nup.open_nup(g0).packages], [('base', 0)])

    def test_romfs_view(self):
        p = romfs_tool.Path(f'{self.g}:update/131072/romfs')
        self.assertEqual((p / 'sub/deep/c.bin').read_bytes(), GAME1['sub/deep/c.bin'])
        self.assertEqual(sorted(c.name for c in p.iterdir()), sorted({k.split('/')[0] for k in GAME1}))

    def test_scan_with_dlc_beside(self):
        app, vers, dlc = gamedump.scan(self.g)
        self.assertEqual(app, TID)
        self.assertEqual(list(vers), [131072])
        self.assertEqual(list(dlc), [DLC])
        self.assertEqual((dlc[DLC] / 'x/y.bin').read_bytes(), b'1')

    def test_other_version_beside_is_found(self):
        self.write('other.nsp', build('game', TID, 196608, GAME0))
        app, vers, dlc = gamedump.scan(self.g)
        self.assertEqual(sorted(vers), [131072, 196608])
        self.assertTrue(str(vers[196608]).endswith('other.nsp:update/196608'))

    def test_imported_update_of_a_game_elsewhere_is_found(self):
        with tempfile.TemporaryDirectory() as t:
            (Path(t) / 'other.nsp').write_bytes(build('game', TID, 196608, GAME0))
            with mock.patch.dict(os.environ, DM_NUP_IMPORTS=t):
                self.assertEqual(sorted(gamedump.scan(self.g)[1]), [131072, 196608])

    def test_nup_scan_with_nup_beside(self):
        d = self.nup_split('nn')
        app, vers, dlc = gamedump.scan(d / 'game.nup')
        self.assertEqual(app, TID)
        self.assertEqual(list(vers), [131072])
        self.assertTrue(str(vers[131072]).endswith('update.nup:update/131072'))
        self.assertEqual(list(dlc), [DLC])
        self.assertEqual((dlc[DLC] / 'x/y.bin').read_bytes(), b'1')

    def test_nup_scan_with_nsp_beside(self):
        d = self.nup_beside('nb')
        app, vers, dlc = gamedump.scan(d / 'game.nup')
        self.assertEqual(app, TID)
        self.assertEqual(list(vers), [131072])
        self.assertTrue(str(vers[131072]).endswith('update.nsp:update/131072'))
        self.assertEqual(list(dlc), [DLC])
        self.assertEqual((dlc[DLC] / 'x/y.bin').read_bytes(), b'1')

    def test_descriptor(self):
        import os
        fd = os.open(self.g, os.O_RDONLY)
        try:
            with mock.patch.dict(os.environ, {'DM_NUP_FD': f'{fd}:{self.dir / "stand-in.nsp"}'}):
                n = nup.open_nup(self.dir / 'stand-in.nsp')
                self.assertEqual(n.read(n.node('update/131072/romfs/a.bin')), GAME1['a.bin'])
        finally: os.close(fd)

    def test_damaged_header_refused(self):
        raw = bytearray(build('game', TID, 131072, GAME1))
        raw[raw.index(b'NCA3')] = 0x58   # not an NCA3 magic
        with self.assertRaises(nup.Error): nup.open_nup(self.write('bad.nsp', bytes(raw)))


@unittest.skipUnless(shutil.which('clang') and shutil.which('make'), 'no C compiler')
class Host(Base):
    """The C host's reader (runtime/files/nsp_toc.h through nup_image.h) mounts an NSP's RomFS as the folder nsp_extract.py unpacks it to: runtime/tests t_nup_dump reads every
    file through hle_fs.c and compares it with the folder's (a second reader of the NSP, written separately)"""
    def test_every_file_equal(self):
        tests = REPO / 'runtime/tests'
        subprocess.run(['make', '-C', str(tests), 'GAME=040074A01BF12000', 'build/t_nup_dump'], check=True, capture_output=True, text=True)
        big = dict(GAME1, **{'big.bin': bytes(range(251)) * 9000, 'sub/more/e.bin': b'e' * 33})
        g = self.write('game.nsp', build('game', TID, 131072, big))
        out = self.dir / 'dump'
        nsp_extract.extract(g, out, say=lambda *a: None)
        r = subprocess.run([str(tests / 'build/t_nup_dump'), f'{g}:update/131072', str(out / 'updates/131072/romfs')], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('every file matches', r.stdout)
        p = self.write('programs.nsp', build('game', TID, 196608, big, programs=PROGRAMS))
        nsp_extract.extract(p, out, say=lambda *a: None)
        for selector, folder in (('update/196608', 'romfs'), ('program/1', 'program1/romfs'), ('program/2', 'program2/romfs')):
            r = subprocess.run([str(tests / 'build/t_nup_dump'), f'{p}:{selector}', str(out / 'updates/196608' / folder)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        d = self.write('dlc.nsp', build('dlc', DLC, 0, DLCT))
        nsp_extract.extract(d, out, say=lambda *a: None)
        r = subprocess.run([str(tests / 'build/t_nup_dump'), f'{d}:addon/{DLC:016x}', str(out / f'dlc/{DLC:016X}/0/romfs')], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        r = subprocess.run([str(tests / 'build/t_nup_dump'), f'{d}:aoc/{DLC & 0xFFF}', str(out / f'dlc/{DLC:016X}/0/romfs')], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        many = self.write('many.nsp', build('game', TID, 0, GAME0, programs={i: {'x': bytes([i])} for i in range(1, 65)}))
        nsp_extract.extract(many, out, say=lambda *a: None)
        r = subprocess.run([str(tests / 'build/t_nup_dump'), f'{many}:program/64', str(out / 'base/program64/romfs')], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('every file matches', r.stdout)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class Launcher(Base):
    """The launcher's reader (Nup with Nsp, app/src/jvmtest NspJvmTest) reads each package of an NSP as nsp_extract.py unpacks it"""
    STUB = """package dev.nxnative.android;
public final class BuildConfig {
    public static final String NX_FPS_PLANS = "";
    public static final String NX_PROFILES = "040074A01BF12000\\tDonkey Kong Bananza\\t22852\\tabcdef012345\\t458752 main=aa";
    public static final String NX_DMSH_VK_CHAIN = "6607c8d19abc";
    public static final String NX_DMSH_VK_ABI = "01b52a48538b";
}
"""
    def compile_launcher(self):
        src = launcher_src.APP / 'main/java/dev/nxnative/android'
        (self.dir / 'BuildConfig.java').write_text(self.STUB)
        subprocess.run(['javac', '-d', str(self.dir / 'classes')] + [str(src / f'{c}.java') for c in ('Nup', 'Npdm', 'Nsp', 'Pace', 'NspCrypto', 'NspDump', 'ImportLine', 'Ncz', 'NcaSections', 'Nacp', 'Zstd', 'Pack', 'DumpLayout', 'BuildCheck', 'RomfsCheck', 'Frontend', 'Profile', 'VersionExtras', 'Streams', 'ShaderLibs', 'ShaderFailures', 'PickedPath', 'CopyPlan', 'PackFind', 'Words', 'GameInput', 'PageFiles')]
                       + [str(launcher_src.APP / 'jvmtest/java/dev/nxnative/android/NspJvmTest.java'), str(self.dir / 'BuildConfig.java')], check=True, capture_output=True, text=True)

    def test_validate_imported_keys(self):
        self.compile_launcher()
        fixture = Fixture()
        valid = fixture.keys().encode()
        keys = self.write('synthetic.keys', valid)
        args = ['java', '-cp', str(self.dir / 'classes'), 'dev.nxnative.android.NspJvmTest', 'validate-keys', str(keys)]
        subprocess.run(args, check=True)
        for contents, reason in [(fixture.keys(omit='header_key').encode(), 'missing header_key'),
                                 (b'header_key = invalid', 'Invalid length'),
                                 (valid + b'\n' * (1024 * 1024), 'exceeds 1 MiB')]:
            with self.subTest(reason=reason):
                keys.write_bytes(contents)
                result = subprocess.run(args, capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(reason, result.stderr)

    @unittest.skipUnless(shutil.which('openssl'), 'no OpenSSL for independent ciphertext fixtures')
    def test_decrypt(self):
        self.compile_launcher()
        fixture = Fixture()
        keys = self.write('synthetic.keys', fixture.keys().encode())
        java = ['java', '-cp', str(self.dir / 'classes'), 'dev.nxnative.android.NspJvmTest']
        for kind, tid, data, selector in [('game', TID, GAME0, 'base'), ('dlc', DLC, DLCT, f'addon/{DLC:016x}')]:
            with self.subTest(kind=kind):
                extra = [fixture.ticket(tid)] if kind == 'dlc' else []
                raw = build(kind, tid, 0, data, extra=extra, encode=fixture.encrypt)
                source = self.write(kind + '.nsp', raw)
                output = self.dir / (kind + '.nup')
                args = java + ['decrypt', str(source), str(keys), str(output)]
                needed = 'titlekek_00' if kind == 'dlc' else 'key_area_key_application_00'
                for mode, keydata, message in [('wrong', fixture.keys(wrong=True), 'header_key'),
                                               ('missing', fixture.keys(omit=needed), needed),
                                               ('stop', fixture.keys(), 'stopped')]:
                    keys.write_text(keydata)
                    result = subprocess.run(args + [mode], capture_output=True, text=True)
                    self.assertNotEqual(result.returncode, 0, mode)
                    self.assertIn(message, result.stderr, result.stderr)
                    self.assertFalse(output.exists(), mode)
                # Alter a payload byte without disturbing the filesystem tables or CNMT.
                count, strings = struct.unpack_from('<II', raw, 4)
                size, = struct.unpack_from('<Q', raw, 0x18)
                damaged = bytearray(raw)
                damaged[0x10 + 24 * count + strings + size - 1] ^= 1
                source.write_bytes(damaged)
                result = subprocess.run(args + ['run'], capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('SHA-256', result.stderr, result.stderr)
                self.assertFalse(output.exists())
                source.write_bytes(raw)
                subprocess.run(args + ['run'], check=True)
                package = nup.open_nup(output)
                for name, value in data.items():
                    self.assertEqual(package.read(package.node(f'{selector}/romfs/{name}')), value)
                # Compare Java's view against the plaintext tree extracted by the independent Python reader.
                plain = self.write('plain.nsp', build(kind, tid, 0, data))
                folder = self.dir / 'expected'
                nsp_extract.extract(plain, folder, say=lambda *a: None)
                tree = folder / ('base' if kind == 'game' else f'dlc/{DLC:016X}/0')
                subprocess.run(java + [str(output), selector, str(tree), f'{tid:016X}' if kind == 'game' else '-'], check=True)
                if kind == 'game':
                    for game in (output, plain):   # the converted game, and a plain NSP played as it is
                        subprocess.run(java + ['metadata', str(game), str(tree / 'control/icon_AmericanEnglish.dat')], check=True)
                    # A plain NSP with a damaged Control NCA has no name or icon, and still opens and plays.
                    broken = bytearray(plain.read_bytes())
                    control, = [i for i in range(0, len(broken), 16) if broken[i + 0x200:i + 0x204] == b'NCA3' and broken[i + 0x205] == 2]
                    broken[control + 0x400:control + 0xc00] = b'\xff' * 0x800
                    plain.write_bytes(broken)
                    subprocess.run(java + [str(plain), selector, str(tree), f'{tid:016X}'], check=True)
                    self.assertNotEqual(subprocess.run(java + ['metadata', str(plain), str(tree / 'control/icon_AmericanEnglish.dat')], capture_output=True).returncode, 0)

    @unittest.skipUnless(shutil.which('openssl'), 'no OpenSSL for independent ciphertext fixtures')
    def test_decrypt_sections_out_of_disk_order(self):
        self.compile_launcher()
        fixture = Fixture()
        keys = self.write('synthetic.keys', fixture.keys().encode())
        java = ['java', '-cp', str(self.dir / 'classes'), 'dev.nxnative.android.NspJvmTest']

        def encode(blob):
            if blob[0x205] == 0:  # Program: leave ExeFS in slot 0 and RomFS in slot 1.
                start, middle = struct.unpack_from('<II', blob, 0x240)
                end, = struct.unpack_from('<I', blob, 0x254)
                new_middle = start + end - middle
                reordered = bytearray(blob[:start * 512] + blob[middle * 512:end * 512] + blob[start * 512:middle * 512])
                struct.pack_into('<II', reordered, 0x240, new_middle - int(overlap), end)
                struct.pack_into('<II', reordered, 0x250, start, new_middle)
                blob = reordered
            return fixture.encrypt(blob)

        for overlap in (False, True):
            with self.subTest(overlap=overlap):
                source = self.write('reordered.nsp', build('game', TID, 0, GAME0, encode=encode))
                output = self.dir / ('overlap.nup' if overlap else 'reordered.nup')
                result = subprocess.run(java + ['decrypt', str(source), str(keys), str(output), 'run'], capture_output=True, text=True)
                if overlap:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn('overlapping NCA sections', result.stderr)
                    self.assertFalse(output.exists())
                else:
                    self.assertEqual(result.returncode, 0, result.stderr)
                    package = nup.open_nup(output)
                    self.assertEqual(package.read(package.node('base/exefs/main')), b'NSO0' + bytes(60))
                    self.assertEqual(package.read(package.node('base/romfs/a.bin')), GAME0['a.bin'])

    def test_packages(self):
        self.compile_launcher()
        out = self.dir / 'dump'
        big = dict(GAME1, **{'big.bin': bytes(range(251)) * 9000, 'sub/more/e.bin': b'e' * 33})
        g = self.write('game.nsp', build('game', TID, 131072, big))
        d = self.write('dlc.nsp', build('dlc', DLC, 0, DLCT))
        g0 = self.write('base.nsp', build('game', TID, 0, GAME0))
        m = self.write('programs.nsp', build('game', TID, 196608, GAME1, programs=PROGRAMS))
        nsp_extract.extract(m, out, say=lambda *a: None)
        for f in (g, d, g0): nsp_extract.extract(f, out, say=lambda *a: None) if f != g0 else nsp_extract.extract(f, self.dir / 'dump0', say=lambda *a: None)
        for nspf, sel, folder, pid in ((g, 'update/131072', out / 'updates/131072', f'{TID:016X}'), (g0, 'base', self.dir / 'dump0/base', f'{TID:016X}'),
                                       (m, 'update/196608', out / 'updates/196608', f'{TID:016X}'), (m, 'program/2', out / 'updates/196608/program2', f'{TID:016X}'),
                                       (d, f'addon/{DLC:016x}', out / f'dlc/{DLC:016X}/0', '-')):
            r = subprocess.run(['java', '-cp', str(self.dir / 'classes'), 'dev.nxnative.android.NspJvmTest', str(nspf), sel, str(folder), pid], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith('ok '), r.stdout)
        beside = self.dir / 'beside'
        beside.mkdir()
        (beside / 'newer.nsp').write_bytes(build('game', TID, 196608, GAME1))
        (beside / 'older.nsp').write_bytes(build('game', TID, 131072, GAME0))
        (beside / 'any name.nsp').write_bytes(build('dlc', DLC, 0, DLCT))
        nb = self.nup_beside('nupbeside')
        r = subprocess.run(['java', '-cp', str(self.dir / 'classes'), 'dev.nxnative.android.NspJvmTest', 'nupbeside', str(nb), 'game.nup', 'update.nsp', 'dlc.nsp'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        nn = self.nup_split('nupnup')
        r = subprocess.run(['java', '-cp', str(self.dir / 'classes'), 'dev.nxnative.android.NspJvmTest', 'nupbeside', str(nn), 'game.nup', 'update.nup', 'dlc.nup'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        bad = self.dir / 'bad'
        bad.mkdir()
        raw = bytearray(build('game', TID, 0, GAME0))
        at = bytes(raw).find(b'NCA3')
        raw[at:at + 4] = b'\x01\x02\x03\x04'
        (bad / 'encrypted.nsp').write_bytes(bytes(raw))
        (bad / 'cut.nsp').write_bytes(build('game', TID, 0, GAME0)[:400])
        (bad / 'junk.nsp').write_bytes(b'not an nsp' * 40)
        (bad / 'nometa.nsp').write_bytes(pfs0([('readme.txt', b'hello' * 40)]))
        (bad / 'dlc.nsp').write_bytes(build('dlc', DLC, 0, DLCT))
        r = subprocess.run(['java', '-cp', str(self.dir / 'classes'), 'dev.nxnative.android.NspJvmTest', 'refused'] + [str(bad / f) for f in ('encrypted.nsp', 'cut.nsp', 'junk.nsp', 'nometa.nsp', 'dlc.nsp')],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        r = subprocess.run(['java', '-cp', str(self.dir / 'classes'), 'dev.nxnative.android.NspJvmTest', 'beside', str(beside), 'newer.nsp', 'older.nsp', 'any name.nsp'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
