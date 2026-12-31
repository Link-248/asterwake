"""Unity readers of shader_unity.py for stripped players of more Unity versions (unityfs.KNOWN_TREES), Switch 2 programs, kernels of other renderers and bundles behind a prefix or an XOR mask.
Made-up objects only: written from the layouts, read back the way the split's second pass reads a stripped file."""
import contextlib
import io
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import lz4.block

sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
import test_split_generic as g
from test_unity_shader_2021_3 import serialized_file, write
import unityfs
import scan_cache, scan_files, scan_pool, shader_archives, shader_program, shader_unity, split_config
SHADER, COMPUTE = unityfs.CLASS_SHADER, unityfs.CLASS_COMPUTE_SHADER

# type hash: the nodes of Unity's own type tree (AssetRipper's TypeTreeDumps, counts as nxnative names them)
NODES = {(SHADER, '4496e93f2179252104401c8dda0a1751'): 1222, (SHADER, 'a70f7abc6586fb35b3a0641aa81e9375'): 1222, (SHADER, '5d6434c04f879e08410f59355c6dfe0a'): 1167,
         (SHADER, '71556c0fc74d861cf024e0cd349bd987'): 1178, (SHADER, 'ba38e7fa8c2561e09fad219bd4b98f3b'): 1345, (SHADER, '31c1d774d30883c78dfe966a3fc76e7e'): 1499,
         (SHADER, '472bfa4c1a5c40f3919aaa36ff509188'): 1531, (SHADER, 'e47d12aaab7beae7d1f2f7c9fa1fba32'): 2300, (SHADER, '57f0dd2d4ef24437b4655529a673a936'): 2306,
         (COMPUTE, '781bfaa64a7e305b5de35905f0292fca'): 131, (COMPUTE, 'b2324bdca4e0f8f72db4287f5798e319'): 108, (COMPUTE, '3560e48193e55f4b8f8a36657cb38b7f'): 136}
TREES = {k: unityfs.known_tree(*k) for k in unityfs.KNOWN_TREES}


def program(stages, nvn2):
    """Unity's program code: the header's arrays (offset, control length, code length by slot), then control section + code area of each stage"""
    n = 9 if nvn2 else 6; off, nctl, ncode, body = [-1] * n, [0] * n, [0] * n, b''
    for i, (ctl, code) in stages.items(): off[i], nctl[i], ncode[i] = len(body), len(ctl), len(code); body += ctl + code
    return struct.pack(f'<{4 * n + nvn2}i', *[0] * n, *off, *nctl, *ncode, *[0] * nvn2) + body


def subprogram(code): return struct.pack('<ii', 202012090, 26) + bytes(16) + struct.pack('<ii', 0, len(code)) + code


def shader_file(h, code, plat):
    e = subprogram(code); seg = struct.pack('<IIII', 1, 16, len(e), 0) + e
    z = lz4.block.compress(seg, store_size=False); per = (lambda v: [[v]]) if 'vector<data:vector<data:unsigned int>> offsets' in unityfs.KNOWN_TREES[SHADER, h][1] else (lambda v: [v])
    if per(0) == [0]: seg = struct.pack('<III', 1, 12, len(e)) + e; z = lz4.block.compress(seg, store_size=False)
    p = {'m_BlobIndex': 0}; vert = {'m_SubPrograms': [p], 'm_PlayerSubPrograms': [[p]]}
    o = {'m_ParsedForm': {'m_Name': 'T', 'm_SubShaders': [{'m_Passes': [{'progVertex': vert}]}]}, 'platforms': [plat], 'offsets': per(0), 'compressedLengths': per(len(z)),
         'decompressedLengths': per(len(seg)), 'compressedBlob': z}
    out = bytearray(); write(TREES[SHADER, h], o, out)
    return serialized_file([bytes(out)], SHADER, h)


def bundle(x):
    """A stored UnityFS bundle (format 6) of one serialized file"""
    info = bytes(16) + struct.pack('>iIIH', 1, len(x), len(x), 0) + struct.pack('>iqqI', 1, 0, len(x), 4) + b'CAB-1\0'
    head = b'UnityFS\0' + struct.pack('>I', 6) + b'5.x.x\0' + b'2020.1.17f1\0'
    return head + struct.pack('>qIII', len(head) + 20 + len(info) + len(x), len(info), len(info), 0x40) + info + x


def scan(d):
    with tempfile.TemporaryDirectory() as t, mock.patch.object(split_config, 'COMMON', {}), mock.patch.object(split_config, 'TREES', TREES), contextlib.redirect_stdout(io.StringIO()):
        p = Path(t) / 'level0'; p.write_bytes(d)
        return scan_files.scan_file((str(p), p.name))


class UnityVersions(unittest.TestCase):
    def setUp(self):
        self.NVN = {shader_program.NV_STAGES.index('vs'): g.nvn1('vs', 1), shader_program.NV_STAGES.index('ps'): g.nvn1('ps', 2)}
        self.want = g.keys(self.NVN.values())

    def test_layouts(self):
        count = lambda n: 1 + sum(map(count, n.kids))
        for (cid, h), n in NODES.items():
            with self.subTest(h): self.assertEqual(count(unityfs.known_tree(cid, bytes.fromhex(h))), n)

    def test_stripped_shaders_reach_the_split(self):
        for cid, h in NODES:
            if cid != SHADER: continue
            with self.subTest(h):
                _, keys, _, trees = scan(shader_file(bytes.fromhex(h), program(self.NVN, False), 19))
                self.assertEqual((set(keys), trees[:1] if isinstance(trees, tuple) else ()), (self.want, ()))

    def test_switch_2_programs(self):
        two = {0: g.nvn2('vs', 1), 1: g.nvn2('ps', 2)}; h = bytes.fromhex('57f0dd2d4ef24437b4655529a673a936')
        self.assertEqual({k: v[1] for k, v in scan(shader_file(h, program(two, True), 27))[1].items()}, {shader_program.skey(*two[0]): 'vs', shader_program.skey(*two[1]): 'ps'})
        cut = program(two, True)[:-8]
        with self.assertRaises(SystemExit): shader_unity.unity_program(cut, 'x')

    def kernels(self, h, variants):
        layout = unityfs.KNOWN_TREES[COMPUTE, h][1]
        named = lambda n: {'name': n} if 'FastPropertyName' in layout else n
        def wrap(c):
            if 'variantMap' in layout: return {'variantMap': [('', {'code': c})]}
            return {'uniqueVariants': [{'code': c}]} if 'uniqueVariants' in layout else {'code': c}
        o = {'m_Name': 'Skin', 'variants': [{'targetRenderer': r, 'kernels': [{'name': named('Main'), **wrap(c)}]} for r, c in variants]}
        out = bytearray(); write(TREES[COMPUTE, h], o, out)
        return scan(serialized_file([bytes(out)], COMPUTE, h))

    def test_compute_kernels(self):
        cs, cs2 = g.nvn1('cs', 5), g.nvn2('cs', 6); one = program({5: cs}, False)
        for cid, h in NODES:
            if cid != COMPUTE: continue
            with self.subTest(h): self.assertEqual(set(self.kernels(bytes.fromhex(h), [(2, b'DXBC'), (22, one)])[1]), {shader_program.skey(*cs)})   # another renderer's kernel cost the file its shaders
        for k in unityfs.KNOWN_TREES:
            if k[1].hex().startswith('43a0948a'): self.assertEqual(set(self.kernels(k[1], [(29, program({5: cs2}, True))])[1]), {shader_program.skey(*cs2)})

    def test_cpk_middle_member_is_retried(self):
        import cpk
        stages = [{0: g.nvn1('vs', i), 4: g.nvn1('ps', i + 1)} for i in (11, 21, 31)]
        members = [bundle(shader_file(bytes.fromhex('31c1d774d30883c78dfe966a3fc76e7e'), program(s, False), 19)) for s in stages]
        for error in (b'UnityFS\0', ValueError('bad length'), IndexError('bad offset'), unityfs.NoTree('unknown layout')):
            with self.subTest(error=error), tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
                path = Path(tmp) / 'a.cpk'
                path.write_bytes(b'CPK ' + bytes(12))
                jobs = [(str(path), path.name, [('first',), ('middle',), ('last',)])]
                def scan(jobs=jobs):
                    cache = scan_cache.ScanCache(str(Path(tmp) / 'resume'), 'same')
                    return scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, ({}, {})), jobs, 1, cache=cache)[0]
                unity = shader_unity.unity_shaders
                unresolved = isinstance(error, unityfs.NoTree)
                def parse(d, label, *args, error=error, unity=unity):
                    nonlocal unresolved
                    if unresolved and label.endswith('/middle'):
                        unresolved = False
                        raise error
                    return unity(d, label, *args)
                reads = [members[0], members[1] if unresolved else error, members[2], *members]
                with mock.patch.object(cpk, 'read', side_effect=reads) as read, mock.patch.object(shader_archives, 'unity_shaders', parse):
                    _, keys, _, lost = scan()
                    self.assertEqual(set(keys), g.keys(stages[0].values()) | g.keys(stages[2].values()))
                    self.assertIsInstance(lost, tuple)
                    self.assertEqual((lost[0], lost[2]), ('unreadable', 1))
                    self.assertIn('middle', lost[1])
                    for _ in range(2):
                        _, keys, _, extra = scan()
                        self.assertEqual((set(keys), extra), (set().union(*(g.keys(s.values()) for s in stages)), {}))
                    self.assertEqual(read.call_count, 6)

    def test_bundles_behind_a_prefix_or_a_mask(self):
        d = bundle(shader_file(bytes.fromhex('31c1d774d30883c78dfe966a3fc76e7e'), program(self.NVN, False), 19))
        masked = bytes(b ^ (i % 4 == 0) for i, b in enumerate(d))
        for name, x in (('plain', d), ('prefix', g.junk(100) + d + bytes(2)), ('mask', masked)):
            with self.subTest(name): self.assertEqual(set(scan(x)[1]), self.want)
        import cpk
        found = []
        with mock.patch.object(split_config, 'COMMON', {}), mock.patch.object(cpk, 'read', lambda path, e: e[1]): shader_archives.cpk_shaders('a.cpk', 'a.cpk', [('ui/a', d), ('b', g.junk(64))], found)
        self.assertEqual({shader_program.skey(c, k) for _, _, c, k in found}, self.want)   # inside a CRI archive
        found, other = [], bundle(shader_file(bytes.fromhex('31c1d774d30883c78dfe966a3fc76e7e'), program({0: g.nvn1('vs', 71), 4: g.nvn1('ps', 72)}, False), 19))
        with mock.patch.object(split_config, 'COMMON', {}), mock.patch.object(cpk, 'read', lambda path, e: e[1]):
            _, lost = shader_archives.cpk_shaders('a.cpk', 'a.cpk', [('a', d), ('b', b'UnityFS\0'), ('c', other)], found)
        self.assertEqual({shader_program.skey(c, k) for _, _, c, k in found}, self.want | g.keys([g.nvn1('vs', 71), g.nvn1('ps', 72)]))   # a damaged one between two good ones
        self.assertEqual((lost[0], lost[2]), ('unreadable', 1))
        import tempfile, pathlib
        with tempfile.TemporaryDirectory() as t:   # an entry whose length disagrees with the table's, between two good ones
            p, whole, ents = pathlib.Path(t) / 'a.cpk', b'', []
            for name, b, size in (('a', d, len(d)), ('b', b'CRILAYLA' + bytes(300), 5000), ('c', other, len(other))): ents.append((name, len(whole), len(b), size)); whole += b
            p.write_bytes(whole); found = []
            with mock.patch.object(split_config, 'COMMON', {}): _, lost = shader_archives.cpk_shaders(str(p), 'a.cpk', ents, found)
        self.assertEqual((len({shader_program.skey(c, k) for _, _, c, k in found}), lost[2]), (len(self.want) + 2, 1))
        self.assertIsNone(unityfs.bundle_payload(g.junk(100) + d + b'more'))
        self.assertIsNone(unityfs.bundle_payload(g.junk(4096)))


if __name__ == '__main__': unittest.main()
