"""shader_split DM_SPLIT_TARGETED=1 (the phone's split, pack_android.py's): when main's build is one of the profile's, only the RomFS files its shader_map.tsv names
(a member's source reduced to its RomFS file) are scanned, and the result is kept only when its tables are the profile's byte for byte; otherwise every file is scanned,
with a line saying why. Either way the outputs are the full split's. A file that holds only shaders found earlier but pairs them anew makes the targeted pairs differ,
so that dump takes the full scan; with DM_SPLIT_RESUME a stopped fall back resumes as the full scan. No game files needed: a synthetic RomFS and profile."""
import contextlib
import io
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'app/tests'), str(REPO / 'prepare/tests')]; import prepare  # noqa: E702 (its folders)
_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '01007BB017812000'   # shader_split loads a profile at import; other tests expect no default game
import decomp, game_archives, romfs, scan_files, scan_jobs, shader_archives, shader_key, shader_program, shader_resources, time   # its magics and skey; the splits below run it as a program, on this test's own profile
if _had is None: del os.environ['DM_GAME']
else: os.environ['DM_GAME'] = _had

GAME = '0100F00DF00D0000'   # a profile only this test has (DM_GAMES_DIR)
BUILD = bytes(range(0x10, 0x20))
TABLES = ('shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv', 'pso_pairs.tsv')


def sarc(members):   # a SARC of (name, bytes) members (tools/fuzz/fuzz_shader_split.py's)
    names = b''.join(n + b'\0' + bytes(-(len(n) + 1) % 4) for n, _ in members)
    sfat = b'SFAT' + struct.pack('<HHI', 0xc, len(members), 0x65)
    data, at, offs = b'', 0, []
    for n, m in members:
        offs.append(at); data += m + bytes(-len(m) % 0x100); at = len(data)
    noff = 0
    for (n, m), o in zip(members, offs):
        sfat += struct.pack('<IIII', 0, 0x01000000 | noff // 4, o, o + len(m)); noff += len(n) + 1 + (-(len(n) + 1) % 4)
    head = 0x14 + len(sfat) + 8 + len(names); doff = (head + 0xff) & ~0xff
    d = b'SARC' + struct.pack('<HHII', 0x14, 0xfeff, doff + len(data), doff) + bytes(4) + sfat + b'SFNT' + struct.pack('<HH', 8, 0) + names
    return d + bytes(doff - len(d)) + data


def stage(sph_type, n):
    """(control section, code area) of one stage as tools/fuzz/fuzz_shader_split.py's stage makes it, with n in an instruction word so each n is another shader"""
    code = bytearray(shader_program.GFX_MAGIC + bytes(0x2c)); code += struct.pack('<I', sph_type) + bytes(0x4c); code += bytes.fromhex('0f00000000000000') * 7 + struct.pack('<Q', n)
    ctl = bytearray(0x880); ctl[:4] = shader_key.CTL_MAGIC; struct.pack_into('<I', ctl, 0x20, 0x880); struct.pack_into('<I', ctl, 0x704, len(code))
    return bytes(ctl), bytes(code)


def vs(n): return stage(0x0461, n)
def ps(n): return stage(0x1462, n)


def bnsh(v, p):
    """A BNSH of one variation: vertex v, pixel p (tools/fuzz/fuzz_shader_split.py's layout)"""
    d = bytearray(0x300); d[:8] = b'BNSH\0\0\0\0'; d[0x60:0x64] = b'grsc'
    struct.pack_into('<IQ', d, 0x7c, 1, 0x100); struct.pack_into('<Q', d, 0x110, 0x140)
    for si, desc, (ctl, code) in ((0, 0x200, v), (4, 0x240, p)):
        struct.pack_into('<Q', d, 0x148 + 8 * si, desc)
        at = len(d); d += ctl + code
        struct.pack_into('<QQII', d, desc + 8, at, at + len(ctl), len(code), len(ctl))
    struct.pack_into('<I', d, 0x1c, len(d))
    return bytes(d)


class Dictionaries(unittest.TestCase):
    def test_dictionary_without_payload(self):
        header = bytes.fromhex('37a430ec01000000')
        full = bytes.fromhex('37a430ec02000000') + b'dictionary'
        data = sarc([(b'a.zsdic', header), (b'b.zsdic', full)])
        self.assertEqual(decomp.zs_dicts(data), {2: full})   # NRO collection
        self.assertEqual(decomp.zs_dicts(data, '/Pack/ZsDic.pack.zs'), {1: header, 2: full})


class Targeted(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp()); self.addCleanup(lambda: shutil.rmtree(self.tmp))
        self.rom = self.tmp / 'romfs'
        self.write('Shader/a.bnsh', bnsh(vs(1), ps(1)))
        self.write('Shader/pack.sarc', sarc([(b'b.bnsh', bnsh(vs(2), ps(2)))]))   # a member: its source is /Shader/pack.sarc/b.bnsh#...
        for i in range(20): self.write(f'Model/m{i:02}.bin', b'no shaders here %d' % i)
        self.write('Zdup/dup.bnsh', bnsh(vs(1), ps(1)))   # only copies of shaders found earlier, paired the same way: named by no map row
        self.main = self.tmp / 'main'; self.main.write_bytes(b'NSO0' + bytes(0x3c) + BUILD + bytes(0x100 - 0x50))
        self.prof = self.tmp / 'profiles' / GAME; self.prof.mkdir(parents=True)
        self.game_tsv(BUILD.hex())

    def write(self, rel, data):
        p = self.rom / rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_bytes(data)

    def game_tsv(self, build):
        (self.prof / 'game.tsv').write_text(f'title_id\t{GAME}\nbuild\tv0\t1.0.0\tmain={build}\nshader_groups\t/Shader/=shader\nshader_note\tTest shaders\n')

    def split(self, name, targeted, resume=None, files=None):
        out = self.tmp / name
        env = dict(os.environ, DM_GAME=GAME, DM_GAMES_DIR=str(self.tmp / 'profiles'), J='1', DM_SPLIT_SELECTED='0')
        for k in ('DM_SPLIT_RESUME', 'DM_SPLIT_TARGETED', 'DM_SPLIT_FILES'): env.pop(k, None)
        if files: env['DM_SPLIT_FILES'] = str(files)
        if targeted: env['DM_SPLIT_TARGETED'] = '1'
        if resume: env['DM_SPLIT_RESUME'] = str(resume)
        r = subprocess.run([sys.executable, REPO / 'prepare/shaders/shader_split.py', self.rom, self.main, out / 'pkg', *[out / t for t in TABLES]],
                           capture_output=True, text=True, env=env)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return out, r.stdout

    def profile_from(self, out):   # the profile's tables: a full split's
        for t in TABLES: shutil.copyfile(out / t, self.prof / t)

    def same(self, a, b, counts=True):
        """counts=False: a targeted scan taken without the profile's shader_files.tsv reads no file that holds only copies (Zdup/dup.bnsh), so source-programs.tsv
        has the full scan's pairs, each counted over the files it read (shader_split.py writes it; the targeted check compares only the tables)"""
        self.assertEqual(sorted(os.listdir(a / 'pkg')), sorted(os.listdir(b / 'pkg')))
        for f in os.listdir(a / 'pkg'):
            if f == 'source-programs.tsv' and not counts:
                pa, pb = (sorted(ln.split('\t')[:2] for ln in (d / 'pkg' / f).read_text().splitlines()) for d in (a, b))
                self.assertEqual(pa, pb, f)
            else: self.assertEqual((a / 'pkg' / f).read_bytes(), (b / 'pkg' / f).read_bytes(), f)
        for t in TABLES: self.assertEqual((a / t).read_bytes(), (b / t).read_bytes(), t)

    def test_patch_deletes_last_predecoded_library(self):
        from test_uepak_deleted import pak
        from test_split_shared import archive, pixel, uepak
        library = 'Content/Old.ushaderbytecode'
        pak(self.rom / 'Game.pak', {library: archive(pixel(7))})
        job = str(self.tmp / 'job')
        uepak.job(str(self.rom), str(self.main), job)
        uepak.finish(job, str(self.tmp / 'ue_shaders'))
        pak(self.rom / 'Game_0_P.pak', {}, deleted=[library])
        out, _ = self.split('full', False)
        self.assertNotIn('/ue_shaders/Old.ushaderbytecode', (out / 'shader_map.tsv').read_text())

    def test_targeted_equals_full(self):
        full, said = self.split('full', False)
        self.assertNotIn('targeted split', said)
        self.assertIn('/Shader/pack.sarc/b.bnsh#BNSH', (full / 'shader_map.tsv').read_text())
        self.profile_from(full)
        t, said = self.split('targeted', True)
        self.assertIn('targeted split: 2 of 23 RomFS files hold the shaders', said)
        self.assertIn('progress: 2/2', said)   # the count is of the files it reads
        self.assertIn("targeted split: its tables are the profile's, byte for byte", said)
        self.same(full, t, counts=False)

    def test_older_comment_lines_still_take_the_targeted_scan(self):   # Orbitals Deluxe Edition: its map's first line named the title ID; the split now writes the game's name
        full, _ = self.split('full', False); self.profile_from(full)
        m = self.prof / 'shader_map.tsv'
        m.write_text(''.join('# an older split wrote this line\n' if ln.startswith('#') else ln for ln in m.read_text().splitlines(keepends=True)))
        t, said = self.split('targeted', True)
        self.assertIn("targeted split: its tables are the profile's, byte for byte", said)
        self.same(full, t, counts=False)
        m.write_text(m.read_text().replace('\t0\t', '\t9\t', 1))   # a data line that differs still sends the dump to the full scan
        t, said = self.split('targeted2', True)
        self.assertIn("made a shader_map.tsv that differs from the profile's", said)

    def test_a_copy_that_pairs_anew_takes_the_full_scan(self):
        self.write('Zdup/cross.bnsh', bnsh(vs(1), ps(2)))   # no shader of its own, but a pair no other file has
        full, _ = self.split('full', False); self.profile_from(full)
        self.assertIn(f'{self.key(vs(1))}\t{self.key(ps(2))}\n', (full / 'shader_pairs.tsv').read_text())
        scan = self.tmp / 'scan'
        t, said = self.split('targeted', True, scan)
        self.assertIn("not taken, the targeted scan made a shader_pairs.tsv that differs from the profile's: every file is scanned", said)
        self.assertIn('progress: 24/24', said)
        self.same(full, t)
        self.assertEqual(sorted(os.listdir(scan)), ['full', 'targeted', 'targeted.failed'])
        t2, said = self.split('again', True, scan)   # a rerun (the phone's after a stop) goes straight to the full scan, from its kept results
        self.assertIn('an earlier run on these inputs found the targeted scan', said)
        self.assertIn('resuming the split: 24 file(s) already scanned', said)
        self.assertNotIn('only these are scanned', said)
        self.same(full, t2)

    def test_the_profiles_file_list_takes_such_copies(self):   # shader_files.tsv (DM_SPLIT_FILES of a full split): every file a shader was found in, so the targeted scan reads them
        self.write('Zdup/cross.bnsh', bnsh(vs(1), ps(2)))
        full, _ = self.split('full', False, files=self.prof / 'shader_files.tsv'); self.profile_from(full)
        listed = [ln for ln in (self.prof / 'shader_files.tsv').read_text().splitlines() if not ln.startswith('#')]
        self.assertEqual(listed, ['Shader/a.bnsh', 'Shader/pack.sarc', 'Zdup/cross.bnsh', 'Zdup/dup.bnsh'])
        t, said = self.split('targeted', True)
        self.assertIn('targeted split: 4 of 24 RomFS files hold the shaders', said)
        self.assertIn("its tables are the profile's, byte for byte", said)
        self.same(full, t)

    def test_another_build_takes_the_full_scan(self):
        full, _ = self.split('full', False); self.profile_from(full)
        self.game_tsv('00' * 16)
        t, said = self.split('targeted', True)
        self.assertIn(f"targeted split: not taken, main's build {BUILD.hex()} is not one the profile was made from", said)
        self.same(full, t)

    def test_a_named_file_missing_takes_the_full_scan(self):
        full, _ = self.split('full', False); self.profile_from(full)
        (self.rom / 'Shader/a.bnsh').unlink()
        full2, _ = self.split('full2', False)
        t, said = self.split('targeted', True)
        self.assertIn("names /Shader/a.bnsh#BNSH", said); self.assertIn('and the dump has no such file: every file is scanned', said)
        self.same(full2, t)

    def test_a_build_without_optional_keys_takes_the_targeted_scan(self):   # shader_optional.tsv: Mario Kart World 1.8.0 as update 917504 lacks one shader of the map
        self.write('Shader/pack.sarc', sarc([(b'a0.bnsh', bnsh(vs(3), ps(3))), (b'b.bnsh', bnsh(vs(2), ps(2)))]))   # the extra shaders come first: later rows renumber
        full, _ = self.split('full', False); self.profile_from(full)
        gone = (self.key(vs(3)), self.key(ps(3)))
        self.assertIn(f'{gone[0]}\t{gone[1]}\n', (full / 'shader_pairs.tsv').read_text())
        self.write('Shader/pack.sarc', sarc([(b'b.bnsh', bnsh(vs(2), ps(2)))]))   # the other build's RomFS
        full2, _ = self.split('full2', False)
        t, said = self.split('without', True)
        self.assertIn('not taken, the targeted scan made a shader_map.tsv that differs', said)   # not yet optional: the full scan
        self.same(full2, t)
        (self.prof / 'shader_optional.tsv').write_text('# key <TAB> which dumps have it\n' + ''.join(f'{k}\tthe first build only\n' for k in gone))
        t, said = self.split('optional', True)
        self.assertIn("compared with the profile's tables less the 2 shader(s) of shader_optional.tsv this dump does not have", said)
        self.assertIn("its tables are the profile's, byte for byte", said)
        self.assertIn('progress: 2/2', said)
        self.same(full2, t, counts=False)
        (self.prof / 'shader_optional.tsv').write_text(f'{gone[0]}\tthe first build only\n')   # one of the two missing keys is not optional: the full scan
        t, said = self.split('half', True)
        self.assertIn('not taken', said)
        self.same(full2, t)

    def test_the_zip_probe_opens_only_wanted_files(self):   # a large RomFS (Mario Kart World: 206,326 files) is not opened file by file before the targeted scan
        files = [(str(self.tmp / 'missing' / f'f{i}'), f'f{i}') for i in range(3)] + [(str(self.rom / 'Shader/a.bnsh'), 'Shader/a.bnsh')]
        big, todo = scan_jobs.scan_jobs(files, {'Shader/a.bnsh'})   # the missing files would raise if they were opened
        self.assertEqual((big, [f[1] for f in todo]), ([], ['Shader/a.bnsh']))
        with self.assertRaises(FileNotFoundError): scan_jobs.scan_jobs(files)

    def test_scan_each_loose_file_once(self):
        # The archive probe needs its own short read. The later pass can read each file in one open.
        self.write('tiny', b'X')
        self.write('empty', b'')
        self.write('plain', b'test' * 32768)
        names = ['Shader/a.bnsh', 'Shader/pack.sarc', 'tiny', 'empty', 'plain']
        files = [(str(self.rom / r), r) for r in names]
        with mock.patch.object(scan_jobs, 'open', wraps=romfs.open) as opened, mock.patch.object(scan_files, 'open', opened), \
             mock.patch.object(scan_jobs, 'linkdata_jobs', wraps=shader_resources.linkdata_jobs) as index:
            big, todo = scan_jobs.scan_jobs(files)
            self.assertEqual((big, todo), ([], files))
            data = [scan_files.scan_file(job) for job in todo]
        self.assertEqual([len(row[1]) for row in data], [2, 2, 0, 0, 0])
        self.assertEqual([row[3] for row in data], [{}] * len(files))
        self.assertEqual([c.args[0] for c in opened.call_args_list], [p for p, _ in files] * 2)
        self.assertEqual([c.args for c in index.call_args_list], files)

    def test_scan_mounted_stream_once(self):
        from test_nup import have_zstd, write_nup
        if not have_zstd(): self.skipTest('no zstd')
        src = self.tmp / 'dump'
        member = src / 'base/romfs/unknown'
        member.parent.mkdir(parents=True)
        member.write_bytes(bnsh(vs(2), ps(2)))
        package = write_nup(src, self.tmp / 'game.nup')
        path = f'{package}:base/romfs/unknown'
        direct = scan_files.scan_file((str(member), 'unknown'))
        with mock.patch.object(scan_files, 'open', wraps=romfs.open) as opened:
            mounted = scan_files.scan_file((path, 'unknown'))
        self.assertEqual(len(direct[1]), 2)
        self.assertEqual(mounted, direct)
        opened.assert_called_once_with(path, 'rb', buffering=16)

    def test_archive_magic_reads_each_file_once(self):
        self.write('unknown', b'PDAT' + bytes(12))
        self.write('short', b'Z')
        files = [(str(self.rom / name), name) for name in ('Model/m00.bin', 'unknown', 'short')]
        import ttdat
        with mock.patch.object(scan_jobs, 'open', wraps=romfs.open) as opened, mock.patch.object(ttdat, 'open', wraps=ttdat.open) as dat:
            big, todo = scan_jobs.scan_jobs(files)
        self.assertEqual([job[1] for job in big], ['unknown'])
        self.assertEqual(todo, [files[0], files[2]])
        dat.assert_not_called()
        self.assertEqual([call.args[0] for call in opened.call_args_list], [p for p, _ in files])

    def test_archive_probe_limits_nup_read_ahead(self):
        from test_nup import have_zstd, nup, write_nup
        if not have_zstd(): self.skipTest('no zstd')
        src = self.tmp / 'dump'
        member = src / 'base/romfs/model'
        member.parent.mkdir(parents=True)
        member.write_bytes(b'MODEL123' * 512)
        package = write_nup(src, self.tmp / 'game.nup')
        files = [(f'{package}:base/romfs/model', 'model')]
        with mock.patch.object(nup._Zstd, '_prefix', autospec=True, side_effect=nup._Zstd._prefix) as prefix, \
             mock.patch.object(nup._Zstd, '_load', autospec=True, side_effect=nup._Zstd._load) as load:
            self.assertEqual(scan_jobs.scan_jobs(files), ([], files))
        load.assert_not_called()
        prefix.assert_called_once_with(mock.ANY, 8)

    def test_claimed_archive_never_reads_a_possible_dat_index(self):
        # A random read into a compressed NUP member can inflate it. The two words look like a DAT position and size.
        import ttdat
        p = str(self.rom / 'claimed.bin')
        self.write('claimed.bin', struct.pack('<II', 256, 32) + bytes(512))
        with mock.patch.object(ttdat, 'is_ttdat') as check, mock.patch.object(scan_jobs, 'kpka_jobs', return_value=([], {p})):
            self.assertEqual(scan_jobs.scan_jobs([(p, 'claimed.bin')]), ([], []))
        check.assert_not_called()

    def test_dat_signature_bounds_and_order(self):
        # One file. Both forms of the index offset point at byte 256.
        index = struct.pack('>I8siIIII', 84, b'.CC40TAD', -11, 0, 1, 2, 4) + b'one\0' + bytes(24)
        index += struct.pack('>IiIQII', 0, -11, 1, 8, 4, 4)
        def archive(word): return struct.pack('<II', word, len(index)) + bytes(248) + index
        good = archive(256)
        bad_version = good[:268] + bytes(4) + good[272:]
        data = [good, archive(0xffffffff), good[:-1], good.replace(b'.CC40TAD', bytes(8)), good[:6], bad_version]
        files = [(str(self.rom / str(i)), str(i)) for i in range(len(data))]
        for (_, rel), blob in zip(files, data): self.write(rel, blob)
        with contextlib.redirect_stdout(io.StringIO()) as log:
            big, todo = scan_jobs.scan_jobs(files)
        self.assertEqual(big, [(p, r, (shader_archives.TTDAT, (('one', 8, 4, 4, False),))) for p, r in files[:2]])
        self.assertEqual(todo, files[2:])
        self.assertEqual(log.getvalue().count('the DAT index cannot be read'), 1)
        self.assertEqual(scan_jobs.scan_jobs(files, {'1'}), ([big[1]], []))

    def test_archive_candidates_preserve_order_and_failed_zip_falls_back(self):
        heads = [game_archives.VZIP, shader_archives.CRA, shader_resources.PDAT, b'', game_archives.ZIP, shader_archives.CRA, game_archives.VZIP, shader_resources.PDAT]
        files = [(str(self.rom / str(i)), str(i)) for i in range(len(heads))]
        for (_, rel), head in zip(files, heads): self.write(rel, head)
        groups = scan_jobs.archive_candidates(files)
        self.assertEqual(groups, ([files[1], files[5]], [files[0], files[4], files[6]], [files[2], files[7]], set()))
        wanted = [files[0], files[3], files[4], files[6]]
        with contextlib.redirect_stdout(io.StringIO()) as log:
            self.assertEqual(scan_jobs.scan_jobs(wanted), ([], wanted))
        self.assertEqual(log.getvalue().count('the zip cannot be read'), 3)

    def test_the_archive_probe_prints_progress(self):   # the full scan's probe of every file counts them for the phone's card ('progress: <done>/<total>')
        files = [(str(self.rom / 'Shader/a.bnsh'), f'f{i}') for i in range(1000)]
        clock = iter(range(0, 10 ** 6))
        out = io.StringIO()
        with mock.patch.object(time, 'monotonic', lambda: next(clock)), contextlib.redirect_stdout(out): scan_jobs.archive_candidates(files)
        lines = out.getvalue().splitlines()
        self.assertTrue(lines and all(ln.startswith('progress: ') and ln.endswith('/1000') for ln in lines), lines[:3])
        out = io.StringIO()
        with contextlib.redirect_stdout(out): scan_jobs.archive_candidates(files[:999])   # a small RomFS: no lines
        self.assertEqual(out.getvalue(), '')

    def test_no_map_takes_the_full_scan(self):
        full, _ = self.split('full', False)
        t, said = self.split('targeted', True)
        self.assertIn('not taken, the profile has no shader_map.tsv', said)
        self.same(full, t)

    @staticmethod
    def key(s): return shader_program.skey(*s)


if __name__ == '__main__': unittest.main()
