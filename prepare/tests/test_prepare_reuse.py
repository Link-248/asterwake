"""Full Prepare cache boundaries, interrupted writes and shader dependencies."""
import concurrent.futures
import json
from pathlib import Path
import os
import struct
import sys
import tempfile
import tracemalloc
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
with patch.dict(os.environ, DM_GAME='0400486024DEC000'):
    import prepare_shaders as shaders
    import prepare_split
    import decomp, shader_program, split_config


class Prepare(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_decode_bounds_and_multiple_frames(self):
        scan = prepare_split.PrepareScan(None, 1, None)
        zstd = decomp.zstd_mod()
        frame = zstd.compress(b'hello')
        self.assertEqual(scan.decode(frame, None), b'hello')
        self.assertIsNone(scan.decode(frame[:-1], None))
        self.assertIsNone(scan.decode(frame + frame, None))
        with patch.object(prepare_split, 'OUTPUT_LIMIT', 3):
            self.assertIsNone(scan.decode(frame, None))
        path = self.root / 'p.zs'
        path.write_bytes(frame)
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            scan = prepare_split.PrepareScan(pool, 2, None)
            self.assertIsNone(scan.submit((str(path), 'p.zs', ('range',))))
            with patch.object(prepare_split, 'INPUT_LIMIT', 1):
                self.assertIsNone(scan.submit((str(path), 'p.zs')))

    def test_split_cache_replaces_changed_content_and_rejects_a_torn_entry(self):
        from prepare.tests.split_samples import bnsh, ps, vs
        scan = prepare_split.PrepareScan(None, 1, self.root)
        def read(n):
            return scan.buffer(bnsh(vs(1), ps(n)), 'shader.zs', 'shader.zs', decomp.ZSTD_MAGIC, shader_program.Shaders(), {})
        original = read(1)
        self.assertEqual(read(1), original)
        self.assertEqual(scan.hits, 1)
        changed = read(2)
        self.assertNotEqual(changed, original)
        slot, = self.root.iterdir()
        slot.write_bytes(slot.read_bytes()[:-1])
        self.assertEqual(read(2), changed)
        self.assertEqual(scan.hits, 1)
        self.assertEqual(read(2), changed)
        self.assertEqual(scan.hits, 2)

    def test_masked_control_bytes_are_still_translation_inputs(self):
        ctl = bytearray(0x880)
        struct.pack_into('<I', ctl, 0x20, len(ctl))
        code = b'code'
        with patch.object(split_config, 'KEY_SKIP', (0x770, 4)):
            key = shader_program.skey(bytes(ctl), code)
            path = self.root / 'ps_test.bin'
            rows = {(path.name, 0): key}
            path.write_bytes(shader_program.package_record(ctl, code))
            first = shaders.record_hashes(self.root, rows)
            self.assertIn(key, first)
            ctl[0x770] = 9
            self.assertEqual(shader_program.skey(bytes(ctl), code), key)
            path.write_bytes(shader_program.package_record(ctl, code))
            self.assertNotEqual(shaders.record_hashes(self.root, rows)[key], first[key])
            path.write_bytes(shader_program.EMPTY_RECORD)
            self.assertFalse(shaders.record_hashes(self.root, rows))

    def test_package_index_and_proofs_use_the_same_bounded_windows(self):
        import mmap, shader_job
        window = 1 << 20
        ctl = bytearray(0x880)
        struct.pack_into('<I', ctl, 0x20, len(ctl))
        code = bytes(window + 9)
        key = shader_program.skey(bytes(ctl), code)
        record = shader_program.package_record(ctl, code)
        path = self.root / 'ps_test.bin'
        # The first delimiter straddles a window. The next record spans another one.
        start = window - 3
        at = start + len(shader_program.EMPTY_RECORD)
        end = at + len(record)
        path.write_bytes(bytes(start) + shader_program.EMPTY_RECORD + record + shader_program.EMPTY_RECORD + bytes(window))
        rows = {(path.name, 1): key}
        with patch.dict(os.environ, DM_PREPARE_WINDOW_MIB='1'), patch.object(mmap, 'mmap', wraps=mmap.mmap) as mapped:
            fd, offsets = shader_job.record_index(path)
            os.close(fd)
            self.assertEqual(offsets, [start, at, end, path.stat().st_size])
            self.assertEqual(shaders.record_hashes(self.root, rows), {key: shaders.signature(['ps', shaders.digest(record)])})
            self.assertTrue(all(0 < c.args[1] <= 2 * window + mmap.ALLOCATIONGRANULARITY + 7 for c in mapped.call_args_list))

    def test_package_windows_read_the_same_records_with_and_without_direct_reads(self):
        import shader_job
        empty = shader_program.EMPTY_RECORD
        path = self.root / 'ps_test.bin'
        path.write_bytes(b''.join(empty + bytes(i * 7919 % 70001) for i in range(120)) + b'end')
        data = path.read_bytes()
        expected = [m.start() for m in shader_job.MARKER.finditer(data)] + [len(data)]
        def read():
            fd, offsets = shader_job.record_index(path)
            try:
                for base, part, starts in shader_job.record_windows(fd, len(data)):
                    for a, b in zip(starts, starts[1:]): self.assertEqual(part[a:b], data[base + a:base + b])
            finally: os.close(fd)
            return offsets
        with patch.dict(os.environ, DM_PREPARE_WINDOW_MIB='1'):
            self.assertEqual(read(), expected)
            if not hasattr(os, 'O_DIRECT'): return
            real, real_read, direct = os.open, os.preadv, []
            def refused(name, flags, *a, **k):
                if flags & os.O_DIRECT: raise OSError(22, 'no direct reads here')
                return real(name, flags, *a, **k)
            with patch.object(os, 'open', refused): self.assertEqual(read(), expected)
            def opened(name, flags, *a, **k):
                fd = real(name, flags & ~os.O_DIRECT, *a, **k)
                if flags & os.O_DIRECT: direct.append(fd)
                return fd
            # Some file systems open the file and refuse the read, others stop in the middle of a block.
            for part in (None, 5000):
                def preadv(fd, buffers, offset, part=part):
                    if fd not in direct: return real_read(fd, buffers, offset)
                    if part is None: raise OSError(22, 'no direct reads here')
                    return real_read(fd, [buffers[0][:part]], offset)
                direct.clear()
                with patch.object(os, 'open', opened), patch.object(os, 'preadv', preadv): self.assertEqual(read(), expected)

    def result(self, key):
        h = json.dumps(dict(key=key, inputs='old', st='ok', modules=[[0, 3, 3, 0]])).encode()
        p = self.root / (key + '.r')
        p.write_bytes(b'DMVKRES1' + struct.pack('<I', len(h)) + h + b'abc')
        return p

    def test_generated_version_label_changes_the_stamp_but_not_translation(self):
        g = type(split_config.GAME)(split_config.GAME.dir)
        g.dir = self.root
        g.rows = [('shader_versions', ['v0']), ('nvn_control', ['a'])]
        v, p, c = ['%016x' % i for i in (1, 2, 3)]
        g.table('shader_map.tsv').write_text(''.join(f'ps.bin\t{i}\tt\t{k}\tsrc\n' for i, k in enumerate((v, p, c))))
        g.table('shader_pairs.tsv').write_text(f'{v} {p}\n')
        records = {v: 'vertex', p: 'pixel', c: 'compute'}
        with patch.object(split_config, 'GAME', g), patch.object(shaders, 'record_hashes', return_value=records):
            def proofs(tool='tool'):
                return shaders.dependencies(self.root)[0](tool)
            stamp, original = shaders.dmsh_chain.inputs(g), proofs()
            self.assertEqual(set(original), set(records))
            g.rows[0] = ('shader_versions', ['v393216'])
            self.assertNotEqual(shaders.dmsh_chain.inputs(g), stamp)
            self.assertEqual(proofs(), original)
            self.assertNotEqual(proofs('different'), original)
            g.rows[1] = ('nvn_control', ['b'])
            self.assertNotEqual(proofs(), original)
            g.rows[1] = ('nvn_control', ['a'])
            g.rows[0] = ('shader_versions', ['v0 v393216'])
            self.assertNotEqual(proofs(), original)
            g.rows[0] = ('shader_versions', ['v393216'])
            records[p] = 'changed'
            changed = proofs()
            self.assertEqual({k for k in changed if changed[k] != original[k]}, {p, v})
            del records[p]
            self.assertEqual(set(proofs()), {c})

    def test_only_whole_matching_results_and_their_dependents_survive(self):
        keys = ['pixel', 'vertex', 'compute', 'changed', 'interrupted']
        files = {k: self.result(k) for k in keys}
        proofs = {k: k for k in keys}
        old = dict(keys=proofs, inputs='old', results={k: shaders.file_hash(p) for k, p in files.items()})
        (self.root / 'proofs.json').write_text(json.dumps(old))
        files['pixel'].write_bytes(files['pixel'].read_bytes()[:-1] + b'x')
        files['interrupted'].write_bytes(files['interrupted'].read_bytes()[:6])
        proofs['changed'] = 'new record'
        self.assertEqual(shaders.retained_results(self.root, proofs, {'vertex': {'pixel'}}, 'new'), 1)
        self.assertEqual([p.stem for p in self.root.glob('*.r')], ['compute'])
        self.assertIn(b'"inputs":"new"', files['compute'].read_bytes())
        self.assertTrue(files['compute'].read_bytes().endswith(b'abc'))

    def test_result_checksum_and_header_use_one_open_and_cover_the_last_byte(self):
        key = 'pixel'
        path = self.result(key)
        proofs = {key: 'proof'}
        marker = self.root / 'proofs.json'
        original = Path.open
        for size in (3, 131073):
            with self.subTest(size=size):
                h = json.dumps(dict(key=key, inputs='old', st='ok', modules=[[0, size, size, 0]])).encode()
                data = b'DMVKRES1' + struct.pack('<I', len(h)) + h + bytes(size)
                receipt = json.dumps(dict(inputs='old', keys=proofs, results={key: shaders.digest(data)}))
                for body, count in ((data, 1), (data[:-1] + b'x', 0)):
                    path.write_bytes(body)
                    marker.write_text(receipt)
                    reads = []
                    def track(p, *args, reads=reads, **kwargs):
                        if p == path: reads.append(p)
                        return original(p, *args, **kwargs)
                    with patch.object(Path, 'open', track):
                        self.assertEqual(shaders.retained_results(self.root, proofs, {}, 'old'), count)
                    self.assertEqual(reads, [path])

    def test_split_retry_scope_is_for_one_full_job_and_package(self):
        pkg = self.root / 'pkg'
        pkg.mkdir()
        marker = pkg / '.split-source'
        marker.write_text('a' * 64)
        data = pkg / 'ps.bin'
        data.write_bytes(b'one')
        game = type(split_config.GAME)(split_config.GAME.dir)
        game.dir = self.root / 'profile'
        game.dir.mkdir()
        results = self.root / 'job'
        argv = ['builder', '--target', 'vulkan', str(pkg), 'out']
        with patch.dict(os.environ, DMSH_VK_RESULTS=str(results), DMSH_VK_REQUIRE_ALL='1', DMSH_VK_LOOSE='0'), \
                patch.object(sys, 'argv', argv), patch.object(split_config, 'GAME', game), \
                patch.object(shaders, 'producer', return_value='tool') as producer:
            def setup(cache='enabled'):
                return shaders.split_resume(cache, marker, marker.read_text())
            first = setup()
            self.assertEqual(first[0], str(results / 'strict-split'))
            self.assertEqual(first, setup())
            data.write_bytes(b'two')
            self.assertNotEqual(first, setup())
            data.write_bytes(b'one')
            pairs = self.root / 'pso_pairs.tsv'
            pairs.write_text('v p')
            self.assertNotEqual(first, setup())
            pairs.unlink()
            self.assertEqual(first, setup())
            marker.write_text('b' * 64)
            self.assertNotEqual(first, setup())
            marker.write_text('a' * 64)
            producer.return_value = 'other'
            self.assertNotEqual(first, setup())
            self.assertEqual(setup(''), (None, None))
            argv.append('0' * 16)
            self.assertEqual(setup(), (None, None))
            argv.pop()
            os.environ['DMSH_VK_REQUIRE_ALL'] = '0'
            self.assertEqual(setup(), (None, None))

    def test_split_source_bypasses_receipts_and_binds_the_whole_library(self):
        package = self.root / 'package'
        out = self.root / 'out'
        package.mkdir()
        out.mkdir()
        marker = package / '.split-source'
        published = out / '.split-source'
        library = bytes(131072) + b'x'
        (out / 'dmsh_vk.lib').write_bytes(library)
        cache = self.root / 'cache'
        args = ['tool', str(cache), '--target', 'vulkan', str(package), 'out']
        for replace in (True, False):
            marker.write_text('source')
            def build(*args, replace=replace, **kwargs):
                self.assertEqual(os.environ['DMSH_VK_DELTA_FROM'], os.devnull)
                self.assertFalse(list(Path(os.environ['DMSH_VK_RESULTS']).iterdir()))
                self.assertNotIn('init_globals', kwargs)
                if replace: marker.write_text('other')
                return {'out': out}
            with patch.object(sys, 'argv', args), patch.dict(os.environ, DMSH_VK_RESULTS='previous'), \
                 patch.object(shaders, 'producer', side_effect=AssertionError), patch.object(shaders.runpy, 'run_path', build):
                if replace:
                    with self.assertRaisesRegex(SystemExit, 'split package changed'): shaders.main()
                    self.assertFalse(published.exists())
                else:
                    shaders.main()
                    self.assertEqual(published.read_text(), 'source ' + shaders.digest(library))
                self.assertEqual(os.environ['DMSH_VK_RESULTS'], 'previous')
                self.assertFalse(cache.exists())

    def test_corrupt_manifest_is_not_an_interrupted_build(self):
        proofs = {'compute': 'proof'}
        for invalid in ([], None, 'bad', {}):
            with self.subTest(results=invalid):
                self.result('compute')
                marker = dict(keys=proofs, inputs='old', results=invalid)
                (self.root / 'proofs.json').write_text(json.dumps(marker))
                self.assertEqual(shaders.retained_results(self.root, proofs, {}, 'old'), 0)

    def test_interrupted_warm_retry_does_not_drop_checked_hashes(self):
        p = self.result('pixel')
        v = self.result('vertex')
        proofs = {'pixel': 'p', 'vertex': 'v'}
        pairs = {'vertex': {'pixel'}}
        marker = self.root / 'proofs.json'
        checked = {f.stem: shaders.file_hash(f) for f in (p, v)}
        complete = json.dumps(dict(inputs='old', keys=proofs, results=checked))
        marker.write_text(complete)
        self.assertEqual(shaders.retained_results(self.root, proofs, pairs, 'old'), 2)
        self.assertEqual(marker.read_text(), complete)
        p.write_bytes(p.read_bytes()[:-1] + b'x')
        self.assertEqual(shaders.retained_results(self.root, proofs, pairs, 'old'), 0)
        self.assertFalse(p.exists() or v.exists())

    def test_retry_keeps_a_whole_pending_result_and_rejects_a_short_header(self):
        proofs = {'compute': 'c', 'short': 's'}
        self.result('compute')
        p = self.result('short')
        header = json.dumps(dict(inputs='old', key='short', st='ok', modules=[])).encode()
        p.write_bytes(b'DMVKRES1' + struct.pack('<I', len(header) + 1) + header)
        (self.root / 'proofs.json').write_text(json.dumps(dict(inputs='old', keys=proofs)))
        self.assertEqual(shaders.retained_results(self.root, proofs, {}, 'old'), 1)
        self.assertFalse(p.exists())

    def test_resume_releases_duplicate_proofs_before_listing_results(self):
        proofs = {f'{i:016x}': f'{i:064x}' for i in range(4096)}
        marker = self.root / 'proofs.json'
        pending = json.dumps(dict(inputs='old', keys=proofs))
        marker.write_text(pending)
        self.result(next(iter(proofs)))
        glob = Path.glob
        def listing(folder, pattern):
            self.assertLess(tracemalloc.get_traced_memory()[0], 256 << 10)
            return glob(folder, pattern)
        with patch.object(Path, 'glob', listing):
            tracemalloc.start()
            try: self.assertEqual(shaders.retained_results(self.root, proofs, {}, 'old'), 1)
            finally: tracemalloc.stop()
        self.assertEqual(marker.read_text(), pending)

    def test_interrupted_update_keeps_validated_hashes_across_retag(self):
        for stamp in ('old', 'next'):
            with self.subTest(stamp=stamp):
                paths = {k: self.result(k) for k in ('pixel', 'vertex', 'compute', 'update')}
                proofs = {k: k for k in paths}
                pairs = {'vertex': {'pixel'}}
                marker = self.root / 'proofs.json'
                checks = {k: shaders.file_hash(p) for k, p in paths.items()}
                marker.write_text(json.dumps(dict(inputs='old', keys=proofs, results=checks)))
                proofs['update'] = 'changed'
                self.assertEqual(shaders.retained_results(self.root, proofs, pairs, stamp), 3)
                self.assertFalse(paths['update'].exists())
                p = paths['pixel']
                p.write_bytes(p.read_bytes()[:-1] + b'x')
                self.assertEqual(shaders.retained_results(self.root, proofs, pairs, stamp), 1)
                self.assertEqual([f.stem for f in self.root.glob('*.r')], ['compute'])

    def test_update_releases_each_retained_reflection(self):
        proofs = {str(i): str(i) for i in range(20)}
        checks = {}
        marker = self.root / 'proofs.json'
        for key in proofs:
            path = self.root / (key + '.r')
            h = json.dumps(dict(key=key, inputs='old', st='ok', refl={'data': 'x' * (128 << 10)},
                                modules=[[0, 3, 3, 0]])).encode()
            path.write_bytes(b'DMVKRES1' + struct.pack('<I', len(h)) + h + b'abc')
            checks[key] = shaders.file_hash(path)
        marker.write_text(json.dumps(dict(inputs='old', keys=proofs, results=checks)))
        tracemalloc.start()
        try:
            self.assertEqual(shaders.retained_results(self.root, proofs, {'0': {'1'}}, 'new'), len(proofs))
            peak = tracemalloc.get_traced_memory()[1]
        finally:
            tracemalloc.stop()
        self.assertLess(peak, 1500 << 10)
        self.assertEqual(json.loads(marker.read_bytes())['retained'],
                         {k: shaders.file_hash(self.root / (k + '.r')) for k in proofs})

    def test_certificates_preserve_mesh_dual_and_pixel_dependencies(self):
        g = type(split_config.GAME)(split_config.GAME.dir)
        g.dir, g.rows = self.root, []
        v, p, m, c = ['%016x' % i for i in range(4)]
        records = {k: shaders.digest(k.encode()) for k in (v, p, m, c)}
        g.table('shader_map.tsv').write_text(''.join(f'ps.bin\t{i}\tt\t{k}\tsrc\n' for i, k in enumerate(records)))
        g.table('shader_pairs.tsv').write_text(f'{v} {p}\n{v} {p}\n')
        g.table('dual_want.tsv').write_text(p + '\n')
        def sig(items):
            return shaders.digest(json.dumps(items, sort_keys=True, separators=(',', ':')).encode())
        with patch.object(split_config, 'GAME', g), patch.object(shaders, 'record_hashes', return_value=records):
            for size in (32, 64):
                fact = json.dumps(dict(mesh=True, pair=[p], size=size))
                g.table('shader_facts.tsv').write_text(f'{m}\t{fact}\n')
                facts = shaders.digest(fact.encode())
                common = sig(['tool', g.id, shaders.digest(b'')])
                hashes = {k: sig([common, rec, facts if k == m else None, k == p,
                                  [(m, facts)] if k == p else [], k == p]) for k, rec in records.items()}
                expected = {k: sig([h, [hashes[p]] if k == v else []]) for k, h in hashes.items()}
                certify, pairs = shaders.dependencies(self.root)
                self.assertEqual(pairs, {v: {p}})
                self.assertEqual(certify('tool'), expected)
                self.assertNotEqual(certify('different'), expected)
                self.assertEqual(certify('tool'), expected)
                if size == 32: first = expected
                else: self.assertEqual({k for k in records if expected[k] != first[k]}, {m, v, p})

    def test_index_needs_exact_inputs_and_complete_pixel_dependencies(self):
        vs, ps, cs = ['%016x' % i for i in (1, 2, 3)]
        proofs = {k: k * 4 for k in (vs, ps, cs)}
        path = self.root / 'build.tsv'
        shaders.save_index(path, proofs, {vs: {ps}}, {vs: vs, cs: cs})
        self.assertEqual(shaders.indexed_hashes(self.root, proofs), {cs: cs})
        outputs = {k: k for k in proofs}
        shaders.save_index(path, proofs, {vs: {ps}}, outputs)
        self.assertEqual(shaders.indexed_hashes(self.root, proofs), outputs)
        self.assertEqual(shaders.indexed_hashes(self.root, {vs: 'changed', cs: proofs[cs]}), {cs: cs})
        path.write_bytes(path.read_bytes()[:-2])
        self.assertEqual(shaders.indexed_hashes(self.root, proofs), {vs: vs, ps: ps})

    def test_shaders_of_the_released_versions_are_kept(self):
        # An index a release wrote stays valid until DM_SHADERS_VERSION changes, also when producer() is rewritten.
        if shaders.versions.SHADERS != '70d74679d1a9': self.skipTest('the shaders of 2.0.x are converted again')
        released = shaders.RELEASED[shaders.producer()]
        keys = ['%016x' % i for i in range(len(released) + 2)]
        def certify(tool): return {k: shaders.signature([tool, k]) for k in keys}
        for key, tool in zip(keys, (*released, shaders.producer(), 'another build')):
            shaders.save_index(self.root / f'{key}.tsv', certify(tool), {}, {key: key})
        self.assertEqual(shaders.known_hashes(self.root, certify(shaders.producer()), certify), {k: k for k in keys[:-1]})


if __name__ == '__main__':
    unittest.main()
