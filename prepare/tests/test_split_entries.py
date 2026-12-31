"""A fresh strict split may keep verified shader entries, never another job's temporary files."""
from pathlib import Path
import os
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
with patch.dict(os.environ, DM_GAME='0400486024DEC000'):
    import prepare_shaders as prep
    import shader_program, split_config


class StrictEntries(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.pkg = self.root / 'pkg'
        self.pkg.mkdir()
        self.game = type(split_config.GAME)(split_config.GAME.dir)
        self.game.dir = self.root / 'tables'
        self.game.dir.mkdir()
        self.game.rows = [('shader_versions', ['v0'])]
        self.enterContext(patch.object(split_config, 'GAME', self.game))
        self.enterContext(patch.object(split_config, 'KEY_SKIP', (0x770, 4)))
        self.marker = self.pkg / '.split-source'
        self.marker.write_text('a'*64)
        self.index = self.root / 'shader-index' / self.game.id
        self.keys = []
        rows = []
        for stage in ('vs', 'ps', 'cs'):
            ctl = bytearray(0x880)
            struct.pack_into('<I', ctl, 0x20, len(ctl))
            code = stage.encode() + b'XYZ123'
            key = shader_program.skey(bytes(ctl), code)
            name = stage + '.bin'
            (self.pkg / name).write_bytes(shader_program.package_record(ctl, code))
            rows.append(f'{name}\t0\t{stage}\t{key}\tsrc\n')
            self.keys.append(key)
        self.game.table('shader_map.tsv').write_text(''.join(rows))
        self.game.table('shader_pairs.tsv').write_text(' '.join(self.keys[:2]) + '\n')
        self.hashes = dict(zip(self.keys, ('1'*16, '2'*16, '3'*16)))
        self.out = self.root / 'out'
        self.out.mkdir()
        (self.out / 'dmsh_vk.lib').write_bytes(b'complete library')
        self.roots = str(self.root / 'older')
        self.enterContext(patch.dict(os.environ, dict(DM_GAMES_FIRST='1', DM_SPLIT_SELECTED='0',
              DM_SPLIT_TARGETED='0', DMSH_VK_REQUIRE_ALL='1', DMSH_VK_RESULTS=str(self.root/'job'),
              DMSH_VK_DELTA_FROM=self.roots), clear=True))

    def test_interrupted_version_retains_only_equivalent_split_scope(self):
        def scope():
            with patch.object(sys, 'argv', ['wrapper', '--target', 'vulkan', str(self.pkg), str(self.out)]):
                return prep.split_resume('cache', self.marker, self.marker.read_text())[1]
        before = scope()
        self.assertTrue(before)
        with patch.object(prep.versions, 'CODE', '000000000000'):
            self.assertEqual(scope(), before)
        self.marker.write_text('b'*64)
        self.assertNotEqual(scope(), before)
        self.marker.write_text('a'*64)
        with patch.object(prep.versions, 'SHADERS', '000000000000'):
            self.assertNotEqual(scope(), before)
        with patch.dict(os.environ, XLATE_DEBUG='0'):
            self.assertNotEqual(scope(), before)
        self.game.table('shader_pairs.tsv').write_text('')
        self.assertNotEqual(scope(), before)

    def build(self, version, effect=None):
        index = self.index / f'{self.game.id}-{version}-{"d"*64}.tsv'
        os.environ['DMSH_VK_PREPARE_INDEX'] = str(index)
        argv = ['tool', str(self.root/'cache'), '--target', 'vulkan', str(self.pkg), str(self.out)]
        self.game.rows[0] = ('shader_versions', ['v'+str(version)])
        def run(*args, init_globals=None, **kwargs):
            self.allowed = (init_globals or {}).get('PREPARE_HASHES') or {}
            self.paths = os.environ['DMSH_VK_DELTA_FROM']
            if effect:
                effect()
            return dict(out=self.out, RAW=False, _hashes=self.hashes.copy(), FAILED=getattr(self, 'failed', set()),
                        keys=self.keys, REUSED=set(self.allowed))
        with patch.object(sys, 'argv', argv), patch.object(prep.runpy, 'run_path', run):
            prep.main()
        self.assertEqual(os.environ['DMSH_VK_DELTA_FROM'], self.roots)
        return index

    def test_real_records_and_title_update(self):
        old = self.build(1)
        self.assertEqual((self.allowed, self.paths), ({}, os.devnull))
        self.assertTrue(old.is_file(), 'missing per-entry receipts for a completed split')
        self.marker.write_text('b'*64)
        with patch.object(prep.versions, 'CODE', '000000000000'):
            self.build(2)
        self.assertEqual((self.allowed, self.paths), (self.hashes, self.roots))

    def test_control_change_invalidates_pixel_and_vertex_only(self):
        self.build(1)
        path = self.pkg / 'ps.bin'
        record = bytearray(path.read_bytes())
        record[0x38+8+0x770] ^= 1
        path.write_bytes(record)
        self.assertEqual(shader_program.skey(record[0x38+8:], record[0x38:0x38+8]), self.keys[1])
        self.marker.write_text('b'*64)
        self.build(2)
        self.assertEqual(self.allowed, {self.keys[2]: '3'*16})

    def test_new_compiler_forces_clean_build(self):
        self.build(1)
        with patch.object(prep.versions, 'SHADERS', '000000000000'):
            self.build(2)
        self.assertEqual((self.allowed, self.paths), ({}, os.devnull))

    def test_untrusted_jobs_do_not_use_or_publish_receipts(self):
        self.build(1)
        for key, value in [('DMSH_VK_LOOSE','1'), ('DMSH_VK_RAW','1'), ('DMSH_VK_REQUIRE_ALL','0'),
                           ('DM_SPLIT_TARGETED','1'), ('DM_SPLIT_SELECTED','1'), ('DM_GAMES_FIRST','')]:
            with self.subTest(key=key), patch.dict(os.environ, {key:value}):
                self.assertFalse(self.build(2).exists())
                self.assertEqual((self.allowed, self.paths), ({}, os.devnull))

    def test_marker_change_and_cut_build_cannot_prime(self):
        with self.assertRaisesRegex(SystemExit, 'package changed'):
            self.build(1, lambda: self.marker.write_text('b'*64))
        self.assertFalse(self.index.exists())
        with self.assertRaisesRegex(SystemExit, 'incomplete'):
            self.build(1, lambda: self.hashes.pop(self.keys[0]))
        self.assertFalse(self.index.exists())
        self.assertFalse((self.out / '.split-source').is_file())

    def test_a_recorded_failure_leaves_receipts_of_the_rest(self):
        self.failed = {self.keys[1]}   # the pixel shader did not build, and the build said so: its vertex shader was padded without it, so only the compute shader is evidence
        index = self.build(1, lambda: self.hashes.pop(self.keys[1]))
        self.assertEqual(index.read_text().split('\t')[0], self.keys[2])
        self.assertEqual(len(index.read_text().splitlines()), 1)
        self.assertTrue((self.out / '.split-source').is_file())

    def test_reused_hash_is_verified_before_new_receipt(self):
        prior = self.build(1).read_bytes()
        with self.assertRaisesRegex(SystemExit, 'inconsistent'):
            self.build(2, lambda: self.hashes.update({self.keys[2]: '0'*16}))
        self.assertEqual([p.read_bytes() for p in self.index.glob('*.tsv')], [prior])

    def test_unavailable_cache_does_not_break_preparation(self):
        with patch.object(prep, 'save_index', side_effect=OSError('no space')):
            self.assertFalse(self.build(1).exists())
        self.assertTrue((self.out / '.split-source').is_file())


if __name__ == '__main__': unittest.main()
