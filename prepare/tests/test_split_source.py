"""Synthetic two-volume, nested RomFS and staged module preparation."""
import contextlib
import errno
import hashlib
import io
import json
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile
import zlib

from prepare.tests.test_android_discovery import REPO, TITLE, module
from app.tests.test_nsp import romfs as make_romfs
from prepare.tests.split_samples import nvn2, zstd
import bundle_members, decomp, kpka, scan_files, scan_windows, shader_capcom, shader_generic, shader_program, split_config
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import romfs
import nso
import split_romfs
import split_source
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

APP = f'{TITLE:016X}'
PAK = 're_chunk_000.pak'


def whole(name):
    raw = module(name, exports=('entry',))
    raw[84:96] = bytes(12)
    struct.pack_into('<I', raw, 12, 0x38)
    struct.pack_into('<I', raw, 60, 0xd000)
    struct.pack_into('<4I', raw, 0x90, 0x400, 7, 0x200, 48)
    struct.pack_into('<II', raw, 0x128, 0x3000-0x20, 0x4000-0x20)
    struct.pack_into('<III4s20s', raw, 0x1900, 4, 20, 3, b'GNU\0', raw[64:84])
    if name == 'sdk':  # MOD0 can live in read-only data, with a negative dynamic offset.
        struct.pack_into('<I', raw, 260, 0x1600)
        struct.pack_into('<4s3i', raw, 0x1700, b'MOD0', -0x600, 0x1a00, 0x2a00)
    for i in range(3):
        start = 256 + i * 4096
        raw[160+i*32:192+i*32] = hashlib.sha256(raw[start:start+4096]).digest()
    return raw


def sdf(tag):
    ctl, code = nvn2('cs', tag)
    pos = 0x18 + 0x110
    header = bytearray(pos + 0x58)
    struct.pack_into('<4sHH', header, 0, b'SDF\0', 1, 1)
    struct.pack_into('<Q', header, 0x18 + 0x10 + 5*8, pos)
    struct.pack_into('<II', header, pos+8, len(ctl), len(code))
    return bytes(header) + ctl + code


def pak(tag, key, codec=0):
    data = sdf(tag)
    payload = (data, zlib.compress(data, wbits=-15), zstd.compress(data))[codec]
    return struct.pack('<4sBBHIIQqqqqq', b'KPKA', 4, 2, 0, 1, 0, key, 64, len(payload), len(data), codec, 0) + payload


class Source(unittest.TestCase):
    def setUp(self):
        self.enterContext(mock.patch.object(split_config, 'COMMON', None))   # no Unity table in this source, even after another test ran split_tables
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.exe = self.root / 'stage/exefs'
        self.exe.mkdir(parents=True)
        self.first = self.root / 'sample.ZIP.001'
        self.last = self.first.with_suffix('.002')
        self.virtual = romfs.Path(self.first / 'romfs')
        self.index = self.exe.parent / 'index.json'
        self.out = self.root / 'out'
        self.profile = self.root / 'games' / APP / 'game.tsv'
        self.profile.parent.mkdir(parents=True)
        self.enterContext(mock.patch.dict(os.environ, DM_GAME=APP, DM_GAMES_DIR=str(self.root / 'games'),
                                          DM_PACKER_COMMIT='fixture', DM_REWRITE_J='1'))
        self.nro = bytearray(0x9000)
        struct.pack_into('<4sII', self.nro, 16, b'NRO0', 0, len(self.nro))
        self.meta = dict(title=APP, profile='v65536', modules={})
        build = []
        for i, name in enumerate(('main', 'sdk')):
            raw = whole(name)
            (self.exe / name).write_bytes(raw)
            base = 0x1000 + i*0x3000
            self.nro[base:base+0x3000] = raw[256:]
            label = 0x300 + i*16
            self.nro[label:label+len(name)+1] = name.encode() + b'\0'
            struct.pack_into('<5Q', self.nro, 0x7040+56*i, base, 0x3000, 0x1000, 0x1000, 0x1000)
            struct.pack_into('<12Q', self.nro, 0x8000+96*i, label, 0, 0, 0x2000, 0x10000,
                             0x1600 if i else 0x20, 0x1000, 0x1200, 2, 0x1400, 7, 0)
            self.meta['modules'][name] = dict(offset=base, size=len(raw), build_id=raw[64:96].hex(),
                                              sha256=hashlib.sha256(raw).hexdigest(), symbols=1)
            build.append(name + '=' + raw[64:80].hex())
        self.profile.write_text(f'title_id\t{APP}\nprogram_id\t{APP}\nname\tFixture\nmodules\tmain sdk\n'
                                f'build\tv65536\t1.0\t{build[0]}\t{build[1]}\nsys_resource\t0x1400000\n'
                                f'romfs_marker\t{PAK}\nshader_groups\tre_chunk=sdf\nshader_note\tfixture\n')
        self.tree = {PAK: pak(1, 7), PAK+'.patch_002.pak': pak(2, 7, 1), PAK+'.patch_003.pak': pak(3, 8, 2),
                     'natives/test/runtime.args': b'fixture'}
        self.archive()

    def archive(self, reverse=False, codec=0, gap=False, duplicate=False, crossing=PAK):
        blob = make_romfs(self.tree)
        offsets = {k: [blob.index(v), len(v)] for k, v in self.tree.items()}
        cut = offsets[crossing][0] + 66
        chunks = [('romfs.bin.00', blob[:cut]), ('romfs.bin.02' if gap else 'romfs.bin.01', blob[cut:]),
                  ('test.nro', self.nro)]
        if duplicate:
            chunks.append(('other/romfs.bin.00', blob[:cut]))
        buf = io.BytesIO()
        # Use fixed ZIP timestamps so changing a later volume never rewrites the first one.
        with zipfile.ZipFile(buf, 'w') as z:
            z.writestr(zipfile.ZipInfo('about.txt'), b'decoy', compress_type=codec)
            for name, data in reversed(chunks) if reverse else chunks:
                z.writestr(zipfile.ZipInfo('nested/' + name), data, compress_type=codec)
        members = {}
        with zipfile.ZipFile(buf) as z:
            for item in z.infolist()[1:]:
                with z.open(item):
                    members[item.filename.split('/')[-1]] = [buf.tell(), item.file_size]
        raw = buf.getvalue()
        split = members['romfs.bin.00'][0] + cut - 1
        if not self.first.exists() or self.first.read_bytes() != raw[:split]:
            self.first.write_bytes(raw[:split])
        self.last.write_bytes(raw[split:])
        self.meta.update(volumes=[split, len(raw)-split], zip_members=members, romfs=offsets)
        self.index.write_text(json.dumps(self.meta))

    def validate(self, ver=None):
        return split_source.validate(self.index, self.first, ver, lambda _: None)[2]

    def command(self, *args):
        return subprocess.run([sys.executable, '-B', *args], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True, timeout=45)

    def pack(self, mode, *args, ok=True):
        result = self.command(REPO / 'prepare/pack/pack_android.py', self.index, '--split-zip', self.first,
                              '--out', self.out, '--in-process', '-j', '1', '--prepare-reuse', '1',
                              mode, '--no-shaders', *args)
        self.assertEqual(result.returncode == 0, ok, result.stdout)
        return result.stdout

    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_native_reader(self):
        exe = self.first.parent / 'mount'
        subprocess.run(['cc', *INCLUDES, '-I', REPO / 'runtime', Path(__file__).resolve().parent / 'split_mount.c', '-o', exe], check=True)
        for reverse in (False,True):
            self.archive(reverse=reverse)
            self.pack('--code-only')
            self.pack('--keep-code')
            index=self.out/'split.romfs'
            def mount(ok, index=index):
                p=subprocess.run([exe,index,self.first],capture_output=True)
                self.assertEqual(p.returncode, 0 if ok else 1, p.stderr)
                self.assertFalse(p.stderr)
                return p.stdout
            expected=b''.join(k.split('/')[-1].encode()+b'\n'+self.tree[k] for k in sorted(self.tree,key=lambda k:(k.count('/'),k)))
            self.assertEqual(mount(True), expected)
            raw=index.read_bytes()
            restarted=bytearray(raw)
            for i in (32,72): struct.pack_into('<Q',restarted,i,2**40)   # Android numbers its storage anew at a restart
            index.write_bytes(restarted)
            self.assertEqual(mount(True), expected)
            for i,v in [(8,102),(112,2),(120,2**64-1),(128,0),(40,0),(80,0)]:
                bad=bytearray(raw)
                struct.pack_into('<Q',bad,i,v)
                index.write_bytes(bad)
                mount(False)
            index.write_bytes(raw[:-1])
            mount(False)
            index.write_bytes(raw)
            self.assertEqual(mount(True), expected)
            st=self.last.stat()
            self.last.write_bytes(self.last.read_bytes())
            os.utime(self.last,ns=(st.st_atime_ns,st.st_mtime_ns))
            mount(False)

    def test_volume_and_member_boundaries(self):
        for order in (False, True):
            self.archive(reverse=order)
            image = self.validate()
            self.assertEqual(romfs.file_identity(self.virtual)[-3:], ('', 0, 0))
            self.assertEqual({p.relative_to(self.virtual).as_posix(): p.read_bytes()
                              for p in self.virtual.rglob('*') if p.is_file()}, self.tree)
            with (self.virtual / PAK).open('rb') as f:
                f.seek(64)
                self.assertEqual(f.read(4), b'SDF\0')
                f.seek(-7, 2)
                self.assertEqual(f.read(99), self.tree[PAK][-7:])
                self.assertEqual(f.read(), b'')
            self.assertEqual(len(list(split_romfs.spans(image.layout, *image.files[PAK]))), 3)
            with self.assertRaises(OSError):
                (self.virtual / PAK).open('wb')

    def test_pack_rewrite_reuse_publish(self):
        self.assertIn('checking romfs.bin.00', self.pack('--code-only'))
        before = [(self.out / (n+'.patched.bin')).stat().st_mtime_ns for n in ('main', 'sdk')]
        self.pack('--code-only')
        self.assertEqual(before, [(self.out / (n+'.patched.bin')).stat().st_mtime_ns for n in ('main', 'sdk')])
        self.pack('--keep-code')
        self.assertIn('romfs\tsample.ZIP.001/romfs\n', (self.out / 'pack.tsv').read_text())
        self.assertFalse((self.exe / 'main.npdm').exists())
        (self.out / 'sdk.android.key').write_text('old target=android\n')
        self.assertIn('rewritten code differs', self.pack('--keep-code', ok=False))

    def split(self, root, output, resume):
        output.mkdir(exist_ok=True)
        with mock.patch.dict(os.environ, DM_SPLIT_RESUME=str(resume)):
            p = self.command(REPO / 'prepare/shaders/prepare_split.py', '1', '', 'shader_split.py', root,
                             self.exe / 'main', output / 'pkg', output / 'map', output / 'facts',
                             output / 'pairs', output / 'psopairs')
        self.assertEqual(p.returncode, 0, p.stdout)
        self.assertIn('compute', (output / 'map').read_text())
        return {p.relative_to(output): p.read_bytes() for p in output.rglob('*') if p.is_file() and p.name != '.split-source'}

    def test_prepare_split(self):
        loose = self.root / 'loose'
        for key, data in self.tree.items():
            (loose / key).parent.mkdir(parents=True, exist_ok=True)
            (loose / key).write_bytes(data)
        baseline = self.split(loose, self.root / 'a', self.root / 'resume-a')
        for out in ('b', 'c'):
            self.assertEqual(baseline, self.split(self.virtual, self.root / out, self.root / 'resume-b'))
        self.assertEqual(baseline[Path('map')].count(b'compute'), 2)
        self.assertNotIn(b'/re_chunk_000.pak#', baseline[Path('map')])

    def test_invalid_layouts(self):
        for options in (dict(gap=True), dict(duplicate=True), dict(codec=zipfile.ZIP_DEFLATED)):
            with self.subTest(**options), self.assertRaises(ValueError):
                self.archive(**options)
                self.validate()
        self.archive()
        last = self.last.read_bytes()
        self.last.write_bytes(last[:-60])
        with self.assertRaises(ValueError):
            self.validate()
        self.last.unlink()
        with self.assertRaises(FileNotFoundError):
            self.validate()

    def test_index_is_not_an_offset_authority(self):
        for name in ('volumes', 'zip_members', 'romfs', 'modules'):
            data = json.loads(self.index.read_text())
            if name == 'volumes':
                data[name][0] += 1
            elif name == 'modules':
                data[name]['sdk']['offset'] += 1
            else:
                data[name][next(iter(data[name]))][0] += 1
            self.index.write_text(json.dumps(data))
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.validate()
            self.index.write_text(json.dumps(self.meta))
        self.index.write_text('{"title":"bad",' + self.index.read_text()[1:])
        with self.assertRaisesRegex(ValueError, 'duplicate'):
            self.validate()

    def test_identity_and_stale_crc(self):
        self.pack('--code-only')
        before = romfs.file_identity(self.virtual / PAK)
        raw = bytearray(self.last.read_bytes())
        raw[0] ^= 1
        self.last.write_bytes(raw)
        self.assertNotEqual(before, romfs.file_identity(self.virtual / PAK))
        self.assertIn('bad payload CRC', self.pack('--keep-code', ok=False))
        self.assertFalse((self.out / 'pack.tsv').exists())

    def test_changed_second_volume_invalidates_resume(self):
        self.tree[PAK+'.patch_003.pak'] = pak(3, 8)
        self.archive()
        first = self.first.stat()
        before = self.split(self.virtual, self.root / 'before', self.root / 'resume')
        self.tree[PAK+'.patch_003.pak'] = pak(4, 8)
        last = self.last.stat()
        self.archive()
        # Change only the second volume, preserving its size and mtime.
        self.assertEqual(first.st_ctime_ns, self.first.stat().st_ctime_ns)
        self.assertEqual(last.st_size, self.last.stat().st_size)
        os.utime(self.last, ns=(last.st_atime_ns, last.st_mtime_ns))
        after = self.split(self.virtual, self.root / 'after', self.root / 'resume')
        self.assertNotEqual(before[Path('map')], after[Path('map')])
        self.assertEqual(after, self.split(self.virtual, self.root / 'control', self.root / 'fresh'))

    def test_wrong_module_and_archive(self):
        struct.pack_into('<I', self.nro, 28, nso.NRO_COMPRESSED)
        self.archive()
        with self.assertRaisesRegex(ValueError, 'compression'):
            self.validate()
        struct.pack_into('<I', self.nro, 28, 0)
        self.archive()
        raw = bytearray(self.last.read_bytes())
        raw[self.meta['zip_members']['test.nro'][0] - self.first.stat().st_size + 0x1234] ^= 1
        self.last.write_bytes(raw)
        with self.assertRaisesRegex(ValueError, 'bad payload CRC'):
            self.validate()
        self.nro[0x1234] ^= 1
        self.archive()
        with self.assertRaisesRegex(ValueError, 'staged bytes differ'):
            self.validate()
        self.nro[0x1234] ^= 1
        self.nro[0x7100:0x7128] = self.nro[0x7040:0x7068]
        self.archive()
        with self.assertRaisesRegex(ValueError, 'ambiguous image'):
            self.validate()
        self.nro[0x7100:0x7128] = bytes(40)
        self.nro[0x300] ^= 1
        self.archive()
        with self.assertRaisesRegex(ValueError, 'record missing'):
            self.validate()

    def test_recovered_module_integrity(self):
        sdk = self.exe / 'sdk'
        raw = bytearray(sdk.read_bytes())
        raw[-1] ^= 1
        sdk.write_bytes(raw)
        with self.assertRaisesRegex(ValueError, 'digest'):
            self.validate()
        self.meta['modules']['sdk']['sha256'] = hashlib.sha256(raw).hexdigest()
        self.index.write_text(json.dumps(self.meta))
        with self.assertRaisesRegex(ValueError, 'SHA-256'):
            self.validate()

    def test_wrong_build_and_selection(self):
        with self.assertRaisesRegex(ValueError, 'version'):
            self.validate(0)
        with mock.patch.dict(os.environ, DM_GAME='0400000000000000'), self.assertRaisesRegex(ValueError, 'selected title'):
            self.validate()
        original = self.profile.read_text()
        self.profile.write_text(original.replace('sdk=', 'sdk=dead'))
        with self.assertRaisesRegex(ValueError, 'wrong build'):
            self.validate()
        self.profile.write_text(original + 'provisional\t1\n')
        with self.assertRaisesRegex(ValueError, 'profile'):
            self.validate()
        self.profile.unlink()
        with self.assertRaisesRegex(ValueError, 'registered'):
            self.validate()

    def test_private_survey(self):
        shutil.rmtree(self.profile.parent)
        with mock.patch.dict(os.environ, DM_GAMES_FIRST='1'):
            self.pack('--code-only')
            self.assertIn('split_index', self.profile.read_text())
            args = (REPO / 'prepare/shaders/prepare_split.py', '1', '', 'split_android.py',
                    self.virtual, self.exe / 'main', self.root / 'pkg', self.root / 'map',
                    self.root / 'facts', self.root / 'pairs', self.root / 'psopairs')
            self.profile.write_text(self.profile.read_text().replace('survey_revision\t', 'survey_revision\told-'))
            result = self.command(*args)
            self.assertEqual(result.returncode, 4, result.stdout)
            self.assertIn('survey tools changed', result.stdout)
            self.assertFalse((self.root / 'pkg/.split-source').exists())
            self.assertFalse((self.profile.parent / 'split.tsv').exists())
            self.pack('--code-only')
            result = self.command(*args)
            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertIn('published 2 shader keys', result.stdout)
            self.assertTrue((self.root / 'pkg/.split-source').is_file())
            self.pack('--keep-code')

    def test_code_update_keeps_the_pack_library(self):
        """A code update takes the library in the pack, which has no marker: the mount index beside it says it is of these volumes. Else the app translates again (exit 4)"""
        import argparse
        import pack_android
        image = self.validate()
        name = pack_android.VK_PREFIX + pack_android.versions.SHADERS
        lib = self.out / 'shaders' / name
        lib.mkdir(parents=True)
        (lib / pack_android.VK_LIB).write_bytes(b'library')
        game = pack_android.game.Game(self.profile.parent)
        pack_android.dmsh_chain.write_stamp(lib, game.id, pack_android.dmsh_chain.inputs(game))
        a = argparse.Namespace(shader_cache=self.out / 'shaders', shader_pkg=self.root / 'pkg', split_zip=self.first, optional_shaders=False, no_shaders=False, in_process=True)
        def pack():
            return pack_android.pack_shaders(a, game, self.root, self.out, self.root, (None, self.exe))
        with self.assertRaises(pack_android.StaleSplit) as stale: pack()   # no index: not known whose it is
        self.assertEqual(stale.exception.exit_code, 4)
        split_source.write_mount(image, self.out)
        self.assertEqual(pack(), lib / pack_android.VK_LIB)
        index = self.out / 'split.romfs'
        raw = bytearray(index.read_bytes())
        for i in (32, 72): struct.pack_into('<Q', raw, i, 2**40)   # Android numbers its storage anew at a restart
        index.write_bytes(raw)
        self.assertEqual(pack(), lib / pack_android.VK_LIB)
        self.last.write_bytes(self.last.read_bytes() + b'x')   # another volume
        split_romfs.mount.cache_clear()
        with self.assertRaises((pack_android.StaleSplit, ValueError)): pack()
        self.assertEqual((lib / pack_android.VK_LIB).read_bytes(), b'library')

    def test_ordinary_dump_still_requires_npdm(self):
        self.assertIn('without program', self.pack('--code-only', '--program', '1', ok=False))
        (self.exe / 'main.npdm').write_bytes(b'invalid')
        self.assertIn('only staged', self.pack('--code-only', ok=False))
        (self.exe / 'main.npdm').unlink()
        (self.exe.parent / 'romfs').mkdir()
        self.exe.parent.rename(self.root / 'base')
        p = self.command(REPO / 'prepare/pack/pack_android.py', self.root, '--out', self.out, '--code-only', '--in-process')
        self.assertNotEqual(p.returncode, 0)
        self.assertIn('main.npdm', p.stdout)
        self.assertFalse(self.out.exists())

    @unittest.skipUnless(sys.version_info >= (3, 12), 'bounded maps require the Python buffer protocol')
    def test_single_extent_scan(self):
        from prepare.tests.split_samples import bnsh, vs, ps
        data = b'x' * 65533 + bnsh(vs(1), ps(2))
        name = 'loose.dat'
        self.tree[name] = data
        self.archive()
        path = str(self.virtual / name)
        loose = self.root / name
        loose.write_bytes(data)
        with mock.patch.object(split_config, 'LARGE_FILE', 4096), mock.patch.object(scan_windows, 'SCAN_WINDOW', 4096):
            with scan_windows.whole(path) as d:
                self.assertGreater(d.delta, 0)
                self.assertEqual((len(d), d[:], d.find(b'BNSH')), (len(data), data, 65533))
            for generic in (False, True):
                with mock.patch.object(split_config, 'GENERIC', generic), mock.patch.object(split_romfs.Reader, 'readall', side_effect=AssertionError('read whole')):
                    expected = scan_files.scan_file((str(loose), name))
                    self.assertEqual(len(expected[1]), 2)
                    self.assertEqual(scan_files.scan_file((path, name)), expected)

    def test_partition_across_split_ranges(self):
        from prepare.tests.split_samples import bnsh, vs, ps
        name = 'Physical.ucas'
        # The marker starts in the first volume, continues in the second and ends in the next member.
        data = b'x' * 63 + bnsh(vs(1), ps(2)) + bytes(70000)
        self.tree[name] = data
        self.archive(crossing=name)
        loose = self.root / name
        loose.write_bytes(data)
        path = str(self.virtual / name)
        with romfs.open(path, 'rb') as f:
            self.assertEqual([n for _, _, n in f.raw.parts], [65, 1, len(data)-66])
        readinto = split_romfs.Reader.readinto
        def bounded(reader, dest):
            self.assertLessEqual(len(dest), 65536)
            return readinto(reader, dest)
        for generic in (False, True):
            with self.subTest(generic=generic), mock.patch.object(split_config, 'GENERIC', generic), \
                    mock.patch.object(split_config, 'WORKER_FILE', 4096), \
                    mock.patch.object(scan_files.uepak, 'stored_ranges', return_value=[(0, len(data))]), \
                    mock.patch.object(split_romfs.Reader, 'readinto', bounded), \
                    mock.patch.object(split_romfs.Reader, 'readall', side_effect=AssertionError('read whole')):
                expected = scan_files.scan_file((str(loose), name))
                self.assertEqual(len(expected[1]), 2)
                self.assertEqual(scan_files.scan_file((path, name)), expected)

    def test_generic_finder_across_split_ranges(self):
        from prepare.tests.split_samples import record, found_keys, keys
        name = 'material.bin'
        programs = [nvn2('vs', 1), nvn2('ps', 2)]
        self.tree[name] = record(programs)
        self.archive(crossing=name, reverse=True)
        found, short = shader_generic.generic_file(str(self.virtual / name), name)
        self.assertIsNone(short)
        self.assertEqual(found_keys(found), keys(programs))

    def test_staged_split_mapping_limits(self):
        data = self.tree[PAK]
        need = len(data) + romfs._nup.STAGE_SPARE
        with romfs.open(self.virtual / PAK, 'rb') as f:
            self.assertEqual(f.read(4), data[:4])
            with mock.patch.object(romfs._nup, '_free', return_value=need-1), \
                    mock.patch.object(tempfile, 'TemporaryFile', side_effect=AssertionError('no room')):
                with self.assertRaises(OSError) as exc:
                    romfs.mapped_bytes(f, split_limit=split_config.WORKER_FILE)
                self.assertEqual(exc.exception.errno, errno.ENOSPC)
            with mock.patch.object(romfs._nup, '_free', return_value=need):
                with romfs.mapped_bytes(f, split_limit=split_config.WORKER_FILE) as d:
                    self.assertEqual(d[:], data)
                self.assertEqual(f.read(), data[4:])
                self.last.write_bytes(b'')
                with self.assertRaisesRegex(OSError, 'short split read'):
                    romfs.mapped_bytes(f, split_limit=split_config.WORKER_FILE)

    def test_split_mapping_size_and_interruption(self):
        with split_romfs.Reader([(self.first, 0, 12 << 30), (self.last, 0, 12 << 30)]) as huge, \
                mock.patch.object(tempfile, 'TemporaryFile', side_effect=AssertionError('unbounded copy')):
            with self.assertRaises(io.UnsupportedOperation):
                romfs.mapped_bytes(huge, split_limit=split_config.WORKER_FILE)
        scratch = self.root / 'scratch'
        scratch.mkdir()
        def interrupt(reader, dest, chunk):
            dest.write(reader.read(8))
            dest.flush()
            raise KeyboardInterrupt
        with mock.patch.dict(os.environ, DM_TEMP=str(scratch)), romfs.open(self.virtual / PAK, 'rb', buffering=0) as f, \
                mock.patch.object(shutil, 'copyfileobj', side_effect=interrupt) as copy:
            f.seek(4)
            with self.assertRaises(KeyboardInterrupt):
                romfs.mapped_bytes(f, split_limit=split_config.WORKER_FILE)
            self.assertTrue(copy.call_args.args[1].closed)
            self.assertEqual(f.tell(), 4)
            self.assertEqual(list(scratch.iterdir()), [])

    @unittest.skipUnless(sys.version_info >= (3, 12) and os.name != 'nt', 'requires replacement of an open volume')
    def test_split_mapping_uses_open_volume(self):
        name = 'natives/test/runtime.args'
        with romfs.open(self.virtual / name, 'rb', buffering=0) as f:
            self.assertEqual(f.read(1), self.tree[name][:1])
            (volume, start, size), = f.parts
            replacement = self.root / 'new'
            replacement.write_bytes(b'x' * (start + size))
            replacement.replace(volume)
            with romfs.mapped_bytes(f) as d:
                self.assertEqual(d[:], self.tree[name])
            self.assertEqual(f.read(), self.tree[name][1:])
        with self.assertRaises(ValueError):
            romfs.mapped_bytes(f)

    def test_empty_split_file(self):
        self.tree['empty.dat'] = b''
        self.archive()
        path = str(self.virtual / 'empty.dat')
        self.assertEqual(scan_windows.whole(path), b'')
        with romfs.open(path, 'rb') as f, split_romfs.Reader([(self.first, 0, 0)]) as empty:
            self.assertEqual(f.raw.parts, ())
            for source in (f, empty):
                with self.assertRaises(io.UnsupportedOperation):
                    romfs.mapped_bytes(source)

    def test_truncated_split_mapping(self):
        with romfs.open(self.virtual / 'natives/test/runtime.args', 'rb') as f:
            (volume, start, size), = f.raw.parts
            with volume.open('r+b') as out:
                out.truncate(start + size - 1)
            with self.assertRaises(OSError):
                romfs.mapped_bytes(f)
            with self.assertRaisesRegex(OSError, 'short split read'):
                f.read()

    def test_split_mapping_fallback(self):
        with mock.patch.object(split_config, 'LARGE_FILE', 4):
            # The first PAK spans three ranges in two volumes.
            self.assertEqual(scan_windows.whole(str(self.virtual / PAK)), self.tree[PAK])
            name = 'natives/test/runtime.args'
            path = str(self.virtual / name)
            with mock.patch.object(romfs, '_Map', side_effect=OSError('mapping refused')):
                self.assertEqual(scan_windows.whole(path), self.tree[name])
                self.assertEqual(scan_files.scan_file((path, name)), (name, {}, set(), {}))

    def test_split_stream_scan(self):
        from prepare.tests.split_samples import bnsh, vs, ps
        with mock.patch.object(split_config, 'GENERIC', False), mock.patch.object(split_config, 'LARGE_FILE', 32), mock.patch.object(scan_windows, 'SCAN_WINDOW', 17):
            path = str(self.virtual / PAK)
            self.tree[PAK] = b'x' * 4096
            self.archive()
            with mock.patch.object(split_romfs.Reader, 'readall', side_effect=AssertionError('read whole')):
                self.assertEqual(scan_files.scan_file((path, PAK)), (PAK, {}, set(), {}))
            self.tree[PAK] = b'x' * 63 + bnsh(vs(1), ps(2))
            self.archive()
            loose = self.root / 'loose.dat'
            loose.write_bytes(self.tree[PAK])
            expected = scan_files.scan_file((str(loose), PAK))
            self.assertEqual(len(expected[1]), 2)
            self.assertEqual(scan_files.scan_file((path, PAK)), expected)

    def test_stream_scan_boundaries(self):
        path = self.root / 'loose.bin'
        def empty(data):
            path.write_bytes(data)
            with path.open('rb') as f:
                return scan_files.stream_empty(f, f.read(16), str(path))
        with mock.patch.object(split_config, 'GENERIC', False), mock.patch.object(scan_windows, 'SCAN_WINDOW', 17):
            self.assertTrue(empty(bytes(128)))
            for cut in range(1, len(bundle_members.SUMO_NX)):
                self.assertFalse(empty(bytes(65 - cut) + bundle_members.SUMO_NX))
            self.assertFalse(empty(b'SARC' + bytes(100) + b'Yaz0'))
            self.assertFalse(empty(struct.pack('>4I', 4, 128, 17, 48) + bytes(112)))
            with mock.patch.object(split_config, 'COMMON', {}):
                self.assertFalse(empty(bytes(128)))
            with mock.patch.object(split_config, 'GENERIC', True):
                self.assertTrue(empty(bytes(128)))
                for marker in (shader_program.GFX_MAGIC, shader_program.CS_MAGIC, decomp.ZSTD_MAGIC, decomp.LZ4_FRAME_MAGIC, b'\x78\x9c', b'\x1f\x8b\x08'):
                    self.assertFalse(empty(bytes(63) + marker + bytes(128)))
                self.assertFalse(empty(b'HBH1' + bytes(124)))
                self.assertFalse(empty(bytes(60) + struct.pack('<I', 90) + bytes(64)))
                self.assertFalse(empty(b'\x01' + struct.pack('<HH', 100, 65535-100) + bytes(123)))

    def test_generic_split_stream_scan(self):
        from prepare.tests.split_samples import record
        from prepare.tests.split_samples import compressible_stage, deflate
        name = 'part.bin'
        path = str(self.virtual / name)
        with mock.patch.object(split_config, 'GENERIC', True), mock.patch.object(split_config, 'LARGE_FILE', 1024):
            self.tree[name] = b'plain000' + bytes(4096)
            self.archive(crossing=name)
            with mock.patch.object(split_romfs.Reader, 'readall', side_effect=AssertionError('read whole')):
                self.assertEqual(scan_files.scan_file((path, name)), (name, {}, set(), {}))
            self.tree[name] = bytes(60) + struct.pack('<I', 4096) + bytes(4096-64) + deflate(record([compressible_stage('vs', 1), compressible_stage('ps', 2)]), level=9)
            self.archive(crossing=name)
            loose = self.root / name
            loose.write_bytes(self.tree[name])
            expected = scan_files.scan_file((str(loose), name))
            self.assertEqual(len(expected[1]), 2)
            self.assertEqual(scan_files.scan_file((path, name)), expected)

    def test_nup_stream_scan(self):
        import errno
        from app.tests.test_nup import nup, write_nup
        from prepare.tests.split_samples import bnsh, vs, ps
        src = self.root / 'src'
        files = src / 'base/romfs'
        files.mkdir(parents=True)
        data = b'BNTX' + bytes(24) + struct.pack('<I', 4096) + bytes(4064)
        (files / 'plain').write_bytes(b'plain000' + bytes(4096))
        (files / 'one').write_bytes(data)
        (files / 'two').write_bytes(data + bnsh(vs(1), ps(2)))
        base = str(write_nup(src, self.root / 'fixture.nup')) + ':base/romfs/'
        with mock.patch.object(nup, 'SMALL', 1), mock.patch.object(split_config, 'LARGE_FILE', 1024), mock.patch.object(split_config, 'GENERIC', True), nup.held(), \
             mock.patch.object(tempfile, 'TemporaryFile', side_effect=OSError(errno.ENOSPC, 'fixture')) as stage:
            with mock.patch.object(nup._Zstd, 'readall', side_effect=AssertionError('read whole')):
                self.assertEqual(scan_files.scan_file((base + 'plain', 'plain')), ('plain', {}, set(), {}))
                self.assertEqual(scan_files.scan_file((base + 'one', 'one')), ('one', {}, set(), {}))
            self.assertTrue(stage.called)
            read = nup._Zstd.readinto
            def damaged(raw, dest):
                if raw.tell() >= 48: raise OSError('fixture short read')
                return read(raw, dest)
            with mock.patch.object(nup._Zstd, 'readinto', damaged):
                self.assertRaisesRegex(OSError, 'fixture short read', scan_files.scan_file_in, (base + 'one', 'one'))
            expected = scan_files.scan_file((str(files / 'two'), 'two'))
            self.assertEqual(len(expected[1]), 2)
            self.assertEqual(scan_files.scan_file((base + 'two', 'two')), expected)

    def test_signature_across_zstd_frames(self):
        data = b'SDF\0' + random.Random(11).randbytes(65532)
        for cut in (0, 1, 2, 3):
            payload = zstd.compress(data[:cut]) + zstd.compress(data[cut:])
            self.first.write_bytes(payload)
            for blocks in (None, (len(data), [(0, len(payload))])):
                attr = kpka.KPKA_IN_BLOCKS if blocks else 2
                entry = (1, 0, len(payload), len(data), attr)
                with split_romfs.Reader([(self.first, 0, len(payload))]) as reader:
                    self.assertEqual(kpka.kpka_data(reader, entry, 4, blocks), data[:4])
                    self.assertLessEqual(reader.tell(), 4096)
                    self.assertEqual(kpka.kpka_data(reader, entry, blocks=blocks), data)

    def test_zstd_entry_signature_at_read_boundary(self):
        data = sdf(7)
        for size in (4095, 4096, 4097):
            skip = struct.pack('<II', 0x184d2a50, size - 8) + bytes(size - 8)
            payload = skip + zstd.compress(data[:2]) + zstd.compress(data[2:])
            raw = struct.pack('<4sBBHIIQqqqqq', b'KPKA', 4, 2, 0, 1, 0, 5, 64, len(payload), len(data), 2, 0) + payload
            self.tree[PAK] = raw
            self.archive()
            path = str(self.virtual / PAK)
            kpka.kpka_blocks.cache_clear()
            out = []
            shader_capcom.kpka_shaders(path, PAK, kpka.kpka_entries(path), out)
            self.assertEqual([x[1:] for x in out], [('cs', *nvn2('cs', 7))])

    def pak_shaders(self, *paks):
        """(shader keys, unreadable reasons, log) of a scan of PAKs given as (name, bytes)."""
        for name, raw in paks: (self.root / name).write_bytes(raw)
        kpka.kpka_blocks.cache_clear()
        log = io.StringIO()
        with contextlib.redirect_stdout(log):
            jobs, taken = shader_capcom.kpka_jobs([(str(self.root / name), name) for name, _ in paks])
            results = [scan_files.scan_file(j) for j in jobs]
        self.assertEqual(taken, {str(self.root / name) for name, _ in paks})
        lost = [r[3] for r in results if isinstance(r[3], tuple)]
        return {k for r in results for k in r[1]}, lost, log.getvalue()

    def test_tables_between_the_entries_and_the_blocks(self):
        # Each header feature adds its own table. Only the block table's place depends on them.
        extra = {0x10: b'\xff' * 4, 0x4: b'\x01\x02\0\x57\x57' + b'\xff' * 4, 0x40: struct.pack('<II8I', 2, 0x80000, *range(1, 9))}
        want = {shader_program.skey(*nvn2('cs', 7))}
        for features in ((), (0x40,), (0x10,), (0x4,), (0x10, 0x4, 0x40)):
            for blocks in (False, True):
                with self.subTest(features=features, blocks=blocks):
                    between = b''.join(extra[f] for f in features)
                    feature = sum(features) | (kpka.KPKA_BLOCKS if blocks else 0)
                    block = sdf(7).ljust(2048, b'\0'); raw = zstd.compress(block) if blocks else sdf(7)
                    table = struct.pack('<IIQ', len(block), 1, 16 + 48 + len(between) + 16 | len(raw) << 42) if blocks else b''
                    entry = (5, 0, len(raw), len(sdf(7)), kpka.KPKA_IN_BLOCKS, 0) if blocks else (5, 64 + len(between), len(raw), len(raw), 0, 0)
                    head = struct.pack('<4sBBHIIQqqqqq', b'KPKA', 4, 2, feature, 1, 0, *entry)
                    keys, lost, _ = self.pak_shaders((PAK, head + between + table + raw))
                    self.assertEqual((keys, lost), (want, []))

    def test_one_pak_that_does_not_read_costs_that_pak(self):
        good = pak(7, 5)
        for feature, why in ((0x8, 'encrypted'), (0x80, 'features 0x80')):
            bad = bytearray(pak(9, 6)); struct.pack_into('<H', bad, 6, feature)
            keys, lost, _ = self.pak_shaders((PAK, good), (PAK + '.patch_001.pak', bytes(bad)))
            self.assertEqual(keys, {shader_program.skey(*nvn2('cs', 7))})
            self.assertEqual(len(lost), 1)
            self.assertRegex(lost[0][1], rf'patch_001\.pak: .*{why}')

    def test_one_pak_entry_that_does_not_read_costs_that_entry(self):
        good, bad = sdf(7), b'not a zstd frame'
        head = struct.pack('<4sBBHII', b'KPKA', 4, 2, 0, 2, 0)
        head += struct.pack('<Qqqqqq', 5, 112, len(bad), 4096, 2, 0) + struct.pack('<Qqqqqq', 6, 112 + len(bad), len(good), len(good), 0, 0)
        keys, lost, log = self.pak_shaders((PAK, head + bad + good))
        self.assertEqual(keys, {shader_program.skey(*nvn2('cs', 7))})
        self.assertEqual([(x[0], x[2]) for x in lost], [('unreadable', 1)])
        self.assertIn('#0000000000000005', lost[0][1])
        self.assertIn(lost[0][1], log)

    def test_range_cost_and_blocks(self):
        data = b'SDF\0' + random.Random(0).randbytes(65532)
        for codec, payload in enumerate((data, zlib.compress(data, wbits=-15), zstd.compress(data))):
            self.first.write_bytes(payload)
            with split_romfs.Reader([(self.first, 0, len(payload))]) as reader:
                entry = (1, 0, len(payload), len(data), codec)
                self.assertEqual(kpka.kpka_data(reader, entry, 4), b'SDF\0')
                self.assertLessEqual(reader.tell(), 4096 if codec else 4)
                self.assertEqual(kpka.kpka_data(reader, entry), data)
        for compressed in (False, True):
            block = sdf(7).ljust(2048, b'\0')
            raw = zstd.compress(block) if compressed else block
            header = struct.pack('<4sBBHIIQqqqqqIIQ', b'KPKA', 4, 2, kpka.KPKA_BLOCKS, 1, 0,
                                 5, 0, len(raw), len(sdf(7)), kpka.KPKA_IN_BLOCKS, 0,
                                 len(block), 1, 80 | (len(raw) << 42))
            self.tree[PAK] = header + raw
            self.archive()
            path = str(self.virtual / PAK)
            kpka.kpka_blocks.cache_clear()
            out = []
            shader_capcom.kpka_shaders(path, PAK, kpka.kpka_entries(path), out)
            self.assertEqual(out[0][1:], ('cs', *nvn2('cs', 7)))
