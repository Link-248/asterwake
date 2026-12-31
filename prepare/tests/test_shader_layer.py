#!/usr/bin/env python3
"""prepare/shaders/shader_layer.py without a build: requests (control + code files the host dumps) become a package and a profile folder the build tool reads: the records hash to
their keys, a bad file is a problem (removed once it is old enough), the temporary profile is the game's own with a map of the requests and the game's pairs plus theirs, and the
game's manifest is left out; a run takes the requests in the order asked, programs whole, at most a batch of new ones; lib/v-<V>/built.tsv records each key's status and tools
version, one file per version; the last run's results (also of a run that was killed) are carried over to the new request tables' digest unless a vertex shader's pairs changed;
the quota, which counts only this version's folder and the requests, stops a build."""
import hashlib
import json
import os
import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
import versions
import vk_schedule
from vk_schedule import live_groups, phase_batches, translate_live
GAME = '0400A3A01EE4C000'
with patch.dict(os.environ, DM_GAME=GAME):
    import shader_key, shader_program, split_config
    import shader_layer as L   # shader_split reads the profile on import


def nvn2(stage_byte, seed):
    ctl = bytearray(0xd8); ctl[:4] = bytes.fromhex('34127698'); ctl[4:8] = b'\xc9\0\0\0'; ctl[0x56] = stage_byte; ctl[0x60] = seed
    if stage_byte == 5: struct.pack_into('<4I', ctl, 0x58, 8, 4, 2, 17)
    code = bytes([seed]) * 64
    struct.pack_into('<I', ctl, 0x44, len(code))
    return bytes(ctl), code


class Layer(unittest.TestCase):
    def setUp(self):
        self.t = tempfile.TemporaryDirectory(); self.d = Path(self.t.name)
        self.game = L.G.load(GAME)
        self.req = self.d / 'req'; self.req.mkdir()

    def tearDown(self): self.t.cleanup()

    def put(self, stage_byte, seed, name=None):
        ctl, code = nvn2(stage_byte, seed)
        split_config.KEY_SKIP = (0, 0)
        key = shader_program.skey(ctl, code)
        (self.req / f'{name or key}.ctl').write_bytes(ctl); (self.req / f'{name or key}.code').write_bytes(code)
        return key

    def test_layer_package_order_and_replacement(self):
        reqs = {}
        for stage, seed in [('vs', 3), ('ps', 2), ('vs', 1)]:
            ctl, code = nvn2(1 if stage == 'vs' else 4, seed)
            reqs[shader_program.skey(ctl, code)] = (ctl, code, stage)
        for entries in (reqs, dict(reversed(reqs.items())), dict(list(reqs.items())[:1])):
            pkg, profiles = L.make_inputs(self.game, entries, [], self.d / 'work')
            rows = (profiles / GAME / 'shader_map.tsv').read_text().splitlines()[1:]
            expected = []
            for st in ('ps', 'vs'):
                keys = sorted(k for k in entries if entries[k][2] == st)
                path = pkg / f'{st}_req.bin'
                self.assertEqual(path.exists(), bool(keys))
                if keys:
                    self.assertEqual(path.read_bytes(), b''.join(shader_program.package_record(*entries[k][:2]) for k in keys))
                    expected.extend([path.name, str(i), L.LONG[st], k] for i, k in enumerate(keys))
            self.assertEqual([row.split('\t')[:4] for row in rows], expected)

    def test_mesh_program_the_scan_missed(self):
        """Its layout comes from its own bytes, as in the split. Without one the translator refuses it, and the shader stays missing"""
        def mesh(stage_byte, primitive=0):   # its second header: 1 the primitive number, 0xf0 generic vector 1
            ctl, code = map(bytearray, nvn2(stage_byte, 0)); code[:] = bytes(0x100); struct.pack_into('<I', ctl, 0x44, len(code))
            struct.pack_into('<HHHBBHHI', ctl, 0x58, 32, 16, 0, 0, 3, 64, 126, 0x80 if primitive else 0)
            code[-1] = stage_byte + primitive; code[0x35] = 0xf0; code[0x36] = 0x0f   # position and generic vector 0 (the last byte: the key does not cover the stage)
            if primitive: code[0x80 + 0x35] = primitive & 1; code[0x80 + 0x36] = primitive & 0xf0
            return bytes(ctl), bytes(code), {7: 'ms', 6: 'ts'}[stage_byte]
        reqs = {shader_program.skey(*m[:2]): m for m in (mesh(7), mesh(6), mesh(7, 1), mesh(7, 0xf0))}
        plain, task, number, vector = reqs
        _, profiles = L.make_inputs(self.game, reqs, [], self.d / 'work')
        facts = {k: json.loads(v) for k, v in (r.split('\t') for r in (profiles / GAME / 'shader_facts.tsv').read_text().splitlines()) if k in reqs}
        self.assertEqual(facts[plain], {'local': [32, 1, 1], 'shared': 0, 'pair': [], 'mesh': [64, 126, 16, 0, 1, 2, 3, 4, 5, 6, 7]})
        self.assertEqual(facts[task]['mesh'], [0, 0, 16])
        self.assertEqual(facts[number]['mesh'][11:], [-1, -4])   # the primitive number, which 490 of PRAGMATA's 535 mesh programs write
        self.assertEqual(facts[vector]['mesh'][11:], [-1, 8, 9, 10, 11])
        ctl, code, _ = mesh(7); code = code[:0x30]; key = shader_program.skey(ctl, code)
        (self.req / f'{key}.ctl').write_bytes(ctl); (self.req / f'{key}.code').write_bytes(code)
        found, bad, _ = L.read_requests(self.req, self.game)
        self.assertEqual(list(found), []); self.assertIn('short NVN2 mesh program', bad[0])   # one such program must not end the whole run

    def test_late_mesh_program_knows_its_pixel_shader(self):
        """The host records a mesh program's pixel shader too: its layout is padded for it, and the library build decorates the inputs the mesh writes per primitive"""
        def stage(byte, seed, flat=()):
            ctl, code = map(bytearray, nvn2(byte, 0)); code[:] = bytes(0x100); struct.pack_into('<I', ctl, 0x44, len(code)); code[-1] = seed
            if byte == 7:
                struct.pack_into('<HHHBBHHI', ctl, 0x58, 32, 16, 0, 0, 3, 64, 126, 0x80); code[0x35] = 0xf0; code[0x36] = 0x0f; code[0x80 + 0x36] = 0xf0
            else: struct.pack_into('<I', code, 0, {1: 0x461, 4: 0x1462}[byte])   # the program header names the stage
            for g in flat: code[0x18 + g] = 0x55
            return shader_program.skey(bytes(ctl), bytes(code)), (bytes(ctl), bytes(code), {1: 'vs', 7: 'ms', 4: 'ps'}[byte])
        profile = self.d / '0400000000010000'; profile.mkdir(); (profile / 'game.tsv').write_text('title_id\t' + profile.name + '\n')
        game = L.G.Game(profile)
        (m, ms), (p, ps), (q, qs), (v, vs) = stage(7, 1), stage(4, 2, (0, 1)), stage(4, 3, (1, 3)), stage(1, 4)
        for k, (ctl, code, _) in ((m, ms), (p, ps), (q, qs), (v, vs)): (self.req / f'{k}.ctl').write_bytes(ctl); (self.req / f'{k}.code').write_bytes(code)
        pairs, version = self.req / 'pairs.tsv', versions.SHADERS
        path = L.built_path(self.d, version); runs = []
        def build(pkg, lib, env, order):
            prof = Path(env['DM_GAMES_DIR']) / game.id
            digest = json.loads((path.parent / L.STATE).read_text())['layer']; res = path.parent / 'results'; res.mkdir(exist_ok=True); made = set()
            for k in order:
                if (res / f'{k}.r').exists() and json.loads((res / f'{k}.r').read_bytes()[12:])['inputs'] == digest: continue
                made.add(k); head = json.dumps({'inputs': digest}, separators=(',', ':')).encode()
                (res / f'{k}.r').write_bytes(b'DMVKRES1' + struct.pack('<I', len(head)) + head)
            facts = {k: json.loads(r) for k, r in (x.split('\t') for x in (prof / 'shader_facts.tsv').read_text().splitlines())}
            runs.append((made, facts[m]['pair'], facts[m]['mesh'][11:], (prof / 'shader_pairs.tsv').read_text().splitlines()[1:]))
            (path.parent / '_vk_build.json').write_text(json.dumps([{'key': k, 'st': 'ok'} for k in order])); return 0
        args = ['--game', game.id, '--root', str(self.d), '--build', '--work', str(self.d / 'work')]
        prim = [-1, 8, 9, 10, 11]
        with patch.object(L.G, 'load', return_value=game), patch.object(L, 'run_build', build):
            for text in (f'{m}\t{p}\n{v}\t{p}\n', f'{m}\t{p}\n{v}\t{p}\n{m}\t{q}\n', None):
                if text: pairs.write_text(text)
                self.assertEqual(L.main(args), 0)
        self.assertEqual(runs, [({m, p, q, v}, [p], prim, [f'{v}\t{p}']),
                                ({m, q}, sorted([p, q]), prim + [-2, 3], [f'{v}\t{p}'])])   # q is made again for the mesh and p is not; then nothing is
        game.table('shader_facts.tsv').write_text(f'{m}\t' + json.dumps({'local': [32, 1, 1], 'shared': 0, 'mesh': [64, 126, 16, 0, 1, 2, 3, 4, 5, 6, 7, *prim, -2, 5], 'pair': ['f' * 16]}) + '\n')
        reqs, _, found = L.read_requests(self.req, game)
        self.assertEqual(L.compute_defaults(game, reqs, found)[m], {'mesh': [64, 126, 16, 0, 1, 2, 3, 4, 5, 6, 7, *prim, -2, 3, 5], 'pair': sorted([p, q, 'f' * 16])})   # a scanned mesh keeps its own partners
        self.assertEqual(L.compute_defaults(game, reqs, []), {})

    def test_late_partner_reads_the_clip_location(self):   # the split put a clip distance at generic 2 (code 12); a late pixel shader reads generics 2 and 5
        row = {'mesh': [64, 126, 16, 0, 1, 2, 3, 4, 12, -1, 8], 'pair': ['p']}
        new = {'mesh': [64, 126, 16, 0, 1, 2, 3, 4, 28, -1, 8, -2, 2, 5], 'pair': ['q']}
        self.assertEqual(L.add_partners(new, row), {'mesh': [*row['mesh'], -2, 5], 'pair': ['p', 'q']})

    def test_requests_package_profile(self):
        a = self.put(5, 1); self.put(5, 2, name='0123456789abcdef')   # the second is not its bytes' hash
        reqs, bad, pairs = L.read_requests(self.req, self.game)
        self.assertEqual(list(reqs), [a]); self.assertEqual(len(bad), 1); self.assertIn('0123456789abcdef', bad[0])
        self.assertEqual(reqs[a][2], 'cs')
        (self.req / 'pairs.tsv').write_text(f'{a}\t{a}\nffffffffffffffff\t{a}\n')
        reqs, bad, pairs = L.read_requests(self.req, self.game)
        self.assertEqual(pairs, [(a, a)])   # a pair needs both keys among the requests
        pkg, profs = L.make_inputs(self.game, reqs, pairs, self.d / 'work')
        rec = (pkg / 'cs_req.bin').read_bytes()
        self.assertEqual(rec[:8], b'BTCDBTCD'); self.assertEqual(struct.unpack_from('<2I', rec, 0x28), (0xd8, 64))
        prof = profs / GAME
        rows = (prof / 'shader_map.tsv').read_text().splitlines()
        self.assertEqual(rows[1].split('\t'), ['cs_req.bin', '0', 'compute', a, 'requested at run time'])
        self.assertTrue((prof / 'game.tsv').is_file()); self.assertFalse((prof / 'vk_delta.tsv').exists()); self.assertFalse((prof / 'shader_seen.tsv').exists())
        self.assertIn(f'{a}\t{a}', (prof / 'shader_pairs.tsv').read_text())
        # of the game's own pairs, those with a shader of this run and no others: the build reads the table twice, and a large game has 130,000 rows
        v, p = next(ln.split()[:2] for ln in self.game.table('shader_pairs.tsv').read_text().splitlines() if ln.strip() and not ln.startswith('#'))
        for k in (v, p):
            _, profs = L.make_inputs(self.game, {k: reqs[a]}, [], self.d / 'work2')
            rows = [ln.split() for ln in (profs / GAME / 'shader_pairs.tsv').read_text().splitlines() if not ln.startswith('#')]
            self.assertIn([v, p], [r[:2] for r in rows]); self.assertTrue(all(k in r[:2] for r in rows))

    def test_requests_of_a_game_whose_search_found_nothing(self):   # split_android.py publish: header-only map, empty tables
        p = self.d / 'games' / GAME; p.mkdir(parents=True)
        (p / 'game.tsv').write_text(f'title_id\t{GAME}\nprovisional\t1\ngraphics\tnvn\nshader_groups\t\n')
        (p / 'shader_map.tsv').write_text('package\tindex\tstage\tdm_ctl_sha16\tsource\n')
        for n in ('shader_facts.tsv', 'shader_pairs.tsv', 'pso_pairs.tsv'): (p / n).write_text('')
        g = type(self.game)(p); a = self.put(5, 1)
        reqs, bad, pairs = L.read_requests(self.req, g)
        self.assertEqual((list(reqs), bad), ([a], []))
        pkg, profs = L.make_inputs(g, reqs, pairs, self.d / 'work')
        self.assertEqual(len((profs / GAME / 'shader_map.tsv').read_text().splitlines()), 2); self.assertTrue((pkg / 'cs_req.bin').stat().st_size)
        self.assertRegex(L.game_inputs(g), '[0-9a-f]{12}')

    def test_layout_request_keeps_identity(self):
        from vk_package import record_key
        ctl, code = nvn2(5, 20)
        base = shader_program.skey(ctl, code)
        controls = (ctl, ctl[:0x58] + struct.pack('<I', 1) + ctl[0x5c:])
        keys = {shader_key.compute_key(base, c) for c in controls}
        self.assertEqual(len(keys), 2)
        for c in controls:
            k = shader_key.compute_key(base, c)
            (self.req / f'{k}.ctl').write_bytes(c)
            (self.req / f'{k}.code').write_bytes(code)
        requests, bad, pairs = L.read_requests(self.req, self.game)
        self.assertEqual(bad, [])
        self.assertEqual(set(requests), keys)
        pkg, _ = L.make_inputs(self.game, requests, pairs, self.d / 'w')
        records = [b'BTCDBTCD'+r for r in (pkg / 'cs_req.bin').read_bytes().split(b'BTCDBTCD')[1:]]
        self.assertEqual([record_key(r, shader_program.skey) for r in records], sorted(keys))
        k = shader_key.compute_key(base, ctl)
        (self.req / f'{k}.ctl').write_bytes(controls[1])
        requests, bad, _ = L.read_requests(self.req, self.game)
        self.assertNotIn(k, requests)
        self.assertEqual(len(bad), 1)

    def test_nvn2_compute_layout(self):
        profile = self.d / '0400000000010000'
        profile.mkdir()
        (profile / 'game.tsv').write_text('title_id\t' + profile.name + '\n')
        game = L.G.Game(profile)
        cs, partial, covered = (self.put(5, i) for i in (1, 2, 3))
        table = game.table('shader_facts.tsv')
        original = (f'{partial}\t{{"shared":64,"tex":{{"1":"2D"}}}}\n'
                    f'{covered}\t{{"local":[32,1,1],"shared":0}}\n')
        table.write_text(original)
        requests, bad, pairs = L.read_requests(self.req, game)
        self.assertEqual(bad, [])
        def generated(keys):
            _, profiles = L.make_inputs(game, {k: requests[k] for k in keys}, pairs, self.d / 'w')
            return profiles / game.id / 'shader_facts.tsv'
        self.assertEqual(generated([covered]).read_text(), original)
        rows = dict(line.split('\t') for line in generated(requests).read_text().splitlines())
        self.assertEqual(json.loads(rows[cs]), {'local': [8, 4, 2], 'shared': 32})
        self.assertEqual(json.loads(rows[partial]), {'local': [8, 4, 2], 'shared': 64, 'tex': {'1': '2D'}})
        self.assertEqual(json.loads(rows[covered]), {'local': [32, 1, 1], 'shared': 0})
        self.assertEqual(table.read_text(), original)

    def test_nvn2_bad_compute_controls(self):
        for i, length in enumerate((0x58, 0x68, 0xd8), 1):
            k = self.put(5, i)
            f = self.req / (k + '.ctl')
            ctl = bytearray(f.read_bytes()[:length])
            if length == 0xd8: struct.pack_into('<I', ctl, 0x5c, 0)
            f.write_bytes(ctl)   # these fields lie outside the shader key
        valid = self.put(5, 4)
        requests, bad, _ = L.read_requests(self.req, self.game)
        self.assertEqual(len(bad), 3)
        self.assertEqual(list(requests), [valid])

    def test_nvn2_layout_rebuild(self):
        """An interrupted replacement changes result provenance only. A completed build settles that layout."""
        profile = self.d / '0400000000010000'
        profile.mkdir()
        (profile / 'game.tsv').write_text('title_id\t' + profile.name + '\n')
        game = L.G.Game(profile)
        key = self.put(5, 1)
        args = ['--game', game.id, '--root', str(self.d), '--build', '--work', str(self.d / 'work')]
        version = versions.SHADERS
        path = L.built_path(self.d, version)
        path.parent.mkdir(parents=True)
        path.write_text(f'{key}\tok\t{version}\n')   # before the layer supplied the missing layout
        attempts = []
        def build(pkg, lib, env, order):
            facts = (Path(env['DM_GAMES_DIR']) / game.id / 'shader_facts.tsv').read_text()
            attempts.append(json.loads(facts.split('\t')[1])['local'])
            if len(attempts) == 2: return 137
            (path.parent / '_vk_build.json').write_text(json.dumps([{'key': key, 'st': 'ok'}]))
            return 0
        with patch.object(L.G, 'load', return_value=game), patch.object(L, 'run_build', build):
            self.assertEqual(L.main(args), 0)
            self.assertEqual(L.main(args), 0)
            f = self.req / (key + '.ctl')
            ctl = bytearray(f.read_bytes())
            struct.pack_into('<3I', ctl, 0x58, 64, 1, 1)
            f.write_bytes(ctl)
            self.assertEqual(L.main(args), 137)
            self.assertEqual(L.main(args), 0)
            self.assertEqual(L.main(args), 0)
            game.table('shader_facts.tsv').write_text(f'{key}\t{{"local":[32,1,1],"shared":0}}\n')
            self.assertEqual(L.main(args), 0)
            self.assertEqual(L.main(args), 0)
            results = path.parent / 'results'
            results.mkdir(exist_ok=True)
            stale = results / (key + '.r')
            other = results / '0011223344556677.r'
            stale.touch(); other.touch()
            ctl[0xb1] ^= 1
            f.write_bytes(ctl)
            self.assertEqual(L.main(args), 0)
            self.assertFalse(stale.exists())
            self.assertTrue(other.exists())
            self.assertEqual(L.main(args), 0)
        self.assertEqual(attempts, [[8, 4, 2], [64, 1, 1], [64, 1, 1], [32, 1, 1], [32, 1, 1]])

    def test_maxwell_requests(self):
        profile = self.d / '0100000000010000'
        profile.mkdir()
        (profile / 'game.tsv').write_text('shader_key_skip\t0x770+4\n')
        game = L.G.Game(profile)
        stages = []
        for size, magic, sph in ((0x848, 0x12345678, 0x61), (0x880, 0x12345678, 5 << 10),
                                 (0x850, 0x12345679, 0), (0x838, 0, 0)):
            ctl, code = bytearray(size), bytearray(0x120)
            struct.pack_into('<2I', ctl, 0, 0x98761234, 1)
            struct.pack_into('<I', ctl, 0x20, 0x88c if size == 0x880 else size)
            struct.pack_into('<2I', ctl, 0x700, 0x100, len(code))
            ctl[0x770:0x774] = b'abcd'
            ctl[0x56] = 7    # this byte has no NVN2 stage meaning here
            struct.pack_into('<I', code, 0, magic)
            if magic == 0x12345678: struct.pack_into('<I', code, 0x30, sph)
            else: struct.pack_into('<4I', ctl, 0x748, 8, 4, 2, 17)
            key = hashlib.sha256(ctl[:0x770] + bytes(4) + ctl[0x774:] + code).hexdigest()[:16]
            (self.req / f'{key}.ctl').write_bytes(ctl)
            (self.req / f'{key}.code').write_bytes(code)
            stages.append((key, bytes(ctl), bytes(code)))
        vs, ps, cs, bare = (s[0] for s in stages)
        (self.req / 'pairs.tsv').write_text(f'{vs}\t{ps}\n')
        source_facts = f'{cs}\t{{"img":{{"0":"2D"}},"shared":64}}\n'
        game.table('shader_facts.tsv').write_text(source_facts)
        requests, bad, pairs = L.read_requests(self.req, game)
        self.assertEqual(bad, [])
        self.assertEqual(pairs, [(vs, ps)])
        self.assertEqual([requests[k][2] for k, _, _ in stages], ['vs', 'ps', 'cs', 'cs'])
        pkg, profiles = L.make_inputs(game, requests, pairs, self.d / 'work')
        for key, ctl, code in stages:
            rec = shader_program.package_record(ctl, code)
            self.assertIn(bytes(rec), (pkg / f'{requests[key][2]}_req.bin').read_bytes())
        facts = dict(l.split('\t') for l in (profiles / game.id / 'shader_facts.tsv').read_text().splitlines())
        self.assertEqual(json.loads(facts[bare]), {'local': [8, 4, 2], 'shared': 32})
        self.assertEqual(json.loads(facts[cs]), {'local': [8, 4, 2], 'shared': 64, 'img': {'0': '2D'}})
        self.assertEqual(game.table('shader_facts.tsv').read_text(), source_facts)

    def test_pair_publication(self):
        """A first vertex partner changes the mesh pixel. Further partners change only their own padding."""
        profile = self.d / '0400000000010000'
        profile.mkdir()
        (profile / 'game.tsv').write_text('title_id\t' + profile.name + '\n')
        game = L.G.Game(profile)
        v, w, p, q, ordinary = (self.put(0, i) for i in (4, 5, 20, 21, 22))
        game.table('shader_facts.tsv').write_text('0000000000000001\t' + json.dumps({'mesh': [3, 1, 0, -1, 4], 'pair': [p, q]}) + '\n')
        game.table('pso_pairs.tsv').write_text(f'0000000000000002\t{q}\n')   # a vertex outside the layer
        version = versions.SHADERS
        path = L.built_path(self.d, version)
        pairs = self.req / 'pairs.tsv'
        args = ['--game', game.id, '--root', str(self.d), '--build', '--work', str(self.d / 'work')]
        attempts = []
        def build(pkg, lib, env, order):
            digest = json.loads((path.parent / L.STATE).read_text())['layer']
            res = path.parent / 'results'
            res.mkdir(exist_ok=True)
            attempts.append(set())
            for k in order:
                result = res / f'{k}.r'
                if result.exists() and json.loads(result.read_bytes()[12:])['inputs'] == digest: continue
                attempts[-1].add(k)
                head = json.dumps({'inputs': digest}, separators=(',', ':')).encode()
                result.write_bytes(b'DMVKRES1' + struct.pack('<I', len(head)) + head)
            if len(attempts) == 2: return 137
            if len(attempts) == 3:
                with pairs.open('a') as f: f.write(f'{w}\t{p}\n')
            (path.parent / '_vk_build.json').write_text(json.dumps([{'key': k, 'st': 'ok'} for k in order]))
            return 0
        with patch.object(L.G, 'load', return_value=game), patch.object(L, 'run_build', build):
            self.assertEqual(L.main(args), 0)
            pairs.write_text(f'{v}\t{p}\n')
            self.assertEqual(L.main(args), 137)
            self.assertEqual(path.read_text().splitlines()[0], '#pairs\t0')
            self.assertEqual(L.main(args), 0)
            self.assertEqual(path.read_text().splitlines()[0], '#pairs\t34')   # concurrent append stays pending
            self.assertEqual(L.main(args), 0)
            with pairs.open('a') as f: f.write(f'{v}\t{q}\n{w}\t{ordinary}\n')
            self.assertEqual(L.main(args), 0)
            pairs.write_text(f'{v}\t{q}\n{w}\t{ordinary}\n')
            self.assertEqual(L.main(args), 0)
            with pairs.open('ab') as f: f.write(f'{v}\t{q}\n'.encode() + b'\xff')
            self.assertEqual(L.main(args), 0)
            self.assertEqual(path.read_text().splitlines()[0], f'#pairs\t{pairs.stat().st_size}')
        self.assertEqual(attempts, [{v, w, p, q, ordinary}, {v, p}, set(), {w}, {v, w}, {v, w, p}])

    def test_pair_acknowledgement(self):
        a, b, c, d = (self.put(0, i) for i in (4, 20, 5, 21))
        (self.req / 'pairs.tsv').write_text(f'{a}\t{b}\n{c}\t{d}\n')
        version = versions.SHADERS
        path = L.built_path(self.d, version)
        args = ['--game', GAME, '--root', str(self.d), '--build', '--work', str(self.d / 'work'), '--batch', '1']
        def build(pkg, lib, env, order):
            (path.parent / '_vk_build.json').write_text(json.dumps([{'key': k, 'st': 'ok'} for k in order]))
            return 0
        with patch.object(L, 'run_build', build):
            self.assertEqual(L.main(args), 0)
            self.assertFalse(path.read_text().startswith('#pairs\t68\n'))
            self.assertEqual(L.main(args), 0)
            self.assertTrue(path.read_text().startswith('#pairs\t68\n'))
        path.write_text(f'{a}\tfail\t{version}\n{b}\tfail\t{version}\n{c}\tfail\t{version}\n{d}\tfail\t{version}\n')
        before = L.read_built(self.d, version)
        with patch.object(L, 'run_build', side_effect=AssertionError('settled failures')):
            self.assertEqual(L.main(args), 0)
        self.assertTrue(path.read_text().startswith('#pairs\t68\n'))
        self.assertEqual(L.read_built(self.d, version), before)

    def test_kept_pair_acknowledgement(self):
        v, p = self.put(0, 4), self.put(0, 20)
        (self.req / 'pairs.tsv').write_text(f'{v}\t{p}\n')
        version = versions.SHADERS
        path = L.built_path(self.d, version)
        path.parent.mkdir(parents=True)
        path.write_text(f'{v}\tfail\t{version}\n{p}\tfail\t{version}\n')
        args = ['--game', GAME, '--root', str(self.d), '--build', '--work', str(self.d / 'work'), '--kept', str(self.d / 'kept')]
        with patch.object(L, 'kept_keys', return_value={v, p}), patch.object(L, 'run_build', side_effect=AssertionError('settled failures')):
            self.assertEqual(L.main(args), 0)
            self.assertTrue(path.read_text().startswith('#pairs\t34\n'))
        # A verify-only batch has no authority to acknowledge an unresolved ordinary request.
        path.write_text('#pairs\t0\n')
        missing = self.put(0, 5)
        def build(pkg, lib, env, order):
            self.assertNotIn(missing, order)
            (path.parent / '_vk_build.json').write_text(json.dumps([{'key': k, 'st': 'ok'} for k in order]))
            return 0
        with patch.object(L, 'kept_keys', return_value={v, p}), patch.object(L, 'run_build', build), patch('shader_sample.record_verify', return_value=''):
            self.assertEqual(L.main(args + ['--verify']), 0)
            self.assertTrue(path.read_text().startswith('#pairs\t0\n'))

    def test_kept_link(self):
        v, p, a, b = (self.put(0, i) for i in (4, 20, 5, 21))
        pairs = self.req / 'pairs.tsv'
        pair = f'{v}\t{p}'
        pairs.write_text(f'{pair}\n{a}\t{b}\tother\n{a}\t{b}\tlink\t\n{a}\tbad\tlink\n')
        version = versions.SHADERS
        path = L.built_path(self.d, version)
        args = ['--game', GAME, '--root', str(self.d), '--build', '--work', str(self.d / 'work'), '--kept', str(self.d / 'kept'), '--batch', '1']
        builds = []
        def build(pkg, lib, env, order):
            builds.append(set(order))
            rows = (Path(env['DM_GAMES_DIR']) / GAME / 'shader_pairs.tsv').read_text().splitlines()
            self.assertEqual(rows.count(pair), int(v in order))
            self.assertFalse(any(row.endswith('\tlink') for row in rows))
            (path.parent / '_vk_build.json').write_text(json.dumps([{'key': k, 'st': 'ok'} for k in order]))
            return 0
        with patch.object(L, 'kept_keys', return_value={v, p, a, b}), patch.object(L, 'run_build', build), patch('shader_sample.record_verify', return_value=''):
            self.assertEqual(L.main(args), 0)
            self.assertEqual(builds, [])
            old = path.read_text()
            with pairs.open('a') as f: f.write(f'{pair}\tlink\n')
            self.assertEqual(L.main(args + ['--verify']), 0)
            self.assertEqual(builds, [{a, b}])
            self.assertTrue(path.read_text().startswith(old))
            self.assertEqual(L.main(args), 0)
            self.assertEqual(builds[-1], {v, p, a, b})
            with pairs.open('a') as f: f.write(f'{pair}\tlink\n')
            self.assertEqual(L.main(args), 0)
            self.assertEqual(len(builds), 2)
            self.assertTrue(path.read_text().startswith(f'#pairs\t{pairs.stat().st_size}\n'))

    def test_link_after_failure(self):
        v, p = self.put(0, 4), self.put(0, 20)
        pairs = self.req / 'pairs.tsv'
        pairs.write_text(f'{v}\t{p}\n{v}\t{p}\tlink\n')
        version = versions.SHADERS
        path = L.built_path(self.d, version)
        results = path.parent / 'results'
        results.mkdir(parents=True)
        old = f'#pairs\t34\n{v}\tok\t{version}\t{p}\n{p}\tfail\t{version}\tpaired\n'
        path.write_text(old)
        for k in (v, p): (results / f'{k}.r').touch()
        args = ['--game', GAME, '--root', str(self.d), '--build', '--work', str(self.d / 'work')]
        attempts = []
        def build(pkg, lib, env, order):
            attempts.append(set(order))
            self.assertEqual(set(order), {v, p})
            self.assertFalse(list(results.glob('*.r')))
            if len(attempts) == 1: return 137
            (path.parent / '_vk_build.json').write_text(json.dumps([{'key': v, 'st': 'ok'}, {'key': p, 'st': 'fail'}]))
            return 0
        with patch.object(L, 'run_build', build):
            self.assertEqual(L.main(args), 137)
            self.assertEqual(path.read_text(), old)
            self.assertEqual(L.main(args), 0)
            self.assertTrue(path.read_text().startswith('#pairs\t73\n'))
            self.assertEqual(L.main(args), 0)
            self.assertEqual(len(attempts), 2)

    def test_built_tsv(self):
        a = self.put(5, 1); b = self.put(5, 3)
        reqs, _, _ = L.read_requests(self.req, self.game)
        root = self.d / 'layer'; (root / 'lib' / 'v-x').mkdir(parents=True)
        (root / 'lib' / 'v-x' / '_vk_build.json').write_text('[{"key": "%s", "st": "ok", "err": ""}]' % a)
        L.write_built(root, reqs, 'x')
        own = root / 'lib' / 'v-x' / 'built.tsv'
        self.assertEqual(own.read_text(), ''.join(f'{k}\t{"ok" if k == a else "fail"}\tx\n' for k in sorted(reqs)))   # a request the build did not report is settled as a failure
        self.assertFalse((root / 'built.tsv').exists())   # each version has its own list
        # a later run of b alone keeps a's row; a row of a key no longer requested goes
        (root / 'lib' / 'v-x' / '_vk_build.json').write_text('[{"key": "%s", "st": "ok", "err": ""}]' % b)
        (root / 'req').mkdir(); (root / 'req' / f'{a}.ctl').write_bytes(b'x'); (root / 'req' / f'{b}.ctl').write_bytes(b'x')
        with open(own, 'a') as f: f.write('ffffffffffffffff\tok\tx\n')
        L.write_built(root, [b], 'x')
        self.assertEqual(L.read_built(root, 'x'), {a: ('ok', 'x'), b: ('ok', 'x')})
        # another version (the other app sharing the pack folder) has its own list: x's rows settle nothing for it, and its run leaves x's alone
        self.assertEqual(L.read_built(root, 'y'), {})
        (root / 'lib' / 'v-y').mkdir(); (root / 'lib' / 'v-y' / '_vk_build.json').write_text('[{"key": "%s", "st": "ok", "err": ""}]' % a)
        L.write_built(root, [a], 'y')
        self.assertEqual(L.read_built(root, 'y'), {a: ('ok', 'y')}); self.assertEqual(L.read_built(root, 'x'), {a: ('ok', 'x'), b: ('ok', 'x')})
        # the older shared list at the folder's top: only its rows of the version asked count, until that version has its own
        (root / 'built.tsv').write_text(f'{a}\tok\tz\n{b}\tok\tw\n')
        self.assertEqual(L.read_built(root, 'z'), {a: ('ok', 'z')}); self.assertEqual(L.read_built(root, 'x'), {a: ('ok', 'x'), b: ('ok', 'x')})

    def test_failed_shaders_keep_their_reasons(self):
        a = self.put(5, 1); b = self.put(5, 3)
        root = self.d / 'layer'; lib = root / 'lib' / 'v-x'; lib.mkdir(parents=True); (root / 'req').mkdir()
        for k in (a, b): (root / 'req' / f'{k}.ctl').write_bytes(b'x')
        def run(key, st, err=''):
            (lib / '_vk_build.json').write_text(json.dumps([{'key': key, 'st': st, 'err': err}]))
            L.write_built(root, [key], 'x', stages={key: 'cs'})
        run(a, 'translation failed', 'no such\n opcode'); run(b, 'ok')
        self.assertEqual((lib / 'failed.tsv').read_text(), f'{a}\tcs\ttranslation failed\tno such opcode\n')   # b's run keeps a's reason
        run(a, 'ok')
        self.assertFalse((lib / 'failed.tsv').exists())

    def test_order_and_bad_pairs(self):
        a = self.put(5, 1); b = self.put(5, 2); c = self.put(5, 3)
        now = 1_000_000
        for k, t in ((a, 30), (b, 10), (c, 20)): os.utime(self.req / f'{k}.ctl', (now - t, now - t))
        (self.req / 'dead000000000000.ctl').write_bytes(b'cut'); (self.req / 'dead000000000000.code').write_bytes(b'x'); os.utime(self.req / 'dead000000000000.ctl', (now - 5, now - 5))
        (self.req / 'old0000000000000.ctl').write_bytes(b'cut'); os.utime(self.req / 'old0000000000000.ctl', (now - 600, now - 600))
        reqs, bad, _ = L.read_requests(self.req, self.game, now=now)
        self.assertEqual(list(reqs), [a, c, b])   # the order the game asked for them
        self.assertEqual(len(bad), 2)
        self.assertTrue((self.req / 'dead000000000000.ctl').exists())   # young: may be being written
        self.assertFalse((self.req / 'old0000000000000.ctl').exists())   # old: removed, the host asks again

    def test_repair_preserves_other_pixel_even_in_single_batch(self):
        v, old, other, new = 'v', 'old', 'other', 'new'
        reqs = dict.fromkeys([v, old, other, new])
        pairs = [(v, old), (other, old), (v, new)]
        live, verify = L.split_requests(reqs, pairs, set(reqs), {}, {v, new})
        self.assertEqual((live, verify), ({v, old, new}, {other}))
        wanted = {k: reqs[k] for k in reqs if k in live}
        active = [(a, b) for a, b in pairs if a in live]
        for built in ({}, {v: ('ok', 'v1')}, {new: ('ok', 'v1')}):
            self.assertEqual(set(L.pick(wanted, active, built, 'v1', batch=1, repair_vs={v})), live)

    def test_pick(self):
        reqs = {k: None for k in ('k1', 'k2', 'k3', 'k4', 'k5', 'k6')}   # in the order asked
        pairs = [('k5', 'k2')]
        built = {'k1': ('ok', 'v1'), 'k3': ('fail', 'v1'), 'k4': ('fail', 'v0')}
        self.assertEqual(L.pick(reqs, pairs, built, 'v1', batch=1), ['k1', 'k6'])   # the built one, then the newest asked
        self.assertEqual(L.pick(reqs, pairs, built, 'v1', batch=3), ['k1', 'k6', 'k5', 'k2'])   # then the next newest with its program's other stage
        self.assertEqual(L.pick(reqs, pairs, built, 'v1'), ['k1', 'k6', 'k5', 'k2', 'k4'])   # k3 failed with this version: left out; k4 with an older one: tried again; the default batch is at least BATCH_MIN
        self.assertTrue(L.settled(('fail', 'v1'), 'v1')); self.assertFalse(L.settled(('fail', ''), 'v1')); self.assertTrue(L.settled(('ok', 'v0'), 'v1'))
        stages = {k: (b'', b'', st) for k, st in zip(('k1', 'k2', 'k3', 'k4', 'k5', 'k6'), ('vs', 'ps', 'ps', 'vs', 'vs', 'cs'))}
        self.assertEqual(L.pick(stages, pairs, built, 'v1', batch=1), ['k1', 'k6'])   # a compute shader asked last still goes first
        self.assertEqual(L.pick(stages, pairs, built, 'v1', batch=3), ['k1', 'k6', 'k5', 'k2'])   # then the newest asked, programs whole
        stages['k6'] = (b'', b'', 'ps'); stages['k1'] = (b'', b'', 'cs'); built.pop('k1')
        self.assertEqual(L.pick(stages, pairs, built, 'v1', batch=1), ['k1'])   # a compute shader asked first still goes before newer draw shaders
        self.assertEqual(L.pick(stages, pairs, built, 'v1', batch=3), ['k1', 'k6', 'k5', 'k2'])

    def test_carry_results(self):
        res = self.d / 'res'; res.mkdir()
        def result(key, inputs):
            j = json.dumps({'vk': 't', 'inputs': inputs, 'key': key, 'modules': []}, separators=(',', ':')).encode()
            (res / f'{key}.r').write_bytes(b'DMVKRES1' + struct.pack('<I', len(j)) + j)
        def inputs(key):
            b = (res / f'{key}.r').read_bytes(); return json.loads(b[12:12 + struct.unpack_from('<I', b, 8)[0]])['inputs']
        for k in ('aaaaaaaaaaaaaaaa', 'bbbbbbbbbbbbbbbb', 'cccccccccccccccc', 'dddddddddddddddd'): result(k, '111111111111')
        result('eeeeeeeeeeeeeeee', '999999999999')   # of another run: left as it is
        state = {'game': 'g00000000000', 'layer': '111111111111', 'vs': {'bbbbbbbbbbbbbbbb': ['aaaaaaaaaaaaaaaa'], 'cccccccccccccccc': ['aaaaaaaaaaaaaaaa']}}
        partners = {'bbbbbbbbbbbbbbbb': ['aaaaaaaaaaaaaaaa'], 'cccccccccccccccc': ['aaaaaaaaaaaaaaaa', 'ffffffffffffffff'], 'dddddddddddddddd': ['aaaaaaaaaaaaaaaa']}
        self.assertEqual(L.carry_results(res, state, 'g00000000000', '222222222222', partners), (2, 2))
        self.assertEqual(inputs('aaaaaaaaaaaaaaaa'), '222222222222'); self.assertEqual(inputs('bbbbbbbbbbbbbbbb'), '222222222222')
        self.assertFalse((res / 'cccccccccccccccc.r').exists()); self.assertFalse((res / 'dddddddddddddddd.r').exists())   # their pixel shaders changed: translated again
        self.assertEqual(inputs('eeeeeeeeeeeeeeee'), '999999999999')
        result('aaaaaaaaaaaaaaaa', '111111111111')
        self.assertEqual(L.carry_results(res, state, 'g11111111111', '222222222222', partners), (0, 0))   # the game's own inputs changed: nothing is carried
        self.assertEqual(L.carry_results(res, None, 'g00000000000', '222222222222', partners), (0, 0))
        self.assertEqual(L.carry_results(res, state, 'g00000000000', '222222222222', partners, {'aaaaaaaaaaaaaaaa'}), (0, 0))
        self.assertEqual(inputs('aaaaaaaaaaaaaaaa'), '111111111111')

    def test_quota_stops_the_build(self):
        root = self.d / 'layer'; (root / 'req').mkdir(parents=True); (root / 'req' / 'x.code').write_bytes(b'x' * 2000)
        self.assertEqual(L.layer_bytes(root), 2000)
        self.assertEqual(L.main(['--game', GAME, '--root', str(root), '--max-bytes', '1000']), 3)
        # another version's folder (an older APK's, or the other app's) is not this version's to answer for: it never stops this build
        v = versions.SHADERS
        (root / 'lib' / 'v-000000000000' / 'results').mkdir(parents=True); (root / 'lib' / 'v-000000000000' / 'dmsh_vk.lib').write_bytes(b'o' * 5000)
        (root / 'lib' / 'v-000000000000' / 'results' / 'k.r').write_bytes(b'r' * 5000)
        (root / 'lib' / f'v-{v}').mkdir(); (root / 'lib' / f'v-{v}' / 'dmsh_vk.lib').write_bytes(b'n' * 500)
        self.assertEqual(L.layer_bytes(root, v), 2500); self.assertEqual(L.layer_bytes(root), 12500)
        self.assertEqual(L.main(['--game', GAME, '--root', str(root), '--max-bytes', '3000']), 0)   # (no request that reads back: nothing to build, and no quota stop)

    def test_killed_run_is_carried(self):
        """A run killed half way (lmkd; a Prepare that stopped it) leaves the results it wrote: the next run, whose request tables differ, carries them to its digest instead
        of translating them again, and never carries a result of another digest"""
        root = self.d / 'layer'; root.mkdir()
        self.req = root / 'req'; self.req.mkdir()
        a = self.put(5, 1); b = self.put(5, 2)
        v = versions.SHADERS; vdir = root / 'lib' / f'v-{v}'
        seen = []
        def head(k):
            f = vdir / 'results' / f'{k}.r'; d = f.read_bytes(); return json.loads(d[12:12 + struct.unpack_from('<I', d, 8)[0]])
        def fake_build(killed):
            def run(pkg, lib, env, order):
                st = json.loads((vdir / L.STATE).read_text())   # saved before the build: the digest this run writes its results with
                seen.append(st['layer'])
                (vdir / 'results').mkdir(parents=True, exist_ok=True)
                keys = [ln.split('\t')[3] for ln in (Path(env['DM_GAMES_DIR']) / GAME / 'shader_map.tsv').read_text().splitlines()[1:]]
                for k in keys[:1] if killed else keys:
                    if (vdir / 'results' / f'{k}.r').is_file() and head(k)['inputs'] == st['layer']: continue   # (a current result: the build keeps it)
                    j = json.dumps({'vk': 't', 'inputs': st['layer'], 'key': k, 'modules': [], 'translated_in': len(seen)}, separators=(',', ':')).encode()
                    (vdir / 'results' / f'{k}.r').write_bytes(b'DMVKRES1' + struct.pack('<I', len(j)) + j)
                if killed: return 137   # the process went: no built.tsv, but the state was saved as it started
                (vdir / '_vk_build.json').write_text(json.dumps([{'key': k, 'st': 'ok'} for k in keys])); return 0
            return run
        orig = L.run_build
        try:
            L.run_build = fake_build(True)
            self.assertEqual(L.main(['--game', GAME, '--root', str(root), '--build', '--work', str(self.d / 'w')]), 137)
            self.assertFalse(L.built_path(root, v).exists())
            done = [p.name[:-2] for p in (vdir / 'results').glob('*.r')]; self.assertEqual(len(done), 1)
            stray = 'eeeeeeeeeeeeeeee'   # a result of some other digest: never moved
            j = json.dumps({'vk': 't', 'inputs': '999999999999', 'key': stray, 'modules': []}, separators=(',', ':')).encode()
            (vdir / 'results' / f'{stray}.r').write_bytes(b'DMVKRES1' + struct.pack('<I', len(j)) + j)
            c = self.put(5, 3)   # a new request: the layer's tables, and so the digest, change
            L.run_build = fake_build(False)
            self.assertEqual(L.main(['--game', GAME, '--root', str(root), '--build', '--work', str(self.d / 'w')]), 0)
        finally: L.run_build = orig
        self.assertNotEqual(seen[0], seen[1])
        self.assertEqual(head(done[0])['inputs'], seen[1]); self.assertEqual(head(done[0])['translated_in'], 1)   # carried from the killed run, not translated again
        for k in {a, b, c} - {done[0]}: self.assertEqual(head(k)['translated_in'], 2)
        self.assertEqual(head(stray)['inputs'], '999999999999')
        self.assertEqual(set(L.read_built(root, v)), {a, b, c})

    def test_growing_library_never_replaces_a_fuller_one(self):
        """--live publishes the shaders done so far. When the results behind the published library are lost or have another digest, the growing one would take its shaders from a
        running game (Pragmata: 4 of 650 published over the whole library after one new request, the title from 41 to 106 ms), so that run publishes at its end only"""
        root = self.d / 'layer'; root.mkdir()
        self.req = root / 'req'; self.req.mkdir()
        many = [f'{i:016x}' for i in range(17)]
        vdir = root / 'lib' / f'v-{versions.SHADERS}'; (vdir / 'results').mkdir(parents=True)
        self.put(5, 1); live = []
        def result(k, digest):
            j = json.dumps({'vk': 't', 'inputs': digest, 'key': k}, separators=(',', ':')).encode()
            (vdir / 'results' / f'{k}.r').write_bytes(b'DMVKRES1' + struct.pack('<I', len(j)) + j)
        def run(pkg, lib, env, order):
            live.append(env['DMSH_VK_LIVE']); return 1
        def go(published, digest=None):
            for k in published:
                if digest: result(k, digest)
            with patch.object(L, 'run_build', run), patch.object(L, 'kept_keys', lambda lib: set(published)):
                L.main(['--game', GAME, '--root', str(root), '--build', '--live', '--work', str(self.d / 'w')])
            return live[-1]
        self.assertEqual(go([]), '1')             # no library yet: every shader is a gain
        self.assertEqual(go(many), '0')           # a library whose results are gone
        self.assertEqual(go(many, 'f' * 12), '0') # results of another digest: translated again as well
        self.assertEqual(go(many, json.loads((vdir / L.STATE).read_text())['layer']), '1')
        self.assertEqual(go([*many, *L.read_requests(self.req, self.game)[0]]), '1')   # one the run builds again: published once it is there

    def test_verify_batch_and_xlate_batch(self):
        """A verify run takes at most --verify-batch new shaders; --xlate-batch is that run's DMSH_VK_BATCH only (the launcher's background verify: a stop lands between calls)"""
        root = self.d / 'layer'; root.mkdir()
        self.req = root / 'req'; self.req.mkdir()
        keys = [self.put(5, i) for i in range(1, 6)]
        seen = []
        def run(pkg, lib, env, order):
            seen.append((env.get('DMSH_VK_BATCH'), len((Path(env['DM_GAMES_DIR']) / GAME / 'shader_map.tsv').read_text().splitlines()) - 1))
            return 1   # (no built.tsv, no verify record: only what the run was given counts here)
        orig = (L.run_build, L.kept_keys)
        try:
            L.run_build = run; L.kept_keys = lambda lib: set(keys)   # every request is one the kept library has: all only verify
            args = ['--game', GAME, '--root', str(root), '--build', '--work', str(self.d / 'w'), '--kept', str(self.d / 'kept'), '--verify']
            self.assertEqual(L.main(args + ['--verify-batch', '3', '--xlate-batch', '16']), 1)
            self.assertEqual(L.main(args), 1)
        finally: L.run_build, L.kept_keys = orig
        self.assertEqual(seen, [('16', 3), (None, 5)])   # the background's batch and call size; the in-game run keeps the defaults (32 a run, the build's 64 a call)
        self.assertNotIn('DMSH_VK_BATCH', os.environ)

    def test_run_build_runs_the_tool_in_process(self):
        tool = L.HERE / 'vk_android_build.py'
        calls = []
        orig = L.runpy.run_path
        prev = os.environ.get('DMSH_VK_LIVE')
        def run(path, run_name, init_globals):
            calls.append((path, list(L.sys.argv), os.environ['DM_GAME'], os.environ['DMSH_VK_LIVE'], init_globals['VK_BUILD_ORDER']))
            sys.exit(3)
        L.runpy.run_path = run
        try: rc = L.run_build('/p', '/l', {'DM_GAME': 'X', 'DMSH_VK_LIVE': '1'}, ['b', 'a'])
        finally: L.runpy.run_path = orig
        self.assertEqual(rc, 3); self.assertEqual(calls, [(str(tool), [str(tool), '--target', 'vulkan', '/p', '/l'], 'X', '1', ['b', 'a'])])
        self.assertEqual(os.environ.get('DMSH_VK_LIVE'), prev)
        self.assertNotEqual(L.os.environ.get('DM_GAME'), 'X')   # the environment is put back


    def test_game_inputs_follow_the_files(self):
        d = self.d / 'prof' / GAME; d.mkdir(parents=True)
        for f in self.game.dir.iterdir():
            if f.is_file(): (d / f.name).write_bytes(f.read_bytes())
        g = L.G.Game(d)
        first = L.game_inputs(g); self.assertEqual(first, L.dmsh_chain.inputs(g)); self.assertEqual(L.game_inputs(g), first)
        with (d / 'shader_pairs.tsv').open('a') as f: f.write('0123456789abcdef\tfedcba9876543210\n')
        self.assertNotEqual(L.game_inputs(g), first); self.assertEqual(L.game_inputs(g), L.dmsh_chain.inputs(g))

    def test_play_cores(self):
        """Little cores while a game plays; with many missing shaders the middle ones, never the fastest"""
        khz = {0: 2000, 1: 2000, 2: 2000, 3: 2800, 4: 2800, 5: 2800, 6: 2800, 7: 3200}
        def run(backlog, khz):
            sets, old = [], {k: getattr(L.os, k, None) for k in ('sched_setaffinity', 'sched_getaffinity', 'getpriority', 'cpu_count', 'listdir')}
            read = L.Path.read_text
            L.os.sched_setaffinity = lambda t, c: sets.append(set(c)); L.os.sched_getaffinity = lambda t: sets[-1]; L.os.getpriority = lambda *a: 10; L.os.cpu_count = lambda: len(khz); L.os.listdir = lambda p: ['1']
            L.Path.read_text = lambda p, *a, **k: str(khz[int(re.search(r'cpu(\d+)/', str(p))[1])])
            try: L.play_cores(backlog)
            finally:
                L.Path.read_text = read
                for k, v in old.items(): setattr(L.os, k, v) if v else delattr(L.os, k)
            return sets
        self.assertEqual(run(0, khz), [{0, 1, 2}]); self.assertEqual(run(L.BACKLOG, khz), [{3, 4, 5, 6}])
        self.assertEqual(run(L.BACKLOG, {0: 1800, 1: 1800, 2: 2800, 3: 2800}), [{0, 1}], 'two clusters: the big one stays with the game')

    def test_play_batch(self):
        self.assertEqual(L.play_batch(24, 10), 24); self.assertEqual(L.play_batch(24, 284), 94)   # a backlog: a third of it, not twelve runs of 24
        self.assertEqual(L.play_batch(24, 1278), L.PLAY_BATCH_MAX); self.assertEqual(L.play_batch(200, 1278), 200)


class LiveBuild(unittest.TestCase):
    def test_groups(self):
        order = 'ps1 cs1 vs1 ms1 vs2 ps2 ts1 ps3 ps4 cs2'.split()
        stages = {k: k[:2] for k in order}
        pairs = {'vs1': {'ps1', 'ps2', 'cached'}, 'vs2': {'ps2', 'ps3'}}
        groups = live_groups
        self.assertEqual(list(groups(order, stages, pairs, 3)), [
            ['ps1', 'vs1', 'ps2'], ['cs1', 'ms1'], ['vs2', 'ps3', 'ts1'], ['ps4', 'cs2']])
        # More pixels than one group can hold: the vertex is published with the last pixel, after its other inputs exist.
        self.assertEqual(list(groups(['vs1', 'ps1', 'ps2'], stages, pairs, 2)), [['ps1'], ['ps2', 'vs1']])
        # With a cap the limit doubles after each group: a small first group, then fewer publishes
        cs = [f'cs{i}' for i in range(20)]
        self.assertEqual([len(g) for g in groups(cs, {k: 'cs' for k in cs}, {}, 2, 8)], [2, 4, 8, 6])

    def test_even_split(self):
        batches = phase_batches
        for n, workers, sizes in ((0, 2, []), (1, 3, [1]), (5, 2, [3, 2]), (46, 2, [23, 23]), (46, 1, [46]), (2049, 3, [64] * 32 + [1])):
            with self.subTest(n=n, workers=workers):
                phase = list(range(n)); bs = batches(phase, 64, workers)
                self.assertEqual([len(b) for b in bs], sizes)
                self.assertEqual([k for b in bs for k in b], phase)

    def test_publish_reads_only_the_finished_group(self):
        order = ['old', 'p', 'v', 'bad', 'c', 'last']
        available = {'old': ('old', 'ok')}
        reads, published = [], []
        def read(group, in_memory):
            self.assertTrue(in_memory)
            reads.append(list(group))
            return {k: (k, 'fail' if k == 'bad' else 'ok') for k in group}
        class Ex:   # one batch at a time, done at once (Threads' submit / wait)
            n = t = 1
            def __init__(self, nj): self.q = []
            def submit(self, b): self.q.append(b)
            def wait(self): return self.q.pop(0)
            def close(self): pass
        with patch.multiple(vk_schedule, create=True, PROCS=1, NJ=1, XLATE_J=1, STAGE_OF=dict(zip(order, ['cs', 'ps', 'vs', 'ps', 'cs', 'cs'])), PAIRS={'v': {'p'}}, VK_BUILD_ORDER=order,
                        pool_for=lambda n: None, Threads=Ex, pixel_inputs=lambda ks: None, progress=lambda *a: None, read_results=read, write_library=lambda rs: published.append([k for k, st in rs if st == 'ok']),
                        live_published=lambda *args: None), patch.dict(os.environ, DMSH_VK_LIVE_GROUP='2'):
            translate_live(sorted(order[1:]), available)
        self.assertEqual(reads, [['p', 'v'], ['bad', 'c'], ['last']])
        self.assertEqual(published, [['old', 'p', 'v'], ['old', 'p', 'v', 'c']])
        self.assertEqual(list(available), order)   # the ordinary final write takes the last group too

    def test_publish_waits_for_the_shaders_in_use(self):
        order = ['a', 'b', 'c', 'used', 'e', 'f']; published = []
        class Ex:
            n = t = 1
            def __init__(self, nj): self.q = []
            def submit(self, b): self.q.append(b)
            def wait(self): return self.q.pop(0)
            def close(self): pass
        with patch.multiple(vk_schedule, create=True, PROCS=1, NJ=1, XLATE_J=1, STAGE_OF={k: 'cs' for k in order}, PAIRS={}, VK_BUILD_ORDER=order,
                        pool_for=lambda n: None, Threads=Ex, pixel_inputs=lambda ks: None, progress=lambda *a: None, read_results=lambda g, in_memory: {k: (k, 'ok') for k in g},
                        write_library=lambda rs: published.append([k for k, st in rs]), live_published=lambda *args: None), patch.dict(os.environ, DMSH_VK_LIVE_GROUP='2', DMSH_VK_LIVE_FIRST='gone used'):
            translate_live(order, {'old': ('old', 'ok')})
        self.assertEqual(published, [['old', 'a', 'b', 'c', 'used']])   # (not after a and b; the last group is the final write's)


class Timing(unittest.TestCase):
    """The per-run timing line (PhaseClock): the phases are read from the build's own progress lines, nothing of the chain's tools is touched"""
    def test_split(self):
        t = [100.0]; c = [(0.0, 0.0)]
        clk = L.PhaseClock(clock=lambda: t[0], cpu=lambda: c[0])
        def at(dt, user, sys_): t[0] = 100.0 + dt; c[0] = (user, sys_)
        at(2.0, 1.5, 0.2); clk.feed('progress 0 90 transla'); clk.feed('te\nstage: reading\nprogress 10 90 translate\n')
        at(30.0, 40.0, 3.0); clk.feed('progress 90 90 library\n')
        at(34.0, 43.0, 3.5); clk.feed('progress 90 90 check\nprogress 90 90 done\n')
        at(35.0, 43.5, 3.6); clk.mark('built.tsv')
        line = clk.line(90, (900, 4000), (300, 4700), 3100)
        self.assertEqual(line, 'shader_layer timing: 90 shaders in 35.0 s, 2.57/s (cpu 43.5+3.6 s): setup 2.0 s, translate 28.0 s (cpu 41.3), library 4.0 s, check 0.0 s, '
                               'after 1.0 s, built.tsv at 35.0 s; peak 3100 MB; free 900 to 300 MB, swap 4000 to 4700 MB')

    def test_no_progress(self):
        t = [0.0]; clk = L.PhaseClock(clock=lambda: t[0], cpu=lambda: (0.0, 0.0)); t[0] = 5.0
        self.assertTrue(clk.line(1).startswith('shader_layer timing: 1 shader in 5.0 s, 0.20/s'))
        self.assertIn('setup 5.0 s', clk.line(1)); self.assertIn('tail 5.0 s', clk.line(1))

    def test_first_live_library(self):
        t = [100.0]; clk = L.PhaseClock(clock=lambda: t[0], cpu=lambda: (0.0, 0.0))
        t[0] += 6.1; clk.feed('live: library '); clk.feed("with 12 shaders (2 of this run's 4) at 4.0 s\n")
        t[0] += 3.0; clk.feed("live: library with 14 shaders (4 of this run's 4) at 7.0 s\n")
        self.assertIn('first library at 6.1 s', clk.line(4))

    def test_tee_passes_text_through(self):
        import io
        clk = L.PhaseClock(); out = io.StringIO(); tee = L._Tee(out, clk)
        tee.write('progress 1 2 translate\nhello'); tee.flush(); tee.write('\n')
        self.assertEqual(out.getvalue(), 'progress 1 2 translate\nhello\n'); self.assertIn('translate', clk.at)


if __name__ == '__main__':
    unittest.main()
