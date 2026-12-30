"""Legacy Unity stages use distinct blob indices and need their parsed pass's interface."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
import scan_files, shader_key, shader_program, shader_split, shader_unity, split_config
import unityfs


def shader(stage, locations=(), tag=0):
    ctl, code = bytearray(0x880), bytearray(0x100)
    ctl[:4] = shader_key.CTL_MAGIC
    struct.pack_into('<I', ctl, 0x20, len(ctl))
    struct.pack_into('<I', ctl, 0x704, len(code))
    code[:4] = shader_program.GFX_MAGIC
    struct.pack_into('<I', code, 0x30, (shader_program.STAGES.index(stage) + 1) << 10 | 1)
    for i in locations: code[0x48 + i] = 1
    code[-1] = tag
    return stage, bytes(ctl), bytes(code)


def shader_pass(vertex, pixel):
    return {field: {'m_SubPrograms': [{'m_BlobIndex': i} for i in indices]}
            for field, indices in (('progVertex', vertex), ('progFragment', pixel))}


def shader_object(*passes):
    return {'m_ParsedForm': {'m_Name': 'fixture', 'm_SubShaders': [{'m_Passes': list(passes)}]}}


def key(program): return shader_program.skey(*program[1:])


class UnityPassPairsTests(unittest.TestCase):
    def read(self, obj, programs):
        with mock.patch.object(split_config, 'COMMON', {}), \
             mock.patch.object(unityfs, 'is_serialized', return_value=True), \
             mock.patch.object(unityfs, 'serialized_objects', return_value=[(48, 1, obj)]), \
             mock.patch.object(unityfs, 'shader_programs', return_value=programs), \
             mock.patch.object(unityfs, 'subprogram', side_effect=lambda b: (0, 0, [], [], b, len(b))), \
             mock.patch.object(shader_unity, 'unity_compute', return_value=[]), \
             mock.patch.object(shader_unity, 'unity_text_glslc', return_value=[]):
            found = []
            pairs = shader_unity.unity_shaders(b'serialized fixture', '/fixture', found, {})
        return pairs, found

    def test_distinct_indices_and_platforms_keep_the_pass_interface(self):
        vertex = shader('vs')
        fragment = shader('ps', (1,))
        other_platform = shader('ps', (3,), tag=2)
        obj = shader_object(shader_pass([0], [8]))
        programs = {(19, 0): vertex, (19, 8): fragment, (20, 8): other_platform}
        self.assertEqual(shader_unity.unity_pass_pairs(obj, programs), {(key(vertex), key(fragment))})

    def test_cover_includes_every_input_without_crossing_passes(self):
        vertex, other_vertex = shader('vs'), shader('vs', tag=2)
        first, second, redundant = shader('ps', (0, 1)), shader('ps', (2,)), shader('ps', (0,))
        other_fragment = shader('ps', (7,))
        obj = shader_object(shader_pass([0], [1, 2, 3]), shader_pass([4], [5, 999]))
        programs = {(19, i): p for i, p in enumerate((vertex, first, second, redundant, other_vertex, other_fragment))}
        self.assertEqual(shader_unity.unity_pass_pairs(obj, programs), {
            (key(vertex), key(first)), (key(vertex), key(second)), (key(other_vertex), key(other_fragment))})

    def test_reader_returns_pairs_for_legacy_programs_only(self):
        vertex, fragment = shader('vs'), shader('ps', (1,))
        obj = shader_object(shader_pass([0], [8]))
        def decoded(program):
            _, ctl, code = program
            return struct.pack('<4i', 0, 0, len(ctl), len(code)) + ctl + code
        programs = [(19, 0, decoded(vertex)), (19, 8, decoded(fragment))]
        pairs, found = self.read(obj, programs)
        self.assertEqual(pairs, {(key(vertex), key(fragment)), (key(vertex), key(fragment), 'play')})
        self.assertEqual(shader_program.var_pairs(found), set())  # The two blob indices alone cannot pair them.
        self.assertEqual([p[1:] for p in found], [vertex, fragment])

    def test_play_pairs_follow_the_keywords_in_force(self):
        plain, fog = shader('vs'), shader('vs', tag=1)
        base, fogged, bump, bump_fog = (shader('ps', tag=i) for i in range(4))
        other = shader('vs', tag=9)   # another pass
        obj = shader_object(shader_pass([0, 1], [2, 3, 4, 5]), shader_pass([6], [2]))
        programs = {(19, i): p for i, p in enumerate((plain, fog, base, fogged, bump, bump_fog, other))}
        words = {(19, 1): {'FOG'}, (19, 3): {'FOG'}, (19, 4): {'BUMP'}, (19, 5): {'FOG', 'BUMP'}}   # BUMP is the pixel stage's own
        want = {(plain, base), (fog, fogged), (plain, bump), (fog, bump_fog), (other, base)}
        self.assertEqual(shader_unity.unity_play_pairs(obj, programs, words), {(key(v), key(f), 'play') for v, f in want})

    def test_legacy_other_stages_follow_the_same_keywords_and_platform(self):
        v, f, g, g2, h, d = (shader(s, tag=i) for i, s in enumerate(('vs', 'ps', 'gs', 'gs', 'hs', 'ds')))
        def stage(*indices): return {'m_SubPrograms': [{'m_BlobIndex': i} for i in indices]}
        obj = shader_object(dict(shader_pass([0], [1]), progGeometry=stage(2, 3, 6)),
                            dict(shader_pass([0], [1]), progHull=stage(4), progDomain=stage(5)))
        programs = {(19, i): p for i, p in enumerate((v, f, g, g2, h, d))}
        programs[20, 6] = shader('gs', tag=7)
        pairs = shader_unity.unity_play_pairs(obj, programs, {(19, 3): {'WIND'}})
        found = [(f'/x#var{plat}.{i}', *p) for (plat, i), p in programs.items()]
        tables = shader_split.split_tables([('a', shader_program.last_entries(found), pairs, {})], [], [], [], 1, None, {}, None)
        with tempfile.TemporaryDirectory() as tmp:
            shader_split.write_outputs(tables, tmp, None, None, None, None)
            self.assertEqual((Path(tmp) / 'source-programs.tsv').read_text(), f'{key(v)}\t{key(f)}\t1\n')
            self.assertEqual((Path(tmp) / 'stage-programs.tsv').read_text().splitlines(),
                             sorted(f'{key(v)}\t{middle}\t{key(f)}\t1' for middle in
                                    (f'{key(g)}\t0\t0', f'{key(g2)}\t0\t0', f'0\t{key(h)}\t{key(d)}')))

    def test_combined_program_keeps_its_existing_pair(self):
        vertex, fragment = shader('vs'), shader('ps', (1,))
        header = [0] * 6 + [-1] * 6 + [0] * 12
        data = b''
        for stage, ctl, code in (vertex, fragment):
            i = shader_program.NV_STAGES.index(stage)
            header[6 + i], header[12 + i], header[18 + i] = len(data), len(ctl), len(code)
            data += ctl + code
        payload = struct.pack('<24i', *header) + data
        pairs, found = self.read(shader_object(shader_pass([0], [8])), [(19, 0, payload)])
        self.assertEqual(pairs, set())
        self.assertEqual(shader_program.var_pairs(found), {(key(vertex), key(fragment))})

    def test_tied_keywords_cover_each_stage_without_multiplying_all_five(self):
        fields = ('progVertex', 'progGeometry', 'progHull', 'progDomain', 'progFragment')
        p, programs, groups = {}, {}, []
        for field, st in zip(fields, ('vs', 'gs', 'hs', 'ds', 'ps')):
            start = len(programs)
            p[field] = {'m_SubPrograms': [{'m_BlobIndex': start + i} for i in range(6)]}
            group = [shader(st, tag=i) for i in range(6)]
            programs.update({(19, start + i): v for i, v in enumerate(group)})
            groups.append(set(map(key, group)))
        pairs = shader_unity.unity_play_pairs(shader_object(p), programs, {})
        self.assertEqual({q for q in pairs if len(q) == 3}, {(v, f, 'play') for v in groups[0] for f in groups[-1]})
        full = [q for q in pairs if len(q) == 5]
        self.assertLessEqual(len(full), len(programs))
        for i, keys in enumerate(groups): self.assertEqual({q[i] for q in full}, keys)

    def test_combined_program_uses_nvn_stage_order(self):
        stages = [shader(s, tag=i) for i, s in enumerate(('vs', 'ps', 'gs', 'hs', 'ds'))]
        header = [0] * 6 + [-1] * 6 + [0] * 12
        data = b''
        for i, (_, ctl, code) in enumerate(stages):
            header[6 + i], header[12 + i], header[18 + i] = len(data), len(ctl), len(code)
            data += ctl + code
        pairs, found = self.read(shader_object(shader_pass([0], [8])), [(19, 0, struct.pack('<24i', *header) + data)])
        self.assertEqual(pairs, set())
        v, f, g, h, d = map(key, stages)
        self.assertEqual(shader_program.var_pairs(found), {(v, f), (v, g, h, d, f)})

    def test_split_publishes_only_program_variations_for_preparation(self):
        vertex, fragment, other = shader('vs'), shader('ps', (1,)), shader('ps', (2,))
        pair = key(vertex), key(fragment)
        cover = key(vertex), key(other)
        found = [('/a#var0', *vertex), ('/a#var0', *fragment), ('/a#var1', *other)]
        results = [('a', shader_program.last_entries(found), shader_program.var_pairs(found) | {(*cover, 'prog')}, {}),
                   ('a', {}, {pair}, {}), ('b', {}, {(*pair, 'bahs')}, {})]
        tables = shader_split.split_tables(results, [], [], [], 1, None, {}, None)
        with tempfile.TemporaryDirectory() as d:
            package = Path(d)
            shader_split.write_outputs(tables, package, None, None, None, None)
            self.assertEqual((package / 'source-programs.tsv').read_text(), '\t'.join((*pair, '2')) + '\n')
            self.assertEqual((package / 'source-programs.rule').read_text(), f'{shader_split.SOURCE_PAIRS_RULE}\n')
        self.assertIn('\t'.join(cover), tables['pso'])

    def test_scanner_routes_legacy_cover_to_supplemental_table(self):
        vertex, fragment = shader('vs'), shader('ps', (1,))
        pair = key(vertex), key(fragment)
        def read(data, label, out, trees):
            out.extend([(label + '#var19.0', *vertex), (label + '#var19.8', *fragment)])
            return {pair}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'resources.assets'
            path.write_bytes(bytes(64))
            with mock.patch.object(unityfs, 'is_serialized', return_value=True), \
                 mock.patch.object(scan_files, 'unity_shaders', side_effect=read):
                _, _, pairs, _ = scan_files.scan_file_in((str(path), 'resources.assets'))
        self.assertEqual(pairs, {(*pair, 'prog')})


if __name__ == '__main__': unittest.main()
