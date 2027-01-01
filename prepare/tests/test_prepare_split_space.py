"""Disposable split results: exercise the real result, library, summary and delta writers without a translator."""
import collections
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import runpy
import sys
import tempfile
import tracemalloc
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import vk_results, vk_writer, vk_publish
from vk_results import read_result, write_result
from vk_writer import write_library
from vk_publish import publish
import shader_library as delta

# The split configuration reads a profile on import. This fixture needs no shader tables.
with tempfile.TemporaryDirectory() as profiles, patch.dict(sys.modules), patch.dict(os.environ, DM_GAME='0000000000000001', DM_GAMES_DIR=profiles):
    profile = Path(profiles) / os.environ['DM_GAME']
    profile.mkdir()
    (profile / 'game.tsv').write_text('shader_groups\t\nshader_note\tfixture\n')
    from prepare_shaders import SplitLibrary, build_split, main


class LibraryCheck(unittest.TestCase):
    def test_check_failure_releases_the_mapping(self):
        closed = []
        def damaged(i, _): raise ValueError('damaged entry')
        lib = SimpleNamespace(ne=1, hash_of=damaged, close=lambda: closed.append(True))
        with patch.object(delta, 'Library', lambda _: lib), self.assertRaisesRegex(ValueError, 'damaged entry'):
            delta.library_hashes('fixture', None, nj=1)
        self.assertEqual(closed, [True])

    def test_delta_lookup_does_not_queue_every_shader(self):
        import vk_resume, vk_state
        keys = [f'{i:016x}' for i in range(8192)]
        expected = dict.fromkeys(keys, '')
        lib = SimpleNamespace(index=expected, close=lambda: None)
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()), \
                patch.multiple(vk_state, create=True, GAME=None, INPUTS='', NJ=2, PAIRS={}, RES=tmp, STAGE_OF={}, VAL_ID='',
                               VKV='', _split_scope=None, cache_root=tmp, keys=keys, out=tmp, want=set()), \
                patch.multiple(vk_resume, stage=lambda _: None, result_file=lambda p, scope: (None, False), result_path=str), \
                patch.object(vk_resume, 'older_libraries', lambda *_: [lib]), patch.object(delta, 'find_entry', lambda *_: (None, None, [])):
            tracemalloc.start()
            try:
                heads, kept, _, _ = vk_resume.resume(expected, None, None)
                peak = tracemalloc.get_traced_memory()[1]
            finally:
                tracemalloc.stop()
        self.assertFalse(heads or kept)
        self.assertLess(peak, 6 << 20)

    def test_an_older_library_gives_no_shader_with_an_unplaced_image(self):
        import vk_resume, vk_state
        keys = [f'{i:016x}' for i in range(3)]
        def entry(i): e = bytearray(64); e[16] = 5; return e, bytes([10, 0, 0, 0, 0, 8 if i == 1 else 0]) + bytes(18), b'', []   # compute, one image; the second has no slot
        lib = SimpleNamespace(index=dict.fromkeys(keys, 0), version='v', close=lambda: None)
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()), \
                patch.multiple(vk_state, create=True, GAME=None, INPUTS='', NJ=2, PAIRS={}, RES=tmp, STAGE_OF=dict.fromkeys(keys, 'cs'), VAL_ID='',
                               VKV='', _split_scope=None, cache_root=tmp, keys=keys, out=tmp, want=set()), \
                patch.multiple(vk_resume, stage=lambda _: None, result_file=lambda p, scope: (None, False), result_path=str,
                               write_result=lambda k, *a, **kw: k, sync_results=lambda _: None, older_libraries=lambda *_: [lib]), \
                patch.object(delta, 'zeroed', bytes), patch.object(delta, 'find_entry', lambda k, *_: (lib, (k, *entry(int(k, 16))), [])):
            heads, kept, _, _ = vk_resume.resume(dict.fromkeys(keys, ''), None, None)
        self.assertEqual((set(heads), kept), ({keys[0], keys[2]}, {keys[0], keys[2]}))

    def test_large_check_releases_module_bytes_as_it_goes(self):
        # A finished hash task returns its stored module as well. Only its key and hash belong to the check.
        keys = [f'{i:016x}' for i in range(8192)]
        lib = SimpleNamespace(ne=len(keys), hash_of=lambda i, _: (keys[i], i, bytes(1024)))
        with patch.object(delta, 'Library', lambda _: lib):
            tracemalloc.start()
            try:
                _, hashes = delta.library_hashes('fixture', None, nj=2)
                peak = tracemalloc.get_traced_memory()[1]
            finally:
                tracemalloc.stop()
        self.assertEqual(list(hashes.items()), list(zip(keys, range(len(keys)))))
        self.assertLess(peak, 6 << 20)

    def test_resuming_keeps_keys_without_result_headers(self):
        import vk_resume, vk_state
        keys = [f'{i:016x}' for i in range(4096)]
        def result(key, scope):
            return dict(st='ok', refl={}, modules=[[0, 1024, 256, 1]], ps_inputs=[3, 7],
                        reused='previous' if key == keys[0] else None), False
        with tempfile.TemporaryDirectory() as tmp, \
                patch.multiple(vk_state, create=True, GAME=None, INPUTS='', NJ=1, PAIRS={}, RES=tmp, STAGE_OF={},
                               VAL_ID='', VKV='', _split_scope=None, cache_root=tmp, keys=keys, out=tmp, want=set()), \
                patch.multiple(vk_resume, result_file=result, result_path=str):
            tracemalloc.start()
            try:
                heads, reused, _, _ = vk_resume.resume(None, None, None)
                peak = tracemalloc.get_traced_memory()[1]
            finally:
                tracemalloc.stop()
            self.assertEqual(list(heads), keys)
            self.assertEqual(reused, {keys[0]})
            self.assertLess(peak, 1 << 20)
            live, _, _, _ = vk_resume.resume(None, None, None, live=True)
            self.assertEqual(live[keys[-1]], [3, 7])


class Space(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.peaks = []

    def fixture(self, out, interrupt, layer=False, **scope):
        res = Path(os.environ['DMSH_VK_RESULTS'])
        keys = [f'{i:016x}' for i in reversed(range(16))]
        peak = 0

        def sample():
            nonlocal peak
            peak = max(peak, sum(p.stat().st_size for d in (res, out) for p in d.iterdir()))

        def stage(*args):
            sample()
            if interrupt is True and (out / 'dmsh_vk.lib.tmp').exists() and (out / 'dmsh_vk.lib.tmp').stat().st_size >= 1 << 20:
                raise InterruptedError

        settings = dict(out=str(out), VKV='a' * 12, INPUTS='b' * 12, GAME=SimpleNamespace(id='0' * 16))
        stages = dict.fromkeys(keys, 'cs')
        self.enterContext(patch.multiple(vk_results, create=True, **settings, RES=str(res), RAW=True, VAL_ID='val',
                                         STAGE_OF=stages, _split_scope=scope.get('_split_scope')))
        self.enterContext(patch.multiple(vk_writer, create=True, **settings, stage=stage))
        self.enterContext(patch.multiple(vk_publish, create=True, **settings, stage=stage, progress=lambda _: sample(),
                                         keys=keys, want=set(), STAGE_OF=stages, RES=str(res), NJ=1, report_failures=lambda rows: None))
        for i, key in enumerate(keys):
            reflection = dict(stage='cs', flags=0, vin={}, fout={}, c1='001122' if i % 2 else '', local=[], shared=0,
                              bindings=[], drv_reads={}, variants=[0, 1], caps=[], exts=[], hmma_fns=[], precise=0,
                              vs_pad=False, extra='x' * 8192)
            modules = [(v, n, bytes([2*i+v]) * n, delta.VK['CODEC_RAW'], None)
                       for v, n in enumerate((65536, 131072))]
            write_result(key, 'ok', '', (reflection, modules), None)
        results = [read_result(k) for k in keys]
        if interrupt == 'failure':
            results[0] = (keys[0], 'translation failed', 'failed', None)
        if interrupt == 'all fail':
            results = [(k, 'translation failed', 'no tool', None) for k in keys]
        sample()
        try:
            failed, hashes = publish(results, set(), scope.get('_split_library'), False, None, False, (), scope.get('_release_split_result'), layer=layer)
        finally:
            sample()
            self.peaks.append(peak)
        self.assertEqual(len(list(res.glob('*.r'))), 0 if scope and interrupt != 'failure' else 1 if scope else len(keys))
        return dict(out=str(out), keys=keys, _hashes=hashes, FAILED=failed, RAW=True, _split_library=scope.get('_split_library'))

    def build(self, disposable, interrupt=False):
        out = self.root / str(disposable)
        out.mkdir()
        package = self.root / ('source' + str(disposable))
        package.mkdir()
        (package / '.split-source').write_text('source')
        old = out / 'dmsh_vk.lib'
        old.write_bytes(b'previous')
        argv = ['prepare', 'cache', '--target', 'vulkan', str(package), str(out)]
        def run(*args, **kwargs):
            return self.fixture(out, interrupt, **kwargs.get('init_globals', {}))
        log = io.StringIO()
        with patch.dict(os.environ, {'DMSH_VK_REQUIRE_ALL': '1' if disposable else '0'}, clear=True), \
                patch.object(sys, 'argv', argv), patch.object(runpy, 'run_path', run), contextlib.redirect_stdout(log):
            if interrupt:
                if interrupt == 'failure':
                    with self.assertRaisesRegex(SystemExit, '1 of 16 shaders did not build'): main()
                else:
                    with self.assertRaises(InterruptedError): main()
                self.assertEqual(old.read_bytes(), b'previous')
                self.assertFalse((out / '.split-source').exists())
                self.assertNotIn('DMSH_VK_RESULTS', os.environ)
                return
            main()
            self.assertNotIn('DMSH_VK_RESULTS', os.environ)
        self.assertEqual((out / 'index.json').exists(), not disposable)
        self.assertEqual((out / '.split-source').read_text(), 'source ' + hashlib.sha256(old.read_bytes()).hexdigest())
        return [log.getvalue().replace(str(out), 'out')] + [(out / f).read_bytes() for f in
                ('dmsh_vk.lib', '_vk_build.json', 'inputs.tsv')]

    def test_complete(self):
        self.assertEqual(self.build(False), self.build(True))
        self.assertLess(self.peaks[1], self.peaks[0])

    def test_check_reads_a_large_blob_in_windows(self):
        out, res = self.root / 'out', self.root / 'res'
        out.mkdir(); res.mkdir()
        with patch.dict(os.environ, dict(DMSH_VK_RESULTS=str(res)), clear=True), contextlib.redirect_stdout(io.StringIO()):
            expected = self.fixture(out, False)['_hashes']
            path = out / 'dmsh_vk.lib'
            self.assertGreater(path.stat().st_size, 2 << 20)
            original = delta.mmap.mmap
            def bounded(fd, size, **kw):
                self.assertTrue(0 < size <= 1 << 20, f'unbounded library mapping ({size})')
                return original(fd, size, **kw)
            with patch.dict(os.environ, DM_PREPARE_WINDOW_MIB='1'), patch.object(delta.mmap, 'mmap', bounded):
                lib, hashes = delta.library_hashes(path, None, nj=2)
                try:
                    self.assertEqual(hashes, expected)
                    first = next(iter(expected))
                    self.assertEqual(lib.hash_of(lib.index[first], None)[1], expected[first])
                finally:
                    lib.close()

    def test_equal_modules_stored_once(self):
        out, res = self.root / 'out', self.root / 'res'
        out.mkdir(); res.mkdir()
        with patch.dict(os.environ, dict(DMSH_VK_RESULTS=str(res)), clear=True), contextlib.redirect_stdout(io.StringIO()):
            ns = self.fixture(out, False)
            def library(key_of, release=None):
                """The library of the same 16 names; key_of(i): whose modules the name i has"""
                rows = [read_result(k) for k in ns['keys']]
                write_library([(k, st, d, (rows[i][3][0], rows[key_of(i)][3][1])) for i, (k, st, d, _) in enumerate(rows)], release)
                path = out / 'dmsh_vk.lib'
                return path.stat().st_size, delta.library_hashes(str(path), None)[1]
            size, _ = library(lambda i: i)
            pair, hashes = library(lambda i: i // 2 * 2)
            self.assertAlmostEqual(pair / size, 0.5, delta=0.01)
            # the same entries as when each name has its own copy
            with patch.object(collections, 'Counter', return_value=collections.Counter()):
                whole, copies = library(lambda i: i // 2 * 2)
            self.assertEqual((whole, copies), (size, hashes))
            released = []
            self.assertEqual(library(lambda i: i, released.append)[0], size)
            self.assertEqual(len(released), 16)

    def test_only_complete_matching_library_can_resume(self):
        folder = self.root / 'job'
        folder.mkdir()
        out = self.root / 'out'
        out.mkdir()
        def checkpoint(scope='same', version='tools'):
            record = SplitLibrary(folder, scope)
            record.start((version, 'inputs', 'validator'))
            return record
        def release(path):
            Path(path).unlink()
        with patch.dict(os.environ, {'DMSH_VK_RESULTS': str(folder)}, clear=True), contextlib.redirect_stdout(io.StringIO()):
            self.fixture(out, False, _split_library=checkpoint(), _release_split_result=release)
        library = out / 'dmsh_vk.lib'
        self.assertTrue(checkpoint().matches(library))
        self.assertFalse(checkpoint('changed').matches(library))
        self.assertFalse(checkpoint(version='other').matches(library))
        with library.open('r+b') as f:
            f.seek(-1, os.SEEK_END)
            changed = f.read()[0] ^ 1
            f.seek(-1, os.SEEK_END)
            f.write(bytes([changed]))
        self.assertFalse(checkpoint().matches(library))
        self.assertFalse(list(folder.glob('*.r')))

    def test_interrupted(self):
        self.build(False, True)
        self.build(True, True)
        self.assertLess(self.peaks[1], self.peaks[0])

    def test_strict_failure(self):
        self.build(True, 'failure')

    def test_layer_preserves_failures_outside_its_batch(self):
        out, res = self.root / 'out', self.root / 'res'
        out.mkdir(); res.mkdir()
        failed = out / 'failed.tsv'
        old = 'aaaaaaaaaaaaaaaa\tps\treflection failed\tmissing binding\n'
        failed.write_text(old)
        with patch.dict(os.environ, dict(DMSH_VK_RESULTS=str(res)), clear=True), contextlib.redirect_stdout(io.StringIO()):
            self.fixture(out, False, layer=True)
            self.assertTrue(failed.is_file())
            self.assertEqual(failed.read_text(), old)
            self.fixture(out, False)
            self.assertFalse(failed.exists())

    def test_failed_shaders_left_out_and_recorded(self):
        # a game with no bundled profile, whose missing shaders the layer can still be asked for in play: one shader in 9,769 no longer keeps the other 9,768 from it
        out, res = self.root / 'out', self.root / 'res'; failed = out / 'failed.tsv'
        out.mkdir(); res.mkdir()
        def build(how):
            log = io.StringIO()
            with patch.dict(os.environ, dict(DMSH_VK_REQUIRE_ALL='1', DMSH_VK_RESULTS=str(res), DMSH_VK_PARTIAL='1'), clear=True), contextlib.redirect_stdout(log):
                return self.fixture(out, how, _release_split_result=os.unlink), log.getvalue()
        ns, log = build('failure')
        lost, kept = ns['keys'][0], set(ns['keys'][1:])
        self.assertEqual(failed.read_text(), f'{lost}\tcs\ttranslation failed\tfailed\n')
        self.assertIn('[RED] 1 of 16 shaders did not build: the library is written without them', log)
        self.assertEqual(ns['_hashes'].keys(), kept)
        self.assertEqual({r['key'] for r in json.loads((out / '_vk_build.json').read_text()) if r['st'] == 'ok'}, kept)
        (res / f'{lost}.r').unlink()
        build(False)
        self.assertFalse(failed.exists(), 'a complete library has no record of an earlier one')
        whole = (out / 'dmsh_vk.lib').read_bytes()
        with self.assertRaisesRegex(SystemExit, '16 of 16 shaders did not build: no library written'): build('all fail')   # the tools, not the shaders
        self.assertEqual((out / 'dmsh_vk.lib').read_bytes(), whole)

    def test_only_owned_files(self):
        folder = self.root / 'results'
        folder.mkdir()
        external = self.root / '0123456789abcdef.r'
        external.write_bytes(b'preserve')
        link = folder / external.name
        def run(*args, init_globals, **kwargs):
            release = init_globals['_release_split_result']
            with self.assertRaises(ValueError): release(str(external))
            link.symlink_to(external)
            with self.assertRaises(ValueError): release(str(link))
            self.assertTrue(link.is_symlink())
            link.unlink()
            os.link(external, link)
            with self.assertRaises(ValueError): release(str(link))
            self.assertEqual(link.read_bytes(), b'preserve')
        with patch.dict(os.environ, DMSH_VK_REQUIRE_ALL='1'), patch.object(runpy, 'run_path', run):
            build_split(str(folder))
        self.assertEqual(external.read_bytes(), b'preserve')


if __name__ == '__main__': unittest.main()
