"""vk_android_build.py's result files (<RES>/<key>.r): written whole (temporary name, fsync, rename), and a file shorter or longer than its head says, what a stop left
on storage that lost the end of a renamed file (#82), is not a result: the start's check (result_file) has it translated again, and read_result raises ResultCut for one
cut later, which the build translates again instead of stopping."""
import errno
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
import vk_batch
import vk_results
from vk_publish import gaps_of
from vk_results import (StoredRefl, ResultCut, _tmp_owner_gone, pack_module, read_result, refl_of, report_failures,
                        result_file, result_head, split_files, stored_bytes, sync_results, write_result)


class Results(unittest.TestCase):
    def setUp(self):
        self.res = Path(tempfile.mkdtemp(prefix='vkres_'))
        self.enterContext(mock.patch.multiple(vk_results, create=True, RES=str(self.res), out=self.res, GAME=mock.Mock(id='fixture'),
                                              VKV='vk0', INPUTS='in0', RAW=False, VAL_ID='val0', STAGE_OF={}, _split_scope=None, ZSTD_LEVEL=19))

    def tearDown(self):
        shutil.rmtree(self.res, ignore_errors=True)

    def write(self, key, mods=((0, b'\x03\x02\x23\x07' * 8), (1, b'\x03\x02\x23\x07' * 3))):
        vk_results.STAGE_OF[key] = 'ps'
        write_result(key, 'ok', '', ({'stage': 'ps'}, [(v, len(b), b, 0, None) for v, b in mods]), {'in0'})
        return self.res / f'{key}.r'

    def test_split_retry_requires_matching_inputs_and_all_stored_bytes(self):
        key = '00000000000000aa'
        read = result_file
        path = self.write(key)
        scope = 'a' * 64
        self.assertIsNone(read(str(path), scope)[0])
        vk_results._split_scope = scope
        self.write(key)
        self.assertEqual(read(str(path), scope)[0]['key'], key)
        self.assertIsNone(read(str(path), 'b' * 64)[0])
        saved = path.read_bytes()
        for bad in (saved[:-1], saved[:-1] + b'x', saved.replace(b'in0', b'in1')):
            path.write_bytes(bad)
            self.assertIsNone(read(str(path), scope)[0])
        write_result(key, 'translation failed', 'retry', None, None)
        self.assertIsNone(read(str(path), scope)[0])

    def test_split_retry_reclaims_only_the_unpublished_library(self):
        files = split_files
        old = self.res / 'dmsh_vk.lib'
        old.write_bytes(b'previous')
        partial = self.res / 'dmsh_vk.lib.tmp'
        partial.write_bytes(b'unfinished')
        saved = self.write('00000000000000bb')
        self.assertEqual(files(self.res, self.res), {saved.stem})
        self.assertFalse(partial.exists())
        partial.symlink_to(old)
        with self.assertRaises(ValueError): files(self.res, self.res)
        self.assertTrue(partial.is_symlink())
        partial.unlink()
        saved.unlink()
        os.link(old, saved)
        with self.assertRaises(ValueError): files(self.res, self.res)
        self.assertEqual(old.read_bytes(), b'previous')

    def test_integer_vertex_pass_keeps_its_own_failure(self):
        import vk_finish
        key = 'vertex'
        vk_results.STAGE_OF[key] = 'vs'
        def first_pass(jobs, folder, tag):
            (Path(folder) / (tag + '.res.json')).write_text('{}')
            (Path(folder) / (tag + '.spv')).write_bytes(b'first pass')
            return mock.Mock(stderr='', returncode=0)
        job = mock.Mock(job_for=lambda *a: ({'stage': 'vs', 'attr': {}}, None))
        with mock.patch.multiple(vk_batch, create=True, w=str(self.res), loc={key: ('pack', 0)}, _rec=lambda *a: b'', FACTS=None,
                                 ANSWERS={}, STAGE_OF=vk_results.STAGE_OF, PS_INPUTS={}, TWINS={}, BATCH=1, shader_job=job,
                                 stopped=lambda: False, translate=first_pass), \
                mock.patch.multiple(vk_finish, Module=lambda data: None, integer_only_inputs=lambda m: {0: 1},
                                    translate=lambda *a: mock.Mock(stderr='input rejected', returncode=1)):
            vk_batch.run_batch([key], False)
        self.assertEqual(read_result(key), (key, 'translation failed', 'integer-input retranslation: input rejected', None))

    def test_log_cleanup_keeps_the_shader_failure(self):
        from vk_tools import XlateLib
        log = self.res / 'batch.log'
        reason = '[RED] vertex: unsupported input format\n'
        log.write_text(reason)
        with mock.patch('ctypes.CDLL') as library, mock.patch('os.unlink', side_effect=PermissionError(errno.EPERM, 'read only')):
            library.return_value.dmsh_xlate_main.return_value = 1
            self.assertEqual(XlateLib('fixture')([], str(log)).stderr, reason)

    def test_a_shader_lost_on_full_storage_names_the_storage(self):
        key, full = '00000000000000aa', OSError(errno.ENOSPC, 'No space left on device')
        job = mock.Mock(job_for=lambda *a: ({'code': ''}, None))
        with mock.patch.multiple(vk_batch, create=True, w=str(self.res), loc={key: ('pack', 0)}, _rec=lambda *a: b'', FACTS=None, ANSWERS={}, STAGE_OF={key: 'ps'}, PS_INPUTS={}, TWINS={},
                                 BATCH=1, shader_job=job, stopped=lambda: False, translate=lambda *a: mock.Mock(stderr='', returncode=1)):
            vk_batch.run_batch([key], False)   # room left: the shader has no result, a rerun translates it
            with mock.patch('os.fsync', side_effect=full), self.assertRaisesRegex(OSError, 'No space left'): vk_batch.run_batch([key], False)
        self.assertEqual(os.listdir(self.res), [])

    def test_whole_file(self):
        p = self.write('00000000000000aa')
        self.assertEqual(result_file(str(p))[1], False)
        self.assertEqual(result_head(str(p))['ps_inputs'], ['in0'])
        key, st, _, (refl, mods) = read_result('00000000000000aa')
        self.assertIsInstance(refl, StoredRefl)   # left in the file until the library needs it: a large game's reflections took 4.4 GB as dicts
        self.assertEqual((key, st, refl_of(refl)), ('00000000000000aa', 'ok', {'stage': 'ps'}))
        self.assertEqual(read_result('00000000000000aa', in_memory=True)[3][0], {'stage': 'ps'})
        self.assertEqual([stored_bytes(m[2]) for m in mods], [b'\x03\x02\x23\x07' * 8, b'\x03\x02\x23\x07' * 3])
        self.assertEqual([n for n in os.listdir(self.res)], ['00000000000000aa.r'])   # no temporary file left

    def test_resume_after_compression_level_change(self):
        try: from compression import zstd
        except ImportError:
            try: from backports import zstd
            except ImportError: self.skipTest('no zstd in this Python')
        self.enterContext(mock.patch.object(vk_results, 'zstd', zstd))
        data = b'\x03\x02\x23\x07' * 1024
        keys = ('00000000000000aa', '00000000000000bb')
        with mock.patch.dict(os.environ, DMSH_VK_RAW='0', DMSH_VK_LOOSE='1'):
            for key, level in zip(keys, (9, 3)):
                vk_results.ZSTD_LEVEL = level
                vk_results.STAGE_OF[key] = 'ps'
                packed, codec = pack_module(data)
                self.assertEqual(codec, vk_results.VK['CODEC_ZSTD'])
                write_result(key, 'ok', '', ({'stage': 'ps'}, [(0, len(data), packed, codec, None)]), set())
            for key in keys:
                self.assertEqual(result_file(str(self.res / f'{key}.r'))[0]['key'], key)
                self.assertEqual(read_result(key)[3][1][0][4], data)

    def test_cut_modules(self):   # #82: the head whole, the modules not: not a result, so the shader is translated again
        p = self.write('00000000000000bb')
        with open(p, 'r+b') as f: f.truncate(p.stat().st_size - 5)
        self.assertEqual(result_file(str(p)), (None, True))
        self.assertIsNone(result_head(str(p)))
        with self.assertRaises(ResultCut): read_result('00000000000000bb')

    def test_cut_head(self):
        p = self.write('00000000000000cc')
        with open(p, 'r+b') as f: f.truncate(20)
        self.assertEqual(result_file(str(p)), (None, True))

    def test_longer_than_head(self):   # bytes past the modules: not what write_result made
        p = self.write('00000000000000dd')
        with open(p, 'ab') as f: f.write(b'\0' * 16)
        self.assertEqual(result_file(str(p)), (None, True))

    def test_stale_is_not_cut(self):   # another library version's result: rebuilt, but not reported as cut
        p = self.write('00000000000000ee')
        vk_results.VKV = 'vk1'
        self.assertEqual(result_file(str(p)), (None, False))

    def test_failure_without_modules(self):
        vk_results.STAGE_OF['00000000000000ff'] = 'vs'
        write_result('00000000000000ff', 'translation failed', 'no spv', None, None)
        h, cut = result_file(str(self.res / '00000000000000ff.r'))
        self.assertEqual((h['st'], cut), ('translation failed', False))

    def test_failed_module_diagnostics(self):
        key = '00000000000000fa'
        vk_results.STAGE_OF[key] = 'cs'
        err = 'OpLoad Result Type differs and does not match Pointer'
        status = 'spirv-val failed'
        write_result(key, status, err, {'vk_module': 4, 'raw_validation': 'pass'}, None, arch='Ampere')
        report = self.res / 'last-failed-in0.jsonl'

        def row(message):
            with mock.patch('builtins.print'):
                report_failures([(key, status, message, None)])
            return json.loads(report.read_text())

        failure = row(err)
        self.assertEqual((failure['stage'], failure['architecture'], failure['vk_module'], failure['raw_validation']),
                         ('compute', 'Ampere', 4, 'pass'))
        self.assertEqual((failure['translation'], failure['validation']), ('pass', 'fail'))
        self.assertNotIn('variant', failure)
        self.assertNotIn('vk_module', row('unrelated failure'))
        (self.res / (key + '.r')).write_bytes(b'cut')
        self.assertNotIn('raw_validation', row(err))
        self.assertEqual(row(err)['architecture'], '?')

    def test_what_the_translator_left_out_is_named(self):   # the preparation's log counts these; how it solved something else is not one of them
        self.assertEqual(gaps_of(['translator: Shader instruction Jmx is not implemented.', 'translator: Invalid instruction at 0x0001A8 (0x5080000000000000).',
                                  'translator: Invalid instruction at 0x0002F0 (0x5080000000000000).', 'translator: Attribute offset 0x2C is not valid.', 'translator: Attribute offset 0x5C is not valid.',
                                  'translator: Global memory operation "Load" traced to no storage buffer: it goes through the memory pool table.',
                                  'FP64 lowered to FP32 (DoubleToFloat)']),
                         {'Shader instruction Jmx is not implemented.', 'Invalid instruction (5080...).', 'Attribute offset 0x2C is not valid.'})

    def test_not_a_result(self):
        (self.res / '0000000000000011.r').write_bytes(b'not a result')
        self.assertEqual(result_file(str(self.res / '0000000000000011.r')), (None, False))
        self.assertEqual(result_file(str(self.res / 'missing.r')), (None, False))

    def test_kept_shaders_one_sync(self):   # a delta's kept shaders: written unflushed and unnamed, then one os.sync for all of them before they take their names
        keys = [f'{i:016x}' for i in range(1, 6)]; tmps = []
        for k in keys:
            vk_results.STAGE_OF[k] = 'ps'
            t = write_result(k, 'ok', '', ({'stage': 'ps', 'reused': 'v0'}, [(0, 8, b'\x03\x02\x23\x07' * 2, 0, None)]), None, sync=False)
            self.assertTrue(t.endswith('.tmp') and os.path.isfile(t)); tmps.append((t, k))
        self.assertEqual([n for n in os.listdir(self.res) if n.endswith('.r')], [])   # no result under its name before the sync
        order = []
        with mock.patch.object(os, 'sync', lambda: order.append('sync'), create=True), mock.patch.object(os, 'fsync', side_effect=AssertionError('an fsync each')), \
                mock.patch.object(os, 'replace', side_effect=lambda a, b, _r=os.replace: (order.append('replace'), _r(a, b))):
            sync_results(tmps)
        self.assertEqual(order, ['sync'] + ['replace'] * len(keys))
        self.assertEqual(sorted(os.listdir(self.res)), [k + '.r' for k in keys])
        for k in keys: self.assertEqual(result_file(str(self.res / f'{k}.r'))[0]['reused'], 'v0')

    def test_kept_shaders_without_os_sync(self):   # Windows: an fsync each, still before the rename
        vk_results.STAGE_OF['0000000000000077'] = 'ps'
        t = write_result('0000000000000077', 'ok', '', ({'stage': 'ps'}, []), None, sync=False)
        n = []
        real = os.fsync
        with mock.patch.object(os, 'sync', create=True) as sy:
            del os.sync
            try:
                with mock.patch.object(os, 'fsync', side_effect=lambda fd: (n.append(fd), real(fd))): sync_results([(t, '0000000000000077')])
            finally: os.sync = sy
        self.assertEqual(len(n), 1); self.assertTrue((self.res / '0000000000000077.r').is_file())

    def test_stale_temporary_files(self):   # a stopped build's (this process, or one that ended) go at the start; a running build's stay
        gone = _tmp_owner_gone
        self.assertTrue(gone(f'0000000000000001.r.{os.getpid()}.tmp'))
        self.assertTrue(gone('0000000000000001.r.notapid.tmp'))
        if os.name != 'nt':
            self.assertFalse(gone(f'0000000000000001.r.{os.getppid()}.tmp'))
            child = subprocess.Popen([sys.executable, '-c', '']); child.wait()   # a pid whose process has ended
            self.assertTrue(gone(f'0000000000000001.r.{child.pid}.tmp'))
            self.assertTrue(gone('0000000000000001.r.99999999999.tmp'))   # no pid is that large

if __name__ == '__main__':
    unittest.main()
