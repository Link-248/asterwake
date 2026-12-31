"""shader_split: the generic program finder (generic_programs). NVN and NVN2 programs found by their own structure, in plain bytes and in zstd, zlib, gzip and LZ4 streams;
a file whose reader stopped read by the finder instead; a file no reader takes; Retro Studios' SNVN and NVN2 chunks of zstd records (Metroid Prime 4: Beyond's MaterialArchive.arc);
the game's NVN generation; the bounds. Synthetic programs only, no game files needed."""
import contextlib
import gzip
import io
import os
import random
import struct
import subprocess
import sys
import tempfile
import tracemalloc
import unittest
import zipfile
import zlib
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '010012101468C000'   # shader_split loads a profile at import; other tests expect no default game
import decomp, game_archives, scan_cache, scan_errors, scan_files, scan_jobs, shader_blob, shader_generic, shader_glslc, shader_key, shader_program, shader_retro, shader_split, shader_zip, split_config
if _had is None: del os.environ['DM_GAME']
else: os.environ['DM_GAME'] = _had
zstd = decomp.zstd_mod()

SPH1 = {'vs': 1 | 3 << 5 | 1 << 10, 'ps': 2 | 3 << 5 | 5 << 10, 'gs': 1 | 3 << 5 | 4 << 10}   # NVN SPH word 0: type, version 3, shader type
SPH2 = {'vs': 1 | 4 << 5 | 1 << 10, 'ps': 2 | 4 << 5 | 5 << 10}   # NVN2's, version 4 (Metroid Prime 4: Beyond's)


def nvn1(st, tag, n=0x100, own=0x880, extra=0):
    """An NVN program stage: (control section, code area). extra: bytes GLSLC puts after the section (+0x7e8 / +0x7ec)"""
    ctl = bytearray(own + extra); ctl[:4] = shader_key.CTL_MAGIC; struct.pack_into('<I', ctl, 4, 1); struct.pack_into('<I', ctl, 0x20, own); struct.pack_into('<I', ctl, 0x704, n)
    if extra: struct.pack_into('<II', ctl, 0x7e8, own, extra)
    code = bytearray(n)
    if st == 'cs': code[:4] = shader_program.CS_MAGIC; struct.pack_into('<3I', ctl, 0x748, 64, 1, 1)
    else: code[:4] = shader_program.GFX_MAGIC; struct.pack_into('<I', code, 0x30, SPH1[st])
    code[-4:] = struct.pack('<I', tag); ctl[0x7c0:0x7c4] = struct.pack('<I', tag)
    return bytes(ctl), bytes(code)


def nvn2(st, tag, n=0x200, own=0xd8):
    """An NVN2 program stage: a control section (version 0xc9, its length at +0x30, the code area's at +0x44, the stage byte at +0x56) and a code area (an SPH, no header)"""
    ctl = bytearray(own); ctl[:4] = shader_key.CTL_MAGIC; struct.pack_into('<I', ctl, 4, 0xc9); struct.pack_into('<I', ctl, 0x30, own); struct.pack_into('<I', ctl, 0x44, n)
    ctl[0x56] = {'vs': 0, 'ps': 1, 'cs': 5}[st]
    code = bytearray(n)
    if st == 'cs': struct.pack_into('<3I', ctl, 0x58, 32, 1, 1); code[:4] = b'\xc3\x79\x04\x00'
    else: struct.pack_into('<I', code, 0, SPH2[st])
    code[-4:] = struct.pack('<I', tag); ctl[0x40:0x44] = struct.pack('<I', tag)
    return bytes(ctl), bytes(code)


def record(stages, align=1):
    """A record: the code areas back to back, then the control sections back to back (each starting at the next multiple of align)"""
    out = b''.join(code for _, code in stages)
    for ctl, _ in stages: out += bytes(-len(out) % align) + ctl
    return out


def keys(stages): return {shader_program.skey(ctl, code) for ctl, code in stages}


def junk(n, seed=1): return random.Random(seed).randbytes(n)


def found_keys(progs): return {shader_program.skey(c, k) for _, _, c, k in progs}


class Streams(unittest.TestCase):
    def test_nvn2_record_in_zstd_frames(self):
        # Metroid Prime 4: Beyond's records: a zstd frame with the record, then an empty frame
        prog = [nvn2('vs', 1), nvn2('ps', 2)]
        d = junk(300) + zstd.compress(record(prog)) + zstd.compress(b'') + junk(300, 2)
        progs, short = shader_generic.generic_programs(d, '/a.arc')
        self.assertIsNone(short)
        self.assertEqual(found_keys(progs), keys(prog))
        self.assertEqual({st for _, st, _, _ in progs}, {'vs', 'ps'})
        self.assertTrue(all(w.endswith('#var') and '#FOUND@' in w for w, *_ in progs))
        self.assertEqual(shader_program.var_pairs(progs), {tuple(shader_program.skey(*s) for s in prog)})

    def test_nvn1_record_in_zlib_and_gzip_with_aligned_sections(self):
        # a control section with data after it (0x88c bytes) and the next one at the following 16 bytes, as Metroid Prime 4's SNVN records
        prog = [nvn1('vs', 3, extra=0xc), nvn1('ps', 4)]
        for wrap in (zlib.compress, gzip.compress):
            with self.subTest(wrap.__module__):
                progs, short = shader_generic.generic_programs(junk(64) + wrap(record(prog, 16)) + junk(64), '/b.bin')
                self.assertIsNone(short); self.assertEqual(found_keys(progs), keys(prog))

    def test_lone_compute_record_is_a_whole_stream(self):
        # a compute program's code has no header or SPH to check: taken when the record is the whole decoded stream
        for prog in ([nvn2('cs', 5)], [nvn1('cs', 6)]):
            with self.subTest(gen=shader_key.nvn2_ctl(prog[0][0])):
                progs, short = shader_generic.generic_programs(zstd.compress(record(prog)), '/c.bin')
                self.assertIsNone(short); self.assertEqual([(st, shader_program.skey(c, k)) for _, st, c, k in progs], [('cs', shader_program.skey(*prog[0]))])

    @unittest.skipUnless(__import__('importlib').util.find_spec('lz4'), 'no lz4 module')
    def test_lz4_frame(self):
        import lz4.frame
        prog = [nvn2('vs', 7), nvn2('ps', 8)]
        progs, short = shader_generic.generic_programs(junk(50) + lz4.frame.compress(record(prog)) + junk(50), '/d.bin')
        self.assertIsNone(short); self.assertEqual(found_keys(progs), keys(prog))

    def test_stream_in_a_stream(self):
        prog = [nvn2('vs', 9), nvn2('ps', 10)]
        progs, short = shader_generic.generic_programs(zlib.compress(junk(100) + zstd.compress(record(prog))), '/e.bin')
        self.assertIsNone(short); self.assertEqual(found_keys(progs), keys(prog))

    def test_chance_matches_find_nothing(self):
        d = junk(1 << 20, 3) + b'\x78\x9c' * 64 + b'\x28\xb5\x2f\xfd' * 4
        self.assertEqual(shader_generic.generic_programs(d, '/f.bin'), ([], None))

    def test_damaged_stream_is_not_finished(self):
        # a gzip whose check value is wrong after its programs decode: not a chance match, so the part counts as not finished
        g = bytearray(gzip.compress(record([nvn2('vs', 60), nvn2('ps', 61)]))); g[-8] ^= 1
        self.assertIn('shows programs and stops decoding', shader_generic.generic_programs(junk(40) + g, '/q.bin')[1])

    @unittest.skipUnless(__import__('importlib').util.find_spec('lz4'), 'no lz4 module')
    def test_lz4_frame_length_takes_its_checksum(self):
        import lz4.frame
        f = lz4.frame.compress(record([nvn2('vs', 62), nvn2('ps', 63)]), content_checksum=True)
        self.assertEqual(shader_generic.gen_decode(memoryview(f + b'tail'), 1 << 20)[1], len(f))

    def test_streams_without_a_sign_are_not_decoded_whole(self):
        with mock.patch.object(shader_generic, 'gen_buffer', wraps=shader_generic.gen_buffer) as buf:
            self.assertEqual(shader_generic.generic_programs(zstd.compress(bytes(1 << 20)), '/g.bin'), ([], None))
        self.assertEqual(buf.call_count, 1)   # the file itself only: the stream of zeros showed no sign of programs


class Bounds(unittest.TestCase):
    def check_stream_peak(self, pack):
        size = 12 << 20
        data = record([nvn1('vs', 21), nvn1('ps', 22)]).ljust(size, b'\0')
        packed = pack(data)
        for cap in (size, size - 13):
            with self.subTest(codec=pack.__module__, cap=cap):
                tracemalloc.start()
                try:
                    decoded, n = shader_generic.gen_decode(memoryview(packed + b'tail'), cap)
                    peak = tracemalloc.get_traced_memory()[1]
                finally: tracemalloc.stop()
                self.assertIs(type(decoded), bytes)
                self.assertEqual((decoded, n), (data[:cap], len(packed) if cap == size else None))
                self.assertLess(peak, size * 3 // 2)

    def test_stream_peak(self):
        for pack in (zlib.compress, gzip.compress, zstd.compress): self.check_stream_peak(pack)

    @unittest.skipUnless(__import__('importlib').util.find_spec('lz4'), 'no lz4 module')
    def test_linked_frame_peak(self):
        import lz4.frame
        self.check_stream_peak(lz4.frame.compress)

    def test_cut_stream_reuses_the_decoded_prefix(self):
        d = b'data' + zlib.compress(shader_key.CTL_MAGIC + bytes(3 << 20))[:-1]
        state = shader_generic.GenState(len(d), False)
        with mock.patch.object(shader_generic, 'gen_feed', wraps=shader_generic.gen_feed) as feed:
            self.assertFalse(shader_generic.gen_streams(d, '/data', state, 0))
        self.assertEqual(state.short, ['/data@0x4: a stream that ends before its end'])
        self.assertEqual(feed.call_count, 2)   # the sniff and the full attempt

    def test_cut_deflate_drains_the_last_match(self):
        data = record([nvn1('vs', 4), nvn1('ps', 5)]).ljust((1 << 20) + 1, b'0')
        packed = gzip.compress(data)[:-9]
        expected = zlib.decompressobj(31).decompress(packed)
        self.assertEqual(shader_generic.gen_decode(memoryview(packed), len(data)), (expected, None))

    def test_budget(self):
        d = zstd.compress(shader_key.CTL_MAGIC + bytes(8 << 20))   # a sign at its start, then 8 MiB of zeros from a few hundred bytes
        with mock.patch.object(shader_generic, 'GEN_FLOOR', 1 << 20), mock.patch.object(shader_generic, 'GEN_SPACE', 1):
            progs, short = shader_generic.generic_programs(d, '/h.bin')
        self.assertEqual(progs, []); self.assertIn('decode to more than 1 times the file', short)

    def test_largest_stream(self):
        with mock.patch.object(shader_generic, 'GEN_STREAM', 1 << 20):
            _, short = shader_generic.generic_programs(zstd.compress(shader_key.CTL_MAGIC + bytes(2 << 20)), '/i.bin')
        self.assertIn('decodes to more than 1 MiB', short)

    def test_streams_over_the_cap_spend_the_budget(self):
        # each stream larger than GEN_STREAM is charged what it decoded: the file's budget ends the scan, not one full decode per stream
        d = b''.join(zstd.compress(shader_key.CTL_MAGIC + bytes(5000)) for _ in range(5))
        with mock.patch.object(shader_generic, 'GEN_SNIFF', 64), mock.patch.object(shader_generic, 'GEN_STREAM', 4096), mock.patch.object(shader_generic, 'GEN_SPACE', 0), \
             mock.patch.object(shader_generic, 'GEN_FLOOR', 10000), mock.patch.object(shader_generic, 'gen_decode', wraps=shader_generic.gen_decode) as dec:
            progs, short = shader_generic.generic_programs(d, '/r.bin')
        self.assertEqual(progs, []); self.assertIn('decode to more than 0 times the file', short)
        self.assertEqual(sum(c.args[1] > 64 for c in dec.call_args_list), 3)

    def test_frame_with_a_dictionary_this_split_lacks(self):
        d = junk(40) + decomp.ZSTD_MAGIC + bytes([0x01, 0x58, 7]) + junk(200, 8)   # a frame header: a 1-byte dictionary ID (7) after the window descriptor
        with mock.patch.object(decomp, 'ZDICTS', {}):
            self.assertIn('naming dictionary 7', shader_generic.generic_programs(d, '/z.bin')[1])

    def test_chance_frame_naming_a_dictionary_is_not_a_stream(self):
        # zstd's magic by chance in compressed bytes (Metroid Prime 4's 3.85 GB DuplicateData.pak): its "first block" has the reserved type 3, so no frame is there
        d = junk(40) + decomp.ZSTD_MAGIC + bytes([0x01, 0x58, 7]) + bytes([0x06, 0, 0]) + junk(200, 8)
        with mock.patch.object(decomp, 'ZDICTS', {}):
            self.assertEqual(shader_generic.generic_programs(d, '/z.bin'), ([], None))

    def test_nesting(self):
        prog = [nvn2('vs', 11), nvn2('ps', 12)]
        d = record(prog)
        for _ in range(shader_generic.GEN_NEST + 1): d = zstd.compress(d)
        progs, short = shader_generic.generic_programs(d, '/j.bin')
        self.assertEqual(progs, []); self.assertIn('nested more than', short)


class Loose(unittest.TestCase):
    def test_sections_before_their_code(self):
        # control section, code area, control section, code area of equal lengths: each control section takes the code after it, not its neighbour's before it
        a, b = nvn1('vs', 13), nvn1('ps', 14)
        progs, short = shader_generic.generic_programs(junk(32) + a[0] + a[1] + b[0] + b[1], '/k.bin')
        self.assertIsNone(short); self.assertEqual(found_keys(progs), keys([a, b]))

    def test_sections_after_their_code(self):
        a, b = nvn1('vs', 15), nvn1('ps', 16)
        progs, short = shader_generic.generic_programs(junk(32) + a[1] + a[0] + junk(48, 4) + b[1] + b[0], '/l.bin')
        self.assertIsNone(short); self.assertEqual(found_keys(progs), keys([a, b]))
        self.assertTrue(all('#var' not in w for w, *_ in progs))   # lone stages: single-stage programs (separable_pairs)

    def test_nvn2_sph_must_match_the_stage_byte(self):
        ctl, code = nvn2('vs', 17)
        wrong = struct.pack('<I', SPH2['ps']) + code[4:]
        self.assertEqual(shader_generic.generic_programs(junk(32) + ctl + wrong, '/m.bin')[0], [])

    def test_nvn2_sph_must_match_on_a_records_exact_layout(self):
        ctl, code = nvn2('vs', 64)
        progs, short = shader_generic.generic_programs(zstd.compress(record([(ctl, struct.pack('<I', SPH2['ps']) + code[4:])])), '/s.bin')
        self.assertEqual(progs, []); self.assertIn('1 control section(s) with no code area', short)

    def test_a_tie_leaves_the_sections_both_sides_pair(self):
        # code, control, code, control, code of equal lengths: each control section's code area could be before or after it, so neither is taken
        a, b, c = nvn1('vs', 65), nvn1('ps', 66), nvn1('vs', 67)
        progs, short = shader_generic.generic_programs(junk(32) + a[1] + a[0] + b[1] + b[0] + c[1], '/t.bin')
        self.assertEqual(progs, []); self.assertIn('2 control section(s) with no code area', short)

    def test_section_without_code_is_counted(self):
        ctl, _ = nvn1('vs', 18)
        progs, short = shader_generic.generic_programs(junk(32) + ctl + junk(32, 5), '/n.bin')
        self.assertEqual(progs, []); self.assertIn('1 control section(s) with no code area', short)

    def test_sections_a_reader_took_are_left(self):
        a = nvn1('vs', 19)
        self.assertEqual(shader_generic.generic_programs(a[0] + a[1], '/o.bin', readers=False, known={shader_program.key_ctl(a[0])}), ([], None))


class Generation(unittest.TestCase):
    def test_the_games_generation_only(self):
        one, two = [nvn1('vs', 20), nvn1('ps', 21)], [nvn2('vs', 22), nvn2('ps', 23)]
        d = zstd.compress(record(one, 16)) + zstd.compress(record(two))
        for gen, want in (('1', one), ('2', two), ('', one + two)):
            with self.subTest(gen=gen), mock.patch.dict(os.environ, {'DM_SPLIT_NVN': gen}), contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(found_keys(shader_generic.generic_programs(d, '/p.arc')[0]), keys(want))

    def test_the_other_generations_sections_are_not_lost(self):
        two = [nvn2('vs', 68), nvn2('ps', 69)]
        d = junk(32) + nvn1('vs', 70)[0] + junk(32, 9) + zstd.compress(record(two))
        with mock.patch.dict(os.environ, {'DM_SPLIT_NVN': '2'}):
            self.assertEqual((found_keys(shader_generic.generic_programs(d, '/u.arc')[0]), shader_generic.generic_programs(d, '/u.arc')[1]), (keys(two), None))


def zip_nvn2(st, tag, **kwargs):
    ctl, code = nvn2(st, tag, **kwargs)
    ctl = bytearray(ctl)
    struct.pack_into('<I', ctl, 0x38, len(code))
    struct.pack_into('<I', ctl, 0x40, len(code))
    return bytes(ctl), code


def zip_bahs(ctl, code):
    """One NVN2 program with its own control and 256-byte aligned code region."""
    d = bytearray(0x400)
    d[:4] = b'BAHS'
    struct.pack_into('<II', d, 0x18, len(code), len(d))
    struct.pack_into('<IIIi', d, 0x100, 0, 0, len(ctl), 0x68)
    d[0x168:0x168 + len(ctl)] = ctl
    return bytes(d) + code


class ZipRecords(unittest.TestCase):
    def scan(self, members, gen, generic=True, prefix=b''):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'data'
            with path.open('wb') as stream:
                stream.write(prefix)
                with zipfile.ZipFile(stream, 'w', zipfile.ZIP_DEFLATED) as z:
                    for i, data in enumerate(members): z.writestr(str(i), data)
            with mock.patch.object(split_config, 'GENERIC', generic), mock.patch.dict(os.environ, DM_SPLIT_NVN=gen):
                jobs, files = scan_jobs.scan_jobs([(str(path), 'data')])
                self.assertFalse(files)
                names = tuple(n for _, _, (_, ns) in jobs for n in ns)
                self.assertEqual(len(names), len(members))
                _, found, pairs, extra = scan_files.scan_file((str(path), 'data', (game_archives.ZIP, names)))
                self.assertEqual(extra, {})
                return set(found), pairs

    def test_whole_records_keep_each_pair_and_only_the_selected_generation(self):
        for gen, make, other in (('1', nvn1, zip_nvn2), ('2', zip_nvn2, nvn1)):
            v, p, q, c = make('vs', 1), make('ps', 2), make('ps', 3), make('cs', 4, n=0x200)
            members = [record([v, p], 16), record([v, q], 16), record([c]), record([other('vs', 5), other('ps', 6)])]
            for prefix in (b'', game_archives.VZIP):
                with self.subTest(gen=gen, prefix=prefix):
                    self.assertEqual(self.scan(members, gen, prefix=prefix),
                                     (keys([v, p, q, c]), {(shader_program.skey(*v), shader_program.skey(*ps)) for ps in (p, q)}))
            self.assertEqual(self.scan(members, gen, generic=False), (set(), set()))

    def test_partial_or_invalid_record_is_not_a_zip_program(self):
        stages = [zip_nvn2('vs', 1), zip_nvn2('ps', 2)]
        good = record(stages)
        wrong_stage = record([(stages[0][0], stages[1][1]), stages[1]])
        embedded = good[:64] + b'BTCDBTCD' + good[72:]
        self.assertEqual(self.scan([good[:-1], b'x' + good, good + b'x', wrong_stage, embedded, record([zip_nvn2('cs', 7)])[:-1]], '2'),
                         (set(), set()))
        self.assertEqual(self.scan([record([nvn1('vs', 1), stages[1]])], ''), (set(), set()))

    def test_instruction_and_compute_control_bounds(self):
        ctl, code = zip_nvn2('vs', 1)
        for length in (0, 0x80, len(code) + 16):
            invalid = ctl[:0x38] + struct.pack('<I', length) + ctl[0x3c:]
            with self.subTest(length=length):
                self.assertEqual(self.scan([record([(invalid, code), zip_nvn2('ps', 2)])], '2'), (set(), set()))
        self.assertEqual(self.scan([record([zip_nvn2('cs', 3, own=0x68)])], '2'), (set(), set()))
        ctl, code = nvn1('cs', 4, n=0x120)
        self.assertEqual(self.scan([record([(ctl, code[:0x34] + b'x' + code[0x35:])]), record([nvn1('cs', 0)])], '1'), (set(), set()))

    def test_structured_reader_wins_in_either_member_order(self):
        from prepare.tests.test_split_targeted import bnsh
        ctl, code = nvn1('vs', 73, own=0x900)
        pixel = nvn1('ps', 74)
        named = bnsh((ctl, code), pixel)
        raw = record([(ctl[:-1] + b'\1', code)])   # same key, different signature
        pair = (shader_program.skey(ctl, code), shader_program.skey(*pixel))
        for members in ([raw, named], [named, raw]):
            with contextlib.redirect_stdout(io.StringIO()) as log:
                self.assertEqual(self.scan(members, '1'), (set(pair), {pair}))
                self.assertIn('this copy is left out', log.getvalue())

    def check_partitions(self, members, stages, expected, programs=()):
        # Keep the names stable when reversing the ZIP directory. Exercise the actual jobs, not a flattened member list.
        pair_counts = {(shader_program.skey(*v), shader_program.skey(*p)): 1 for v, p in expected}
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(split_config, 'GENERIC', True), mock.patch.dict(os.environ, DM_SPLIT_NVN='1'):
            path = Path(tmp) / 'data.zip'
            for order in (members, members[::-1]):
                with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
                    for name, data in order: z.writestr(name, data)
                for parts in (1, 2, 64):
                    with self.subTest(first=order[0][0], parts=parts), contextlib.redirect_stdout(io.StringIO()):
                        jobs, _ = shader_zip.zip_jobs([(str(path), 'data')], parts=parts)
                        if parts != 2: self.assertEqual(len(jobs), 1 if parts == 1 else len(members))
                        t = shader_split.split_tables([], jobs, [], [], 1, {}, {}, None)
                        self.assertFalse(t['bad'])
                        self.assertEqual(set(t['keys']), keys(stages))
                        self.assertEqual(t['pairs'].splitlines()[1:], ['\t'.join(pair) for pair in sorted(pair_counts)])
                        self.assertEqual(t['source_pairs'], pair_counts)
                        self.assertEqual(t['stage_programs'], {p: 1 for p in programs})
                        self.assertEqual(t['pso'].splitlines()[1:], [])
                        for s in expected[0]:
                            self.assertIn('#BNSH@', t['keys'][shader_program.skey(*s)][0])

    def test_rejected_copy_cannot_supply_either_end_of_a_pair(self):
        from prepare.tests.test_split_targeted import bnsh
        v, p = nvn1('vs', 73, own=0x900), nvn1('ps', 74, own=0x900)
        named = ('named', bnsh(v, p))
        for i, other in enumerate((nvn1('ps', 75), nvn1('vs', 76))):
            ctl, code = (v, p)[i]
            rejected = (ctl[:-1] + b'\1', code)
            program = [rejected, other] if i == 0 else [other, rejected]
            self.check_partitions([named, ('raw', record(program))], [v, p, other], [(v, p)])

    def test_matching_raw_variations_survive_a_collision_across_jobs(self):
        from prepare.tests.test_split_targeted import bnsh
        v = nvn1('vs', 73, own=0x900)
        p, q, r = (nvn1('ps', i) for i in (74, 75, 76))
        bad = (v[0][:-1] + b'\1', v[1])
        members = [('bad', record([bad, r])), ('good', record([v, q])), ('named', bnsh(v, p))]
        self.check_partitions(members, [v, p, q, r], [(v, p), (v, q)])

    def test_only_the_matching_geometry_program_survives_across_jobs(self):
        from prepare.tests.test_split_targeted import bnsh
        v = nvn1('vs', 73, own=0x900)
        p, q, g = nvn1('ps', 74), nvn1('ps', 75), nvn1('gs', 76)
        bad = (v[0][:-1] + b'\1', v[1])
        members = [('bad', record([bad, g, p])), ('good', record([v, g, q])), ('named', bnsh(v, p))]
        program = shader_program.skey(*v), shader_program.skey(*g), '0', '0', shader_program.skey(*q)
        self.check_partitions(members, [v, g, p, q], [(v, p), (v, q)], [program])

    def test_matching_loose_single_stage_keeps_its_original_source(self):
        from prepare.tests.test_split_targeted import bnsh
        v, p = nvn1('vs', 73), nvn1('ps', 74)
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(split_config, 'GENERIC', True), mock.patch.dict(os.environ, DM_SPLIT_NVN='1'):
            files = []
            for rel, data in [('loose', record([v])), ('named', bnsh(v, p))]:
                path = Path(tmp) / rel
                path.write_bytes(data)
                files.append((str(path), rel))
            with contextlib.redirect_stdout(io.StringIO()):
                t = shader_split.split_tables([], [], files, [], 1, {}, {}, None)
            self.assertFalse(t['bad'])
            self.assertIn('/loose#FOUND@', t['keys'][shader_program.skey(*v)][0])
            self.assertEqual(t['source_pairs'], {(shader_program.skey(*v), shader_program.skey(*p)): 1})

    def test_only_matching_sources_count_after_resume(self):
        from prepare.tests.test_split_targeted import bnsh
        v = nvn1('vs', 73, own=0x900)
        p, q = nvn1('ps', 74), nvn1('ps', 75)
        bad = (v[0][:-1] + b'\1', v[1])
        good, wrong = record([v, q]), record([bad, q])
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(split_config, 'GENERIC', True), mock.patch.dict(os.environ, DM_SPLIT_NVN='1'):
            jobs = []
            # 'a' needs the second copy to be confirmed, 'b' has no matching observation, 'c' supplies the pair twice.
            for rel, parts in [('a', [wrong, good]), ('b', [wrong]), ('c', [good, good]), ('d', [bnsh(v, p)])]:
                path = Path(tmp) / rel
                with zipfile.ZipFile(path, 'w') as z:
                    for i, data in enumerate(parts): z.writestr(str(i), data)
                jobs.extend(shader_zip.zip_jobs([(str(path), rel)], parts=64 if rel == 'c' else 1)[0])
            with contextlib.redirect_stdout(io.StringIO()):
                for warm in (False, True):
                    cache = scan_cache.ScanCache(Path(tmp) / 'cache', 'same-jobs')
                    self.assertEqual(len(cache.have), len(jobs) if warm else 0)
                    t = shader_split.split_tables([], jobs, [], [], 1, {}, {}, cache)
                    self.assertFalse(t['bad'])
                    self.assertEqual(t['source_pairs'], {(shader_program.skey(*v), shader_program.skey(*p)): 1, (shader_program.skey(*v), shader_program.skey(*q)): 2})

    def compute_splits(self, members):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(split_config, 'GENERIC', True), mock.patch.dict(os.environ, DM_SPLIT_NVN='2'):
            for order in (members, members[::-1]):
                for mode in ('one', 'ranges', 'files'):
                    paths = []
                    for group in ([[m] for m in order] if mode == 'files' else [order]):
                        path = Path(tmp) / (group[0][0] + '.zip')
                        with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
                            for name, data in group: z.writestr(name, data)
                        paths.append((str(path), path.name))
                    jobs, _ = shader_zip.zip_jobs(paths, parts=64 if mode == 'ranges' else 1)
                    self.assertEqual(len(jobs), 1 if mode == 'one' else len(order))
                    with contextlib.redirect_stdout(io.StringIO()):
                        yield jobs

    def test_structured_compute_layout_wins_across_files_and_ranges(self):
        ctl, code = zip_nvn2('cs', 33, n=0x100, own=0xe0)
        key = shader_program.skey(ctl, code)
        other = ctl[:0x58] + struct.pack('<I', 64) + ctl[0x5c:]
        self.assertEqual(key, shader_program.skey(other, code))
        for chosen, raw in ((other, [ctl]), (ctl, [other]), (ctl, [ctl, other]), (other, [ctl, other])):
            members = [(f'raw{i}', record([(c, code)])) for i, c in enumerate(raw)] + [('named', zip_bahs(chosen, code))]
            for jobs in self.compute_splits(members):
                t = shader_split.split_tables([], jobs, [], [], 1, {}, {}, None)
                self.assertFalse(t['bad'])
                self.assertIn('#BAHS@', t['keys'][key][0])
                self.assertEqual(t['keys'][key][2:4], (chosen, code))
                self.assertEqual({v[2] for v in t['compute_variants'][key]}, {ctl, other})

    def test_equal_priority_compute_layouts_cannot_publish_an_arbitrary_record(self):
        ctl, code = zip_nvn2('cs', 33, n=0x100, own=0xe0)
        key = shader_program.skey(ctl, code)
        for at in (0x58, 0x5c, 0x60, 0x64, 0xa9, 0xaa, 0xb1, 0xb2, 0xb3, 0xb4, 0xb5, 0xba, 0xbb):
            other = ctl[:at] + bytes([ctl[at] + 1]) + ctl[at + 1:]
            for encode in (lambda c, k: record([(c, k)]), zip_bahs):
                members = [('a', encode(ctl, code)), ('b', encode(other, code))]
                for jobs in self.compute_splits(members):
                    if encode is not zip_bahs:
                        # Left out and reported: neither record is picked, and the other shaders are kept
                        t = shader_split.split_tables([], jobs, [], [], 1, {}, {}, None)
                        self.assertNotIn(key, t['keys'])
                        self.assertNotIn(key, t['facts'])
                        self.assertEqual(len(t['bad']), 1)
                        self.assertIn(f'ambiguous NVN2 compute layouts for key {key}', t['bad'][0])
                        continue
                    t = shader_split.split_tables([], jobs, [], [], 1, {}, {}, None)
                    self.assertNotIn(key, t['keys'])
                    self.assertEqual(len(t['keys']), 2)
                    for c in (ctl, other):
                        self.assertEqual(t['keys'][shader_key.compute_key(key, c)][2:4], (c, code))

    def test_compute_layouts_in_main_and_dumps(self):
        ctl, code = zip_nvn2('cs', 33, n=0x100)
        other = ctl[:0x58] + struct.pack('<I', 1) + ctl[0x5c:]
        a = ('/main/a', 'cs', ctl, code)
        b = ('/main/b', 'cs', other, code)
        saved = [('/nvn_shdump/a', *a[1:]), ('/nvn_shdump/b', *b[1:])]
        with mock.patch.object(split_config, 'GENERIC', True):
            for main, dumps in (([a, b, a], []), ([a], saved), ([], saved)):
                # The last copy still wins within a layout. Both layouts survive merging.
                first = shader_program.last_entries(main)
                t = shader_split.split_tables([('main', first, set(), {})], [], [], dumps, 1, {}, {}, None)
                self.assertEqual(set(t['keys']), {shader_program.skey(c, code, True) for c in (ctl, other)})
                if main: self.assertEqual(t['keys'][shader_program.skey(ctl, code, True)][0], a[0])

    def test_structured_layout_package_reorder(self):
        import prepare_shaders as prep
        from vk_package import locate, record_key
        ctl, code = zip_nvn2('cs', 33, n=0x100, own=0xe0)
        base = shader_program.skey(ctl, code)
        other = ctl[:0x58] + struct.pack('<I', 1) + ctl[0x5c:]
        members = [('a', zip_bahs(ctl, code)), ('b', zip_bahs(other, code))]
        borrowed = shader_program.skey
        self.assertEqual(record_key(shader_program.package_record(ctl, code), borrowed), base)
        expected = None
        for jobs in self.compute_splits(members):
            t = shader_split.split_tables([], jobs, [], [], 1, {}, {}, None)
            self.assertNotIn(base, t['keys'])
            self.assertEqual(len(t['keys']), 2)
            if expected is not None: self.assertEqual(t['facts'], expected)
            expected = t['facts']
            with tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                pkg = d / 'pkg'
                shader_split.write_outputs(t, pkg, *(d / k for k in ('map', 'facts', 'pairs', 'extra')))
                rows = {(row[0], row[1]): row for row in t['rows']}
                self.assertEqual(set(prep.record_hashes(pkg, rows)), set(t['keys']))
                files = {}
                for path in pkg.glob('*.bin'):
                    files[path.name] = [b'BTCDBTCD' + r for r in path.read_bytes().split(b'BTCDBTCD')[1:]]
                loc = {}
                for (name, i), row in rows.items():
                    key = row[3]
                    rec = files[name][i]
                    self.assertEqual(record_key(rec, borrowed), key)
                    self.assertEqual(shader_key.compute_key(base, rec[-len(ctl):]), key)
                    loc[key] = ('cs_wrong.bin', i)
                found, bad = locate(list(loc), loc, files, borrowed)
                self.assertEqual(bad, [])
                self.assertEqual(found, {row[3]: off for off, row in rows.items()})
                self.assertEqual(locate([base], {base: ('cs_wrong.bin', 0)}, files, borrowed)[0], {})
                self.assertIn('"local":[1,1,1]', t['facts'])
                self.assertIn('"local":[32,1,1]', t['facts'])

    def test_selected_compute_layout_keeps_its_code(self):
        import shader_seed as seed
        ctl, code = zip_nvn2('cs', 33, n=0x100, own=0xe0)
        base = shader_program.skey(ctl, code)
        other = ctl[:0x58] + struct.pack('<I', 1) + ctl[0x5c:]
        a, b = shader_key.compute_key(base, ctl), shader_key.compute_key(base, other)
        members = [('a', zip_bahs(ctl, code)), ('b', zip_bahs(other, code))]
        with mock.patch.object(split_config, 'KEEP', {b}):
            for jobs in self.compute_splits(members):
                t = shader_split.split_tables([], jobs, [], [], 1, {}, {}, None)
                self.assertFalse(t['keys'][a][4][2])
                self.assertTrue(t['keys'][b][4][2])
                self.assertEqual(t['keys'][b][3], code)
        with mock.patch.object(split_config, 'GENERIC', True):
            found = shader_program.Shaders()
            found.extend([('a', 'cs', ctl, code), ('b', 'cs', other, code)])
            seed.include_layouts(found.uniq, {b})
            self.assertEqual(seed.record(b, found.uniq[b]), (other[:0xd8], code))
            self.assertIsNone(seed.record(a, found.uniq[b]))

    def test_compute_layout_key_bounds(self):
        ctl, code = zip_nvn2('cs', 33, n=0x100, own=0xe0)
        base = shader_program.skey(ctl, code)
        a = ctl[:0x64] + b'\x01' + ctl[0x65:]
        b = ctl[:0x64] + b'\x10' + ctl[0x65:-1] + b'x'
        self.assertEqual(shader_key.compute_key(base, a), shader_key.compute_key(base, b))
        for bad in (ctl[:0xbb], ctl[:0x56] + b'\x00' + ctl[0x57:], ctl[:0x58] + bytes(4) + ctl[0x5c:], ctl[:0x64] + b'\xff' * 4 + ctl[0x68:]):
            self.assertIsNone(shader_key.compute_key(base, bad))
        self.assertIsNone(shader_key.compute_key(base, nvn1('cs', 1)[0]))

    def test_compute_padding_and_equivalent_shared_sizes_are_not_variants(self):
        ctl, code = zip_nvn2('cs', 33, n=0x100, own=0xe0)
        a = ctl[:0x64] + b'\x01' + ctl[0x65:]
        b = ctl[:0x64] + b'\x10' + ctl[0x65:-1] + b'x'
        for jobs in self.compute_splits([('a', record([(a, code)])), ('b', record([(b, code)]))]):
            t = shader_split.split_tables([], jobs, [], [], 1, {}, {}, None)
            self.assertFalse(t['bad'])
            self.assertEqual(len(t['keys']), 1)
            self.assertIn('"shared":16', t['facts'])
            self.assertFalse(t.get('compute_variants'))

    def test_raw_compute_controls_share_one_code_area(self):
        ctl, code = zip_nvn2('cs', 33, n=0x100, own=0xe0)
        other = ctl[:0x58] + struct.pack('<I', 64) + ctl[0x5c:]
        jobs = self.compute_splits([('a', record([(ctl, code)])), ('b', record([(other, code)]))])
        with contextlib.closing(jobs):
            (path, rel, (_, names)), = next(jobs)
            out = []
            shader_zip.zip_shaders(path, rel, names, out, scan_errors.Lost())
            self.assertEqual([v[2] for v in out], [ctl, other])
            self.assertIs(out[0][3], out[1][3])

    def test_last_control_with_extra_data_and_bounded_tail_probe(self):
        cs = nvn1('cs', 81, n=0x120, own=0xffff, extra=0xffff)
        self.assertEqual(self.scan([record([cs])], '1'), (keys([cs]), set()))
        with mock.patch.object(shader_generic, 'gen_loose', side_effect=AssertionError):
            self.assertEqual(self.scan([shader_key.CTL_MAGIC + bytes(0x20000)], '1'), (set(), set()))

    def test_glslc_still_uses_its_reader(self):
        from prepare.tests.test_unity_text_glslc import glslc_output
        data = b'NVSB' + bytes(0x5c) + glslc_output()
        expected = {shader_program.skey(ctl, code) for _, _, ctl, code in shader_glslc.glslc_shaders(data, 'program')}
        self.assertEqual(len(expected), 1)
        with mock.patch.object(shader_generic, 'gen_loose', side_effect=AssertionError):
            for generic in (False, True):
                self.assertEqual(self.scan([data], '1', generic), (expected, set()))


class Adding(unittest.TestCase):
    def test_adding_to_a_scan_hashes_each_copy_once(self):
        a = zip_nvn2('cs', 33)
        copies = [(f'/w#FOUND@{i}', 'cs', *a) for i in range(3)]
        with mock.patch.object(shader_generic, 'skey', wraps=shader_program.skey) as key, mock.patch.object(shader_generic, 'shader_sig', wraps=shader_program.shader_sig) as sig:
            found = shader_generic.gen_add(shader_program.Shaders(), copies)
            self.assertEqual((len(found), len(found.uniq)), (3, 1))
            self.assertEqual((key.call_count, sig.call_count), (3, 3))

    def test_each_variation_keeps_its_pairs(self):
        a, b, c = nvn2('vs', 71), nvn2('ps', 72), nvn2('ps', 73)
        progs, _ = shader_generic.generic_programs(zstd.compress(record([a, b])) + zstd.compress(record([a, c])), '/v.bin')
        pair = lambda x, y: (shader_program.skey(*x), shader_program.skey(*y))
        self.assertEqual(shader_program.var_pairs(shader_generic.gen_add(shader_program.Shaders(), progs)), {pair(a, b), pair(a, c)})

    def test_a_copy_with_other_bytes_is_left_out(self):
        ctl, code = nvn1('vs', 74, own=0x900)   # the key takes 0x880 bytes of the section, the comparison all 0x900 (shader_sig)
        with contextlib.redirect_stdout(io.StringIO()) as out:
            found = shader_generic.gen_add(shader_program.Shaders(), [('/w#FOUND@0x0', 'vs', ctl, code), ('/w#FOUND@0x1000', 'vs', ctl[:0x8ff] + b'\1', code)])
        self.assertEqual(list(found.uniq), [shader_program.skey(ctl, code)]); self.assertIn('this copy is left out', out.getvalue())

    def test_programs_that_would_stop_the_split_are_left_out(self):
        ctl, _ = nvn2('cs', 75, n=1); ctl = bytearray(ctl); ctl[0x56] = 7   # a mesh program of one code byte: mesh_facts reads its SPH
        with contextlib.redirect_stdout(io.StringIO()):
            progs, short = shader_generic.generic_programs(zstd.compress(b'\1' + ctl), '/x.bin')
        self.assertEqual(progs, []); self.assertIn('shorter than its program header', short)

    def test_resume_tells_the_finders_results_apart(self):
        out = set()
        for generic, gen in ((False, ''), (True, '1'), (True, '2')):
            with mock.patch.object(split_config, 'GENERIC', generic), mock.patch.dict(os.environ, {'DM_SPLIT_NVN': gen}): out.add(scan_cache.scan_digest([], [], []))
        self.assertEqual(len(out), 3)


class PixelInputs(unittest.TestCase):
    def test_input_map_of_each_generation(self):
        # the SPH input map (words 6–13, a byte per attribute): after NVN's 0x30-byte code header, at the start of NVN2's headerless code (the cover of single-stage programs)
        for code, at in ((nvn1('ps', 76)[1], 0x48), (nvn2('ps', 77)[1], 0x18)):
            code = bytearray(code); code[at + 2] = code[at + 5] = 1   # attributes 2 and 5
            with self.subTest(at=hex(at)): self.assertEqual(shader_program.ps_inputs(bytes(code)), {2, 5})


def rfrm(kind, chunks):
    """A little-endian RFRM form: header, then chunks (fourcc, u64 length, three u32: a version and two zeros, data from +0x18)"""
    body = b''.join(cc + struct.pack('<QIII', len(data), 1, 0, 0) + data for cc, data in chunks)
    return b'RFRM' + struct.pack('<Q', len(body)) + bytes(8) + kind + struct.pack('<II', 22, 22) + body


def snvn_chunk(progs):
    """An SNVN / NVN2 chunk of zstd records: a small table, then each record's lengths (u32 code, u32 control, a byte, u32 stream) and its frames"""
    out = struct.pack('<4I', 1, 0, len(progs), 4)
    for prog in progs:
        rec = record(prog, 16); frames = zstd.compress(rec) + zstd.compress(b'')
        out += struct.pack('<IIBI', sum(len(k) for _, k in prog), len(rec) - sum(len(k) for _, k in prog), 0, len(frames)) + frames
    return out


class Retro(unittest.TestCase):
    ONE, TWO = [nvn1('vs', 30), nvn1('ps', 31)], [nvn2('vs', 32), nvn2('ps', 33)]
    FORM = rfrm(b'MTRL', [(b'SDX ', zstd.compress(b'DXBC' + bytes(60))), (b'NVN2', snvn_chunk([TWO])), (b'SNVN', snvn_chunk([ONE]))])

    def test_material_archive_of_zstd_records(self):
        with mock.patch.object(split_config, 'GENERIC', True), mock.patch.dict(os.environ, {'DM_SPLIT_NVN': ''}):
            self.assertEqual(found_keys(shader_retro.rfrm_shaders(self.FORM, '/MaterialArchive.arc')), keys(self.ONE + self.TWO))

    def test_curated_profile_reads_as_before(self):
        with mock.patch.object(split_config, 'GENERIC', False): self.assertEqual(shader_retro.rfrm_shaders(self.FORM, '/MaterialArchive.arc'), [])

    def test_pak_material_in_a_zstd_frame(self):
        # Metroid Prime 4: Beyond's .pak MTRL resources: the 0x20-byte header, then one zstd frame of an EXPT chunk and the MTRL form. Read as it was stored, the
        # frame's literal 'SNVN' was taken for a chunk and its last bytes for a cut stream
        expt = b'EXPT' + struct.pack('<QIII', 0x40, 1, 0, 0) + junk(0x40, 5)
        res = b'RFRM' + bytes(16) + b'MTRL' + struct.pack('<II', 219, 219) + zstd.compress(expt + self.FORM)
        with mock.patch.object(split_config, 'GENERIC', True), mock.patch.dict(os.environ, {'DM_SPLIT_NVN': ''}):
            self.assertEqual(found_keys(shader_retro.rfrm_shaders(mtrl_pak(res), '/Preload/DuplicateData.pak')), keys(self.ONE + self.TWO))


def mtrl_pak(res):
    """A little-endian PACK of one MTRL resource: a TOCC form, then the ADIR chunk of one 60-byte entry (Metroid Prime 4: Beyond's), then the resource"""
    entry = b'MTRL' + bytes(range(16)) + struct.pack('<IIQQQQ', 219, 219, 0x20 + 0x20 + 0x1c + 60, len(res), len(res), 0)
    adir = b'ADIR' + struct.pack('<QIII', 4 + 60, 1, 0, 0) + struct.pack('<I', 1) + entry
    return b'RFRM' + bytes(16) + b'PACK' + struct.pack('<II', 1, 1) + b'RFRM' + bytes(16) + b'TOCC' + struct.pack('<II', 4, 4) + adir + res


class ScanFile(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp()); self.addCleanup(lambda: __import__('shutil').rmtree(self.tmp))
        self.prog = [nvn2('vs', 40), nvn2('ps', 41)]

    def scan(self, data, name, generic):
        p = self.tmp / name; p.write_bytes(data)
        out = io.StringIO()
        with mock.patch.object(split_config, 'GENERIC', generic), mock.patch.dict(os.environ, {'DM_SPLIT_NVN': ''}), contextlib.redirect_stdout(out): r = scan_files.scan_file((str(p), name))
        return r, out.getvalue()

    def bad_pak(self):   # an RFRM PACK whose ADIR has entries of a size rfrm_shaders does not know, holding a zstd record
        adir = b'ADIR' + struct.pack('<QIII', 4 + 44, 1, 0, 0) + struct.pack('<I', 1) + bytes(44)
        return rfrm(b'PACK', []) + adir + zstd.compress(record(self.prog))

    def test_archive_leftovers_keep_the_readers_result(self):
        from prepare.tests.test_split_targeted import bnsh, sarc
        v, p = nvn1('vs', 1), nvn1('ps', 2)
        for count in (1, 89):
            # The second member has controls but no code. Leave its first control clear of the first member's code.
            others = bytes(512) + b''.join(nvn1('vs', 3 + i)[0] for i in range(count))
            data = sarc([(b'stages', bnsh(v, p)), (b'other', others)])
            with self.subTest(count=count):
                (_, found, pairs, extra), note = self.scan(data, 'pack.sarc', True)
                self.assertEqual((set(found), pairs, extra), (keys([v, p]), {(shader_program.skey(*v), shader_program.skey(*p))}, {}))
                self.assertEqual(note, '[RED] /pack.sarc: the generic program finder left a part out and went on: '
                                 f'/pack.sarc: {count} control section(s) with no code area the layout gives\n')

    def test_reader_stops_generic_reads_it(self):
        (rel, uniq, pairs, extra), out = self.scan(self.bad_pak(), 'a.pak', True)
        self.assertEqual(set(uniq), keys(self.prog)); self.assertEqual(extra[0], 'generic'); self.assertIn('none of 36, 52 or 60 bytes each', extra[1])
        self.assertIn('(read by the generic program finder instead: 2 program stage(s))', out)

    def test_fallback_releases_the_first_mapping(self):
        import weakref
        first, overlap, read = [], [], shader_generic.generic_file
        def stop(data, *args):
            first.append(weakref.ref(data))
            raise ValueError('unrecognized layout')
        def retry(*args):
            overlap.append(first[0]() is not None)
            return read(*args)
        with mock.patch.object(scan_files, 'scan_buffer', stop), mock.patch.object(scan_files, 'generic_file', retry):
            (_, uniq, pairs, extra), _ = self.scan(record(self.prog), 'part.ucas', True)
        self.assertEqual(overlap, [False])
        self.assertEqual((set(uniq), pairs, extra[0]), (keys(self.prog), {tuple(shader_program.skey(*p) for p in self.prog)}, 'generic'))

    def test_reader_stops_curated_profile_as_before(self):
        (rel, uniq, pairs, extra), out = self.scan(self.bad_pak(), 'a.pak', False)
        self.assertEqual((uniq, extra[0]), ({}, 'unreadable')); self.assertTrue(out.endswith('(its shaders are left out)\n'))

    def test_unfinished_generic_read_stays_unreadable(self):
        with mock.patch.object(shader_generic, 'GEN_SNIFF', 0x80), mock.patch.object(shader_generic, 'GEN_STREAM', 0x100):   # the record (0x5b0 bytes) is larger than either
            (_, uniq, _, extra), out = self.scan(self.bad_pak(), 'a.pak', True)
        self.assertEqual((uniq, extra[0]), ({}, 'unreadable')); self.assertIn('the generic program finder did not finish it either', extra[1])

    def test_reader_raising_inside_a_stream_keeps_the_file(self):
        # a reader that raises on a decoded stream's bytes (not a red line): that part is not finished, and a file no reader takes still reads as before
        d = junk(100) + zstd.compress(b'SARC' + bytes(60)) + junk(100, 7)
        real = shader_blob.scan_blob
        def blob(data, label, out, *a):
            if '@' in label: raise IndexError('index out of range')
            return real(data, label, out, *a)
        with mock.patch.object(shader_generic, 'scan_blob', side_effect=blob):
            (rel, uniq, pairs, extra), out = self.scan(d, 'y.bin', True)
        self.assertEqual((uniq, extra), ({}, {})); self.assertIn('the generic program finder left a part out and went on: /y.bin@0x64: IndexError: index out of range', out)

    def test_damaged_stream_keeps_the_fallback_file_unreadable(self):
        g = bytearray(gzip.compress(record(self.prog))); g[-8] ^= 1
        adir = b'ADIR' + struct.pack('<QIII', 4 + 44, 1, 0, 0) + struct.pack('<I', 1) + bytes(44)
        (_, uniq, _, extra), _ = self.scan(rfrm(b'PACK', []) + adir + bytes(g), 'b.pak', True)
        self.assertEqual(extra[0], 'unreadable'); self.assertIn('shows programs and stops decoding', extra[1])

    def test_unfinished_generic_read_keeps_what_it_found(self):
        g = bytearray(gzip.compress(record(self.prog))); g[-8] ^= 1; good = [nvn2('vs', 42), nvn2('ps', 43)]
        adir = b'ADIR' + struct.pack('<QIII', 4 + 44, 1, 0, 0) + struct.pack('<I', 1) + bytes(44)
        (_, uniq, _, extra), out = self.scan(rfrm(b'PACK', []) + adir + zstd.compress(record(good)) + bytes(g), 'c.pak', True)
        self.assertEqual((set(uniq), extra[0]), (keys(good), 'unreadable')); self.assertIn('2 program stage(s) found, the rest left out', out)

    def test_materials_that_repeat_their_programs_are_held_once(self):
        # Metroid Prime 4: Beyond's OunceMaterialOverrides.pak.patch: two bytes of a program's code read as a zlib header by chance made its pack unread, and the finder then kept
        # every material's copy of the same programs, more blocks than Android gives a process mappings
        z = zlib.compressobj(1, zlib.DEFLATED, 15, 9, zlib.Z_FIXED); chance = (z.compress(bytes(range(200))) + z.flush())[:40]
        rec = record(self.prog, 16) + chance; frames = zstd.compress(rec); n = sum(len(k) for _, k in self.prog)
        chunk = struct.pack('<4I', 1, 0, 1, 4) + struct.pack('<IIBI', n, len(rec) - n, 0, len(frames)) + frames
        res = b'RFRM' + bytes(16) + b'MTRL' + struct.pack('<II', 219, 219) + zstd.compress(rfrm(b'MTRL', [(b'NVN2', chunk)]))
        (_, uniq, _, extra), out = self.scan(mtrl_pak(res), 'o.pak.patch', True)
        self.assertEqual((set(uniq), extra), (keys(self.prog), {}), out)
        with mock.patch.dict(os.environ, {'DM_SPLIT_NVN': ''}): progs, short = shader_generic.generic_programs(zstd.compress(record(self.prog)) * 50, '/many')
        self.assertEqual((len(progs), short), (100, None)); self.assertEqual(len({id(b) for p in progs for b in p[2:]}), 4)

    def test_only_a_cut_stream_that_is_one_is_said(self):
        far = zlib.compress(junk(0x30000, 9) + record(self.prog))[:0x28000]   # more than GEN_SNIFF decodes and shows no program
        self.assertIn('ends before its end', shader_generic.generic_programs(far, '/cut', whole=True)[1] or '')
        self.assertIsNone(shader_generic.generic_programs(b'\1\2\3' + far, '/code', whole=True)[1])   # inside a buffer: a chance match in a program's code
        shows = zlib.compress(record(self.prog) + junk(0x30000, 9))[:0x28000]
        self.assertIn('ends before its end', shader_generic.generic_programs(b'\1\2\3' + shows, '/shows', whole=True)[1] or '')

    def test_a_chance_header_before_a_stored_block_is_no_stream(self):
        """The two bytes 78 9c in a program's code and then what reads as deflate's stored block, which copies the programs that follow as they are: they are in the buffer already"""
        for n in (3, 6):   # the block goes past the buffer's end; or ends inside it, before bytes that are no deflate
            d = b'\1\2\3\x78\x9c\0' + struct.pack('<HH', 0xff00, 0x00ff) + (record(self.prog) + junk(0x4000, 7)) * n
            for whole in (True, False):
                progs, short = shader_generic.generic_programs(d, '/stored', whole=whole)
                self.assertIsNone(short); self.assertTrue(progs)

    def test_file_no_reader_takes(self):
        d = junk(200) + zstd.compress(record(self.prog)) + junk(200, 6)
        self.assertEqual(set(self.scan(d, 'x.bin', True)[0][1]), keys(self.prog))
        self.assertEqual(self.scan(d, 'x.bin', False)[0], ('x.bin', {}, set(), {}))


class Split(unittest.TestCase):
    def test_complete_survey_with_a_fallback_file(self):
        # Prepare's split of a provisional profile (split_android.py: require_complete): a file whose reader stopped and the finder read counts as read
        tmp = Path(tempfile.mkdtemp()); self.addCleanup(lambda: __import__('shutil').rmtree(tmp))
        rom = tmp / 'RomFS'; rom.mkdir()
        prog = [nvn2('vs', 50), nvn2('ps', 51)]
        adir = b'ADIR' + struct.pack('<QIII', 4 + 44, 1, 0, 0) + struct.pack('<I', 1) + bytes(44)
        (rom / 'a.pak').write_bytes(rfrm(b'PACK', []) + adir + zstd.compress(record(prog)))
        main = tmp / 'main'; main.write_bytes(b'NSO0' + bytes(0xfc))   # an NSO header of three empty segments
        out = [tmp / n for n in ('pkg', 'map.tsv', 'facts.tsv', 'pairs.tsv', 'pso.tsv')]
        code = 'import sys, shader_split; sys.argv = sys.argv[:1] + sys.argv[1:]; shader_split.main(require_complete=True)'
        r = subprocess.run([sys.executable, '-c', code, rom, main, *out], capture_output=True, text=True, cwd=REPO / 'prepare/shaders',
                           env=dict(os.environ, DM_GAME='010012101468C000', DM_SPLIT_GENERIC='1', J='1'))
        self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])
        self.assertIn('[RED] 1 file(s) whose reader stopped were read by the generic program finder instead (first: /a.pak: ADIR', r.stdout)
        self.assertIn('shaders: 2 (', r.stdout)
        rows = [ln.split('\t') for ln in out[1].read_text().splitlines() if ln and not ln.startswith(('#', 'package'))]
        self.assertEqual({row[3] for row in rows}, keys(prog))
        self.assertIn('generic program finder', out[1].read_text().splitlines()[0])
        self.assertEqual(out[3].read_text().splitlines()[1:], ['\t'.join(shader_program.skey(*s) for s in prog)])

    def test_a_later_version_reads_only_the_file_left_out(self):
        tmp = Path(tempfile.mkdtemp()); self.addCleanup(lambda: __import__('shutil').rmtree(tmp))
        rom = tmp / 'RomFS'; rom.mkdir()
        good, late = [nvn2('vs', 60), nvn2('ps', 61)], [nvn2('vs', 62), nvn2('ps', 63)]
        for n, prog in (('a.bin', good), ('b.bin', late)): (rom / n).write_bytes(junk(100) + zstd.compress(record(prog)))
        main = tmp / 'main'; main.write_bytes(b'NSO0' + bytes(0xfc))
        out = [tmp / n for n in ('pkg', 'map.tsv', 'facts.tsv', 'pairs.tsv', 'pso.tsv')]
        older = '''
real = scan_files.scan_file
def scan_file(args, *a):
    if args[1] == 'b.bin': return args[1], {}, set(), ('unreadable', 'b.bin: not known yet')
    return real(args, *a)
scan_files.scan_file = scan_file
'''
        def run(commit, tools='', **env):
            code = 'import sys, shader_split, scan_files' + '\n' + tools + '\nshader_split.main(require_complete=True)'
            r = subprocess.run([sys.executable, '-c', code, rom, main, *out], capture_output=True, text=True, cwd=REPO / 'prepare/shaders',
                               env=dict(os.environ, DM_GAME='010012101468C000', DM_SPLIT_GENERIC='1', J='1', DM_SPLIT_INCOMPLETE='1', DM_SPLIT_RESUME=str(tmp / 'scan'), DM_PACKER_COMMIT=commit, **env))
            self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])
            return r.stdout, {ln.split('\t')[3] for ln in out[1].read_text().splitlines() if ln and not ln.startswith(('#', 'package'))}
        self.assertEqual(run('one', older)[1], keys(good))
        said, found = run('two', DM_SPLIT_MISSING='1')
        self.assertEqual(found, keys(good + late)); self.assertIn('resuming the split: 1 file(s) already scanned', said)


if __name__ == '__main__': unittest.main()
