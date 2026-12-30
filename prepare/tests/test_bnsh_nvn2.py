"""BNSH programs of NVN2 (bnsh_shaders), without game data: the task and mesh shaders in stage slots 7 and 8 past the six NVN stages are read, with their stage from the
control section's stage byte, and words in those slots that are not NVN2 stage records (an NVN program's, or none) are left alone."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
import shader_key, shader_nintendo, shader_program, shader_split


def ctl(stage, n):
    c = bytearray(0xe0)
    c[:4] = shader_key.CTL_MAGIC; c[4:8] = b'\xc9\0\0\0'
    struct.pack_into('<II', c, 0x40, n, n)
    c[0x56] = stage
    return bytes(c)


def bnsh(slots):
    """One variation whose program has the given {slot: (stage byte, code byte)} records, and raw words where the value is an int"""
    d = bytearray(0x2000)
    d[:4] = b'BNSH'; d[0x60:0x64] = b'grsc'
    struct.pack_into('<IQ', d, 0x7c, 1, 0x100)          # one variation, its records at +0x100
    struct.pack_into('<Q', d, 0x100 + 0x10, 0x200)      # its program at +0x200
    at = 0x400
    for si, rec in slots.items():
        if isinstance(rec, int):
            struct.pack_into('<Q', d, 0x200 + 8 + 8 * si, rec); continue
        stage, b = rec
        code = bytes([b]) * 0x100
        c = ctl(stage, len(code))
        sc, pc, pk = at, at + 0x20, at + 0x100
        d[pc:pc + len(c)] = c; d[pk:pk + len(code)] = code
        struct.pack_into('<QQII', d, sc + 8, pc, pk, len(code), len(c))
        struct.pack_into('<Q', d, 0x200 + 8 + 8 * si, sc)
        at += 0x300
    return bytes(d)


class Nvn2SlotTests(unittest.TestCase):
    def test_stage_programs_beside_the_unchanged_pairs(self):
        # Two variations of the same pair, one of them seen twice in a file and again in a second file.
        def program(name, slots):
            found = shader_nintendo.bnsh_shaders(bnsh(slots), 0, name)
            return (name, shader_program.last_entries(found), shader_program.var_pairs(found), {}), {s: shader_program.skey(c, k) for _, s, c, k in found}
        pair = {0: (0, 1), 4: (1, 2)}
        g, gs = program('a', {**pair, 3: (2, 3)})
        t, ts = program('a', {**pair, 1: (3, 4), 2: (4, 5)})
        plain, ps = program('b', {**pair, 4: (1, 6)})
        depth, ds = program('b', {0: pair[0], 3: (2, 7)})
        def publish(rows, folder):
            tables = shader_split.split_tables(rows, [], [], [], 1, None, {}, None)
            shader_split.write_outputs(tables, folder, None, None, None, None)
            return tables
        with tempfile.TemporaryDirectory() as d:
            a = publish([plain, t, g, g, ('c', *g[1:]), depth], d)
            v, f = gs['vs'], gs['ps']
            self.assertEqual((Path(d) / 'source-programs.tsv').read_bytes(), f'{v}\t{f}\t2\n{v}\t{ps["ps"]}\t1\n'.encode())
            rows = [f'{v}\t{gs["gs"]}\t0\t0\t{f}\t2', f'{v}\t0\t{ts["hs"]}\t{ts["ds"]}\t{f}\t1', f'{v}\t{ds["gs"]}\t0\t0\t0\t1']
            stage = Path(d) / 'stage-programs.tsv'
            self.assertEqual(stage.read_text().splitlines(), rows)
            b = publish([plain, program('a', pair)[0]], d)
            self.assertEqual((a['pairs'], a['pso']), (b['pairs'], b['pso']))
            self.assertFalse(stage.exists() and stage.stat().st_size)

    def test_task_and_mesh_slots(self):
        found = shader_nintendo.bnsh_shaders(bnsh({4: (0, 1), 7: (6, 2), 8: (7, 3)}), 0, 'Shader/x.bfsha')
        self.assertEqual(sorted(st for _, st, _, _ in found), ['ms', 'ps', 'ts'])
        self.assertEqual({st: code[0] for _, st, _, code in found}, {'ps': 1, 'ts': 2, 'ms': 3})

    def test_mesh_pair_is_listed_for_preparation(self):
        """The mesh shader stands in the vertex shader's column; the task shader is no part of the list, and the vertex tables stay without both"""
        found = shader_nintendo.bnsh_shaders(bnsh({4: (0, 1), 7: (6, 2), 8: (7, 3)}), 0, 'Shader/x.bfsha')
        tables = shader_split.split_tables([('a', shader_program.last_entries(found), shader_program.var_pairs(found), {})], [], [], [], 1, None, {}, None)
        key = {st: shader_program.skey(c, code) for _, st, c, code in found}
        with tempfile.TemporaryDirectory() as d:
            shader_split.write_outputs(tables, d, None, None, None, None)
            self.assertEqual((Path(d) / 'source-programs.tsv').read_text(), f'{key["ms"]}\t{key["ps"]}\t1\n')
        self.assertNotIn(key['ms'], tables['pairs'] + tables['pso'])

    def test_other_words_left_alone(self):
        """past slot 5, a word that points outside the file or at no NVN2 control section is not a stage record"""
        d = bytearray(bnsh({4: (0, 1), 6: 0x10_0000, 8: 0x40}))
        found = shader_nintendo.bnsh_shaders(bytes(d), 0, 'x')
        self.assertEqual([st for _, st, _, _ in found], ['ps'])

    def test_six_stages_as_before(self):
        found = shader_nintendo.bnsh_shaders(bnsh({0: (0, 4), 4: (0, 5)}), 0, 'x')
        self.assertEqual([st for _, st, _, _ in found], ['vs', 'ps'])


if __name__ == '__main__':
    unittest.main()
