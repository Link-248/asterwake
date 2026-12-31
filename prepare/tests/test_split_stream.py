"""shader_split: the scan keeps one copy of each key as it finds them (Shaders), inflates a large KTGL container into a temporary file instead of memory
(idrk_shaders, SPOOL), shows its progress inside a large file (InFile), and with DM_SPLIT_SELECTED keeps the code of only the selected shaders (KEEP, entry) while
the tables stay those of a full split. Pokémon Pokopia's 2.38 GiB .fdata (203,120 GLSLC outputs, 125,950 keys) ran the phone's split out of memory. No game files needed."""
import contextlib
import io
import os
import random
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '0400A3A01EE4C000'   # shader_split loads a profile at import; other tests expect no default game
import kt_archive, scan_cache, scan_files, shader_key, shader_program, shader_resources, shader_split, split_config, split_progress
if _had is None: del os.environ['DM_GAME']
else: os.environ['DM_GAME'] = _had


def nvn2_output(stage_bits, seed, size=0x100):
    """One NVN2 GLSLC output of one stage (glslc_layout's NVN2 form): header, one GPU code section header at +0xa8, its data (control section, then code area)"""
    code = bytearray(size); struct.pack_into('<I', code, 0, stage_bits << 10 | 1); code[0x80:0x84] = struct.pack('<I', seed)
    ctl = bytearray(0x60); ctl[:4] = shader_key.CTL_MAGIC; ctl[4:8] = b'\xc9\0\0\0'; struct.pack_into('<I', ctl, 0x44, len(code))
    data = bytes(ctl) + bytes(code); soff = 0xa8 + 0x98
    sec = bytearray(0x98); struct.pack_into('<3I', sec, 0, len(data), soff, 0); struct.pack_into('<4I', sec, 0x30, 0, len(ctl), len(code), len(ctl))
    h = bytearray(0xa8); h[:4] = b'\x91\x68\x86\x19'; struct.pack_into('<I', h, 0x30, 0xc9); struct.pack_into('<I', h, 0x5c, soff + len(data)); struct.pack_into('<I', h, 0x64, 1)
    return bytes(h) + bytes(sec) + data


def entry(data, flags=0x400000):
    """An IDRK entry: 0x40-byte header ('IDRK0000', entry length, stored length, length, ..., flags at +0x2c), then the stored data (zlib chunks of at most 16 KB)"""
    if flags & 0x500000:
        stored = b''
        for i in range(0, len(data), 0x4000):
            z = zlib.compress(data[i:i + 0x4000]); stored += struct.pack('<H', len(z)) + bytes(8) + z
        stored += bytes(10)
    else: stored = data
    head = bytearray(0x40); head[:8] = kt_archive.IDRK; struct.pack_into('<QQQ', head, 8, 0x40 + len(stored), len(stored), len(data)); struct.pack_into('<I', head, 0x2c, flags)
    return bytes(head) + stored


def fdata(containers):
    return kt_archive.PDRK + struct.pack('<Q', 0x10) + b''.join(entry(c) for c in containers)


PS, VS = 5, 1
G2S_A = b'_S2G3000' + bytes(8) + nvn2_output(PS, 1) + nvn2_output(VS, 2) + nvn2_output(PS, 1)   # the third: a copy of the first
G2S_B = b'_S2G3000' + bytes(8) + nvn2_output(PS, 3) + nvn2_output(PS, 1)


class Stream(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp()); self.addCleanup(lambda: __import__('shutil').rmtree(self.tmp))
        self.path = self.tmp / '0x38f972af.fdata'; self.path.write_bytes(fdata([G2S_A, G2S_B]))

    def scan(self):
        with contextlib.redirect_stdout(io.StringIO()): return scan_files.scan_file((str(self.path), 'motor/0x38f972af.fdata'))

    def test_one_copy_of_each_key(self):
        rel, keys, pairs, extra = self.scan()
        self.assertEqual((rel, len(keys), extra), ('motor/0x38f972af.fdata', 3, {}))
        self.assertEqual(sorted(v[1] for v in keys.values()), ['ps', 'ps', 'vs'])
        self.assertTrue(all(v[4][2] and v[4][1] is None for v in keys.values()), 'every shader kept whole, every record sound')
        self.assertIn('#IDRK@', next(iter(keys.values()))[0])

    def test_spooled_container_reads_the_same(self):
        whole = self.scan()
        with mock.patch.object(shader_resources, 'SPOOL', 16):   # every container through a temporary file
            spooled = self.scan()
        self.assertEqual(whole, spooled)

    def test_large_archive_gives_back_finished_entries(self):
        # A compressed entry, padding across the window, then a stored entry. Labels keep file offsets.
        first = entry(G2S_A)
        self.path.write_bytes(first + bytes((1 << 20) - len(first) - 32) + entry(G2S_B, 0) + entry(G2S_A))
        expected = self.scan()
        maps = []
        def read(d, *args, **kwargs):
            if not maps or d is not maps[-1]:
                if maps: self.assertTrue(maps[-1].closed)
                maps.append(d)
            return kt_archive.idrk_data(d, *args, **kwargs)
        with mock.patch.dict(os.environ, DM_PREPARE_WINDOW_MIB='1'), mock.patch.object(shader_resources, 'idrk_data', read):
            self.assertEqual(self.scan(), expected)
        self.assertGreater(len(maps), 1)
        self.assertTrue(maps[-1].closed)

    def test_full_prepare_keeps_less_and_writes_identical_files_after_resume(self):
        def outputs(result, folder):
            with contextlib.redirect_stdout(io.StringIO()):
                tables = shader_split.split_tables([result], [], [], [], 1, {}, {}, None)
                out = self.tmp / folder
                shader_split.write_outputs(tables, out / 'pkg', *(out / n for n in ('map', 'facts', 'pairs', 'extra')))
                return {p.relative_to(out): p.read_bytes() for p in out.rglob('*') if p.is_file()}

        large = b'_S2G3000' + bytes(8) + b''.join(nvn2_output(PS, i, 0x8000) for i in (1, 2, 1))
        self.path.write_bytes(fdata([large, G2S_A]))
        raw = self.scan()
        reference = outputs(raw, 'reference')
        with mock.patch.object(split_config, 'PREPARE_SCAN', object()), mock.patch.object(shader_program, '_BYTES', {}):
            scanned = self.scan()
            again = self.scan()
            saved = scan_cache.ScanCache(str(self.tmp / 'resume'), 'one')
            saved.add(0, [scanned, again])
            saved.flush()
            self.assertEqual(len(scanned[1]), 4)
            self.assertLess(sum(len(v[3]) for v in scanned[1].values()), 4096)
            for key, v in scanned[1].items():
                original = raw[1][key][3]
                self.assertEqual(v[3][:0x80], original[:0x80])
                self.assertIs(v[3], again[1][key][3])
                if len(original) > 4096: self.assertNotIn(original, shader_program._BYTES)
                else: self.assertEqual(original, v[3])
        with mock.patch.object(split_config, 'PREPARE_SCAN', object()), mock.patch.object(shader_program, '_BYTES', {}), contextlib.redirect_stdout(io.StringIO()):
            restored = scan_cache.ScanCache(saved.d, 'one').cached(0, 2)
            self.assertEqual(restored, [scanned, again])
        self.assertEqual(reference, outputs(scanned, 'fresh'))
        self.assertEqual(reference, outputs(restored[1], 'resumed'))

    def test_selected_mesh_and_incompressible_areas_stay_raw(self):
        ctl = shader_key.CTL_MAGIC + bytes(0x5c)
        with mock.patch.object(split_config, 'PREPARE_SCAN', object()), mock.patch.object(shader_program, '_BYTES', {}):
            for st in ('ts', 'ms'):
                self.assertEqual(shader_program.entry('/a', st, ctl, bytes(8192), 'a')[3], bytes(8192))
            noise = random.Random(1).randbytes(16384)
            self.assertEqual(shader_program.entry('/a', 'ps', ctl, noise, 'a')[3], noise)
            with mock.patch.object(split_config, 'KEEP', {'a'}):
                self.assertEqual(shader_program.entry('/a', 'ps', ctl, bytes(8192), 'a')[3], bytes(8192))
                self.assertEqual(shader_program.entry('/b', 'ps', ctl, bytes(8192), 'b')[3], bytes(0x80))

    def test_bad_compressed_area_loses_only_that_batch(self):
        with mock.patch.object(split_config, 'PREPARE_SCAN', object()), mock.patch.object(shader_program, '_BYTES', {}), contextlib.redirect_stdout(io.StringIO()):
            v = shader_program.entry('/a', 'ps', shader_key.CTL_MAGIC + bytes(0x5c), bytes(8192), 'k')
            cache = scan_cache.ScanCache(str(self.tmp / 'resume'), 'one')
            for i, code in enumerate((v[3], v[3][:-1], v[3], b'!' + v[3][1:])):
                meta = v[4] if i != 2 else v[4][:3] + (1 << 50,)
                cache.add(i, [('a', {'k': (*v[:3], code, meta)}, set(), {})])
                cache.flush()
            self.assertEqual(set(scan_cache.ScanCache(cache.d, 'one').have), {0})

    def test_shared_header_and_compute_layouts_survive_a_damaged_neighbor(self):
        with mock.patch.object(split_config, 'PREPARE_SCAN', object()), mock.patch.object(shader_program, '_BYTES', {}), contextlib.redirect_stdout(io.StringIO()):
            v = shader_program.entry('/a', 'cs', shader_key.CTL_MAGIC + bytes(0x75c), bytes(8192), 'k')
            bad = (*v[:3], v[3][:-1], v[4])
            restored = {}
            cache = scan_cache.ScanCache(str(self.tmp / 'shared'), 'one', restore=restored.__setitem__)
            cache.add(0, [('a', b'header', set(), {})])
            cache.flush()
            for i, layout in enumerate((v, bad), 1):
                cache.add(i, [('a', {'k': (i, (*v, {0: v, 1: layout}))}, set(), {})])
                cache.flush()
            scan_cache.ScanCache(cache.d, 'one', restore=restored.__setitem__)
            self.assertEqual(set(restored), {0, 1})
            self.assertEqual(restored[0][1], b'header')
            self.assertEqual(shader_program.entry_code(restored[1][1]['k'][1][5][1]), bytes(8192))

    def test_selected_keeps_only_their_code(self):
        _, keys, _, _ = self.scan()
        keep = sorted(keys)[:1]
        with mock.patch.object(split_config, 'KEEP', set(keep)): _, sel, _, _ = self.scan()
        self.assertEqual(sorted(sel), sorted(keys), 'the same keys, so the same tables')
        for k, v in sel.items():
            self.assertEqual(v[4][:2], keys[k][4][:2], 'the same digest and record check')
            if k in keep: self.assertEqual(v[:4], keys[k][:4])
            else: self.assertEqual((len(v[2]), len(v[3]), v[4][2]), (0x60, 0x80, False), 'the first bytes only: the tables need no more')
        self.assertEqual(shader_program.ps_inputs(sel[sorted(keys)[-1]][3]), shader_program.ps_inputs(keys[sorted(keys)[-1]][3]))

    def test_progress_inside_a_large_file(self):
        out = io.StringIO()
        with mock.patch.object(split_progress, 'AT', (3, 79)), mock.patch.object(split_progress, 'LARGE', 16), contextlib.redirect_stdout(out):
            at = split_progress.InFile('x', 1000); at.t -= 5; at.now(410)
        self.assertEqual(out.getvalue(), 'progress: 3/79 41%\n')
        out = io.StringIO()
        with mock.patch.object(split_progress, 'AT', None), contextlib.redirect_stdout(out):
            at = split_progress.InFile('x', 1 << 40); at.t -= 5; at.now(10)
        self.assertEqual(out.getvalue(), '', 'not in a pool worker (J > 1)')

    def test_prepare_names_the_work_before_a_large_read_without_paths(self):
        out = io.StringIO()
        with mock.patch.object(split_config, 'PREPARE_SCAN', object()), mock.patch.object(split_progress, 'AT', (3, 79)), \
                contextlib.redirect_stdout(out):
            split_progress.InFile('/secret/game.fdata', 700 << 20)
            cache = scan_cache.ScanCache(str(self.tmp / 'secret'), 'one')
            cache.add(0, [self.scan()])
            cache.flush()
            with mock.patch.object(split_progress, 'LARGE', 1):
                resumed = scan_cache.ScanCache(cache.d, 'one')
        self.assertEqual(set(resumed.have), {0})
        self.assertIn('split: reading file 4/79 (700 MiB)', out.getvalue())
        self.assertIn('split: restoring batch 0 (', out.getvalue())
        self.assertNotIn('secret', out.getvalue())


class Signature(unittest.TestCase):
    """shader_sig agrees with same_shader, which compared the bytes of two copies"""
    def ctl(self, n=0x880, own=0x880, tail=b''):
        c = bytearray(n); c[:4] = shader_key.CTL_MAGIC; struct.pack_into('<I', c, 0x20, own); return bytes(c) + tail

    def test_agrees(self):
        code = b'\x78\x56\x34\x12' + bytes(0x60)
        a = (self.ctl(), code)
        for name, b in (('equal', (self.ctl(), code)), ('other code', (self.ctl(), code[:-1] + b'\1')),
                        ('bytes past its own length', (self.ctl(0x880, 0x800, b'xx'), code)), ('own length', (self.ctl(0x880, 0x800), code)),
                        ('other control byte', (self.ctl()[:0x100] + b'\1' + self.ctl()[0x101:], code))):
            with self.subTest(name):
                x = a if name != 'bytes past its own length' else (self.ctl(0x880, 0x800), code)
                self.assertEqual(shader_program.shader_sig(*x) == shader_program.shader_sig(*b), shader_program.same_shader(x, b))

    @mock.patch.object(split_config, 'KEY_SKIP', (0x770, 0x78))
    def test_embedded_assembly_does_not_change_the_program(self):
        code = shader_program.GFX_MAGIC + bytes(0x3fc)

        def control(tag, operands):
            text = b'!!NVfp5.0\n' + b' ' * 64 + b'MUL R0, ' + operands + b';\nEND\n'
            ctl = bytearray(self.ctl(0x900, 0x900))
            struct.pack_into('<II', ctl, 0x14, 0x848, len(text))
            struct.pack_into('<II', ctl, 0x700, 0x300, len(code))
            ctl[0x778] = tag
            ctl[0x848:0x848 + len(text)] = text
            return bytes(ctl)

        a, b = control(1, b'R1, R2'), control(2, b'R2, R1')
        key = shader_program.skey(a, code)
        self.assertEqual(key, shader_program.skey(b, code))
        for keep in (None, set()):
            with self.subTest(keep=keep), mock.patch.object(split_config, 'KEEP', keep), contextlib.redirect_stdout(io.StringIO()):
                first, second = shader_program.Shaders(), shader_program.Shaders()
                first.append(('/a', 'ps', a, code))
                second.append(('/b', 'ps', b, code))
                first.append(('/b', 'ps', b, code))
                self.assertEqual(len(first.uniq), 1)
                jobs = [('a', first.uniq, set(), {}), ('b', second.uniq, set(), {})]
                self.assertEqual(shader_split.split_tables(jobs, [], [], [], 1, {}, {}, None)['order'], [key])

        self.assertTrue(shader_program.same_shader((a, code), (b, code)))
        for offset in (0x90, 0x300):   # instruction and embedded constant
            other = code[:offset] + b'\1' + code[offset + 1:]
            self.assertNotEqual(key, shader_program.skey(a, other))
            self.assertNotEqual(shader_program.shader_sig(a, code), shader_program.shader_sig(a, other))
        for offset in (0x890, 0x8ff):   # binary data inside or after the declared listing
            other = b[:offset] + b'\1' + b[offset + 1:]
            self.assertEqual(key, shader_program.skey(other, code))
            with self.assertRaisesRegex(SystemExit, 'is the same but'):
                shader_program.Shaders().extend([('/a', 'ps', a, code), ('/c', 'ps', other, code)])

    def test_incomplete_search_rescans_only_stale_signatures(self):
        ctl, code = self.ctl(0x900, 0x900), shader_program.GFX_MAGIC + bytes(0x1ffc)
        key = shader_program.skey(ctl, code)
        with tempfile.TemporaryDirectory() as d, mock.patch.dict(os.environ, DM_SPLIT_MISSING='1'), contextlib.redirect_stdout(io.StringIO()), \
                mock.patch.object(split_config, 'PREPARE_SCAN', object()), mock.patch.object(shader_program, '_BYTES', {}):
            cache = scan_cache.ScanCache(d, 'old', jobs=['a', 'b'])
            old = shader_program.entry('/a', 'ps', ctl, code, key, sig=b'old digest including text')
            current = shader_program.entry('/b', 'ps', ctl, code, key)
            self.assertLess(len(current[3]), len(code))
            cache.add(0, [('a', {key: old}, set(), {}), ('b', {key: current}, set(), {})])
            cache.flush()
            self.assertEqual(set(scan_cache.ScanCache(d, 'new', jobs=['a', 'b']).have), {1})

    def test_a_key_twice_with_other_bytes_ends_the_split(self):
        s = shader_program.Shaders()
        ctl = self.ctl(); code = b'\x78\x56\x34\x12' + bytes(0x60)
        s.append(('/a', 'ps', ctl, code)); s.append(('/b', 'ps', ctl, code))
        self.assertEqual((len(s), len(s.uniq)), (2, 1))
        with mock.patch.object(shader_program, 'skey', return_value=next(iter(s.uniq))), self.assertRaisesRegex(SystemExit, 'is the same but'):
            s.append(('/c', 'ps', ctl, code + b'\1'))

    def test_empty_record(self):
        self.assertEqual(len(shader_program.EMPTY_RECORD), 0x38)
        self.assertIsNone(shader_program.record_problem(self.ctl(), b'\x78\x56\x34\x12' + bytes(0x60)))
        self.assertIn('control magic', shader_program.record_problem(self.ctl(), shader_key.CTL_MAGIC + bytes(0x60)))


if __name__ == '__main__':
    unittest.main()
