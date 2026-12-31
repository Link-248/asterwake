"""vk_android_build.py's worker interpreters (DMSH_VK_PROCS): the parent's Pool and the workers' loop (serve), run in a tiny
fixture build whose batches write one file per shader from its package record (and, for a vertex shader, its pixel shaders' inputs, as the real build pads it).
Checked: every shader's file is what one thread writes, the progress counts every batch once, the translator gate holds across interpreters, a worker's error ends the
build with its message, workers that cannot start leave the build to threads, and a stop (the phone's Pause: KeyboardInterrupt) ends the workers after the shader in hand.
Skipped without concurrent.interpreters (Python 3.14)."""
from unittest.mock import patch
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import textwrap
import time
import unittest
from pathlib import Path
REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
import vk_batch
from vk_batch import share_twins, with_twins, write_twins

try:
    from concurrent import interpreters   # noqa: F401
    HAVE = True
except ImportError:
    HAVE = False

# The pool runs the fixture by path in each interpreter. It supplies a small batch function and the same tables as the build.
FIXTURE = textwrap.dedent('''
    import itertools, json, os, signal, sys, threading, time, weakref
    E = os.environ
    sys.path.insert(0, E['FIX_ROOT'])
    import prepare, vk_batch, vk_state, vk_workers, vk_schedule
    from vk_workers import bind_workers, close_pool, pool_for, run_worker, Threads
    from vk_schedule import run_graph
    from vk_batch import with_twins
    from vk_package import packs
    dm_dir, RES, w = E['FIX_PKG'], E['FIX_RES'], E['FIX_W']
    WORKER = globals().get('VK_BUILD_WORKER')
    if WORKER and E.get('FIX_SETUP_FAIL'): sys.exit('[RED] this worker cannot start')
    NJ, PROCS, XLATE_J, DELAY = int(E['FIX_J']), int(E['FIX_PROCS']), int(E['FIX_XLATE_J']), float(E.get('FIX_DELAY', '0'))
    MAP = json.loads(E['FIX_MAP'])   # key -> [file, record]
    loc = {} if WORKER else {k: tuple(v) for k, v in MAP.items()}
    STAGE_OF = {} if WORKER else {k: v[0][:2] for k, v in MAP.items()}
    pc_of = {} if WORKER else {k: 'pc-' + k for k in MAP}
    PAIRS = json.loads(E['FIX_PAIRS'])
    PS_INPUTS, TWINS = {}, {}
    XLATE_GATE = threading.Semaphore(XLATE_J)

    def _rec(name, k):
        fd, offs = packs[name]
        return os.pread(fd, offs[k + 1] - offs[k], offs[k])

    def stopped(): return False

    def progress(stage, add=0): print(f'progress {add} {stage}', flush=True)

    class Module: pass   # as a shader's objects that hold themselves
    LEFT = []

    def run_batch(batch, count=True):
        if WORKER:
            active = set(batch).union(*(TWINS.get(k, ()) for k in batch))
            assert all(pc_of[k] == 'pc-' + k and STAGE_OF[k] == MAP[k][0][:2] for k in active)
            if WORKER['threads'] == 1:   # on device: nothing left from earlier batches
                assert set(loc) == set(STAGE_OF) == set(pc_of) == active
                assert TWINS.keys() <= set(batch)
                assert PS_INPUTS.keys() <= set().union(*(PAIRS.get(k, ()) for k in active))
        with open(os.path.join(RES, 'left'), 'a') as f: f.write(f'{sum(r() is not None for r in LEFT)}\\n')
        for key in batch:
            if WORKER: m = Module(); m.me = m; LEFT.append(weakref.ref(m)); del m
            if key == 'boom': raise RuntimeError('the translator failed here')
            data = _rec(*loc[key])
            with XLATE_GATE:   # each holder leaves a file: their count is the calls at once
                mine = os.path.join(RES, 'gate', f'{os.getpid()}_{threading.get_native_id()}_{key}')
                open(mine, 'w').close()
                n = len(os.listdir(os.path.join(RES, 'gate')))
                with open(os.path.join(RES, 'gate_max'), 'a') as f: f.write(f'{n}\\n')
                time.sleep(0.005)
                os.unlink(mine)
            if stopped(): break
            if STAGE_OF[key] == 'ps':
                PS_INPUTS[key] = set(data[:3])
                out = ''
            else: out = json.dumps(sorted(set().union(*[PS_INPUTS.get(p, set()) for p in PAIRS.get(key, ())])))
            with open(os.path.join(RES, key + '.tmp'), 'w') as f: f.write(data.hex() + ' ' + out)
            os.replace(os.path.join(RES, key + '.tmp'), os.path.join(RES, key))
            for t in TWINS.get(key, ()):   # as write_twins: the twin's own place, the result of key
                with open(os.path.join(RES, t), 'w') as f: f.write(f'{loc[t]} {key}')
            time.sleep(DELAY)
        if count: progress('translate', with_twins(batch))

    def bind_batch(work, read, stop, gate):
        global w, _rec, stopped, XLATE_GATE
        w, _rec, stopped, XLATE_GATE = work, read, stop, gate

    vk_state.NJ, vk_state.XLATE_J, vk_state.dm_dir = NJ, XLATE_J, dm_dir
    vk_state.loc, vk_state.pc_of, vk_state.STAGE_OF = loc, pc_of, STAGE_OF
    vk_state.PAIRS, vk_state.PS_INPUTS, vk_state.TWINS = PAIRS, PS_INPUTS, TWINS
    vk_state._split_scope = None
    vk_batch.TWINS = TWINS
    vk_workers.run_batch = run_batch
    vk_workers.progress = vk_schedule.progress = progress
    vk_workers.bind_batch = bind_batch
    if WORKER: run_worker(WORKER)
    bind_workers(__file__, w, PROCS)

    signal.signal(signal.SIGINT, signal.default_int_handler)
    for name in sorted({v[0] for v in MAP.values()}):
        p = os.path.join(dm_dir, name); d = open(p, 'rb').read()
        offs = [i for i in range(0, len(d), 8)] + [len(d)]
        packs[name] = (os.open(p, os.O_RDONLY), offs)
    BATCH = int(E['FIX_BATCH'])
    TWINS.update(json.loads(E.get('FIX_TWINS', '{}')))   # share_twins: these are not in a batch of their own
    def read_inputs(k):   # a pixel shader's inputs from its result file, as the tool's parent takes them from the result heads
        if os.path.exists(os.path.join(RES, k)): PS_INPUTS[k] = set(bytes.fromhex(open(os.path.join(RES, k)).read().split()[0])[:3])
    try:
        if E.get('FIX_GRAPH'):   # translate_live's graph: the vertex shaders listed first, each waiting for its pixel shaders
            seq = sorted(MAP, key=lambda k: STAGE_OF[k] != 'vs')
            waits = {k: PAIRS.get(k, []) for k in MAP if STAGE_OF[k] == 'vs'}
            seen = []
            def before(k):
                if STAGE_OF[k] == 'vs':
                    for p in PAIRS.get(k, ()): read_inputs(p)
            ex = pool_for(len(seq)) or Threads(NJ)
            try: run_graph(seq, waits, ex, before, lambda done: seen.append(len(done)), ex.n * ex.t)   # (cap: every worker slot, as translate_live with many translator calls)
            finally:
                if isinstance(ex, Threads): ex.close()
            assert seen == list(range(1, len(seq) + 1)), seen
            print('built', flush=True); sys.exit(0)
        own = [k for k in MAP if k not in set(itertools.chain(*TWINS.values()))]
        for phase in ([k for k in own if STAGE_OF[k] != 'vs'], [k for k in own if STAGE_OF[k] == 'vs']):
            if phase and STAGE_OF[phase[0]] == 'vs':   # the pixel shaders' inputs from their result files, as the tool's parent takes them from the result heads
                for k in MAP:
                    if STAGE_OF[k] == 'ps': read_inputs(k)
            batches = [phase[i:i + BATCH] for i in range(0, len(phase), BATCH)]
            pool = pool_for(-(-len(MAP) // BATCH))
            if pool: pool.run(batches, True)
            else:
                print('threads', flush=True)
                for b in batches: run_batch(b)
    finally:
        close_pool()
    print('built', flush=True)
''')


@unittest.skipUnless(HAVE, 'no concurrent.interpreters (Python 3.14)')
class Workers(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix='vkworkers_'))
        (self.tmp / 'pkg').mkdir(); (self.tmp / 'res' / 'gate').mkdir(parents=True); (self.tmp / 'w').mkdir()
        (self.tmp / 'fixture_build.py').write_text(FIXTURE)

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def package(self, nps, nvs, extra=()):
        """ps.bin / vs.bin of 8-byte records; vertex shader i pairs with pixel shaders i and i + 1"""
        ps = bytes(range(256))[:8 * nps] if nps <= 32 else os.urandom(8 * nps)
        vs = bytes((i * 7 + 3) % 256 for i in range(8 * nvs))
        (self.tmp / 'pkg' / 'ps.bin').write_bytes(ps + b'\xee' * 8 * len(extra)); (self.tmp / 'pkg' / 'vs.bin').write_bytes(vs)
        m = {f'p{i:02d}': ['ps.bin', i] for i in range(nps)}
        m.update({k: ['ps.bin', nps + j] for j, k in enumerate(extra)})
        m.update({f'v{i:02d}': ['vs.bin', i] for i in range(nvs)})
        pairs = {f'v{i:02d}': [f'p{i:02d}', f'p{(i + 1) % nps:02d}'] for i in range(nvs)}
        return m, pairs, ps, vs

    def env(self, m, pairs, **kw):
        e = dict(os.environ, FIX_ROOT=str(REPO), FIX_PKG=str(self.tmp / 'pkg'), FIX_RES=str(self.tmp / 'res'), FIX_W=str(self.tmp / 'w'), FIX_MAP=json.dumps(m),
                 FIX_PAIRS=json.dumps(pairs), FIX_J='4', FIX_PROCS='3', FIX_XLATE_J='1', FIX_BATCH='2')
        e.update({k: str(v) for k, v in kw.items()})
        return e

    def run_fixture(self, env, timeout=120):
        return subprocess.run([sys.executable, str(self.tmp / 'fixture_build.py')], env=env, capture_output=True, text=True, timeout=timeout)

    def expected(self, ps, vs, nps, nvs):
        """What one thread writes: each record's bytes, and for a vertex shader the inputs of its pixel shaders"""
        rec = lambda d, i: d[8 * i:8 * i + 8]
        out = {f'p{i:02d}': rec(ps, i).hex() + ' ' for i in range(nps)}
        for i in range(nvs):
            ins = set(rec(ps, i)[:3]) | set(rec(ps, (i + 1) % nps)[:3])
            out[f'v{i:02d}'] = rec(vs, i).hex() + ' ' + json.dumps(sorted(ins))
        return out

    def results(self):
        return {p.name: p.read_text() for p in (self.tmp / 'res').iterdir() if p.is_file() and p.name not in ('gate_max', 'left')}

    def test_results_as_one_thread_writes_them(self):
        m, pairs, ps, vs = self.package(14, 9)
        r = self.run_fixture(self.env(m, pairs, FIX_XLATE_J=2))
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn('shader workers: 3 interpreters of 1 threads, 2 translator calls at once', r.stdout)
        self.assertEqual(self.results(), self.expected(ps, vs, 14, 9))
        self.assertEqual(sum(int(l.split()[1]) for l in r.stdout.splitlines() if l.startswith('progress')), 23)   # each batch counted once
        self.assertLessEqual(max(int(x) for x in (self.tmp / 'res' / 'gate_max').read_text().split()), 2)
        self.assertEqual(set((self.tmp / 'res' / 'left').read_text().split()), {'0'})   # one thread each: what held itself in a batch is gone before the next (the workers run without the collector)

    def test_twins_go_with_their_shader(self):
        m, pairs, ps, vs = self.package(14, 0)
        for procs in (3, 1):
            with self.subTest(procs=procs):
                for f in (self.tmp / 'res').iterdir():
                    if f.is_file(): f.unlink()
                r = self.run_fixture(self.env(m, pairs, FIX_PROCS=procs, FIX_TWINS=json.dumps({'p02': ['p05', 'p13'], 'p03': ['p04']})))
                self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
                self.assertEqual('shader workers' in r.stdout, procs > 1)
                got = self.results()
                self.assertEqual({k: got[k] for k in ('p05', 'p13', 'p04')}, {'p05': "('ps.bin', 5) p02", 'p13': "('ps.bin', 13) p02", 'p04': "('ps.bin', 4) p03"})
                self.assertEqual(len(got), 14)
                self.assertEqual(sum(int(l.split()[1]) for l in r.stdout.splitlines() if l.startswith('progress')), 14)   # the twins count too

    def test_gate_holds_across_interpreters(self):
        m, pairs, ps, vs = self.package(24, 0)
        r = self.run_fixture(self.env(m, pairs, FIX_PROCS=4, FIX_J=8, FIX_XLATE_J=1))
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn('4 interpreters of 2 threads', r.stdout)
        self.assertEqual(max(int(x) for x in (self.tmp / 'res' / 'gate_max').read_text().split()), 1)

    def test_worker_error_ends_the_build(self):
        m, pairs, ps, vs = self.package(10, 2, extra=('boom',))
        r = self.run_fixture(self.env(m, pairs))
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('RuntimeError: shader worker, the batch from', r.stderr)
        self.assertIn('the translator failed here', r.stderr)
        self.assertNotIn('built', r.stdout)

    def test_workers_that_cannot_start_leave_threads(self):
        m, pairs, ps, vs = self.package(6, 3)
        r = self.run_fixture(self.env(m, pairs, FIX_SETUP_FAIL=1))
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn('[RED] shader workers (DMSH_VK_PROCS=3) did not start', r.stdout)
        self.assertIn('this worker cannot start', r.stdout)
        self.assertIn('threads', r.stdout.splitlines())
        self.assertEqual(self.results(), self.expected(ps, vs, 6, 3))

    def test_one_proc_is_threads(self):
        m, pairs, ps, vs = self.package(6, 3)
        r = self.run_fixture(self.env(m, pairs, FIX_PROCS=1))
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertNotIn('shader workers', r.stdout)
        self.assertEqual(self.results(), self.expected(ps, vs, 6, 3))

    def test_stop_ends_after_the_shader_in_hand(self):
        m, pairs, ps, vs = self.package(60, 0)
        p = subprocess.Popen([sys.executable, str(self.tmp / 'fixture_build.py')], env=self.env(m, pairs, FIX_DELAY=0.2, FIX_BATCH=10), stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True)
        try:
            deadline = time.time() + 60
            while time.time() < deadline and not any(f.is_file() and f.name.startswith('p') for f in (self.tmp / 'res').iterdir()): time.sleep(0.02)
            p.send_signal(signal.SIGINT); t0 = time.time()
            out, err = p.communicate(timeout=30)
        finally:
            if p.poll() is None: p.kill()
        self.assertLess(time.time() - t0, 3, 'the workers did not stop after the shader in hand')
        self.assertNotEqual(p.returncode, 0)
        self.assertIn('KeyboardInterrupt', err)
        done = [k for k in self.results() if not k.endswith('.tmp')]
        self.assertLess(len(done), 60)
        exp = self.expected(ps, vs, 60, 0)
        for k in done: self.assertEqual(self.results()[k], exp[k])   # what was written is whole

    def test_graph_sends_a_vertex_shader_after_its_pixel_shaders(self):
        m, pairs, ps, vs = self.package(14, 9)
        for procs in (3, 1):   # the workers, and this process's threads
            with self.subTest(procs=procs):
                for f in (self.tmp / 'res').iterdir():
                    if f.is_file(): f.unlink()
                r = self.run_fixture(self.env(m, pairs, FIX_GRAPH=1, FIX_PROCS=procs, FIX_XLATE_J=2))
                self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
                self.assertEqual('shader workers' in r.stdout, procs > 1)
                self.assertEqual(self.results(), self.expected(ps, vs, 14, 9))
                self.assertEqual(sum(int(l.split()[1]) for l in r.stdout.splitlines() if l.startswith('progress')), 23)   # each shader counted once


class Twins(unittest.TestCase):
    """share_twins: which shaders one translation serves, by the job the translator would get (shader_job.py job_for)"""
    def setUp(self):
        self.w = tempfile.mkdtemp(prefix='vktwins_')
        code = {'a': b'one', 'b': b'one', 'c': b'two', 'd': b'one', 'v': b'vtx', 'x': b'vtx', 'y': b'vtx', 'm': b'one', 'g': b'one'}
        records = [bytes(0x38 + 0x30) + body + bytes.fromhex('34127698') + bytes(0x880) for body in code.values()]
        facts = {k: {} for k in code}
        facts['d'] = {'fout': {'0': 1}}
        self.wrote = []
        state = {'TWINS': {}, 'FACTS': facts, 'w': self.w, 'loc': {k: ('vs.bin' if k in 'vxy' else 'ps.bin', i) for i, k in enumerate(code)},
                   '_rec': lambda n, i: records[i], 'STAGE_OF': {k: 'vs' if k in 'vxy' else 'ps' for k in code}, 'DUAL_WANT': {'g'}, 'MESH_PRIM': {'m': {1}},
                   'MESH_SHARED': {}, 'PAIRS': {'v': ['a'], 'x': ['b'], 'y': ['c']}, 'PS_INPUTS': {'a': {0}, 'b': {0}, 'c': {0, 1}}, 'stage': lambda *a: None,
                   'pc_of': {k: 'pc' + k for k in code}, 'write_result': lambda *a, sync: self.wrote.append((a, sync)) or 'tmp' + a[0]}
        self.enterContext(patch.multiple(vk_batch, create=True, **state))

    def tearDown(self): shutil.rmtree(self.w)

    def test_only_the_same_job_is_shared(self):
        # d has other facts, m and g are looked up by their key later
        self.assertEqual(share_twins(['a', 'b', 'c', 'd', 'm', 'g']), ['a', 'c', 'd', 'm', 'g'])
        self.assertEqual(vk_batch.TWINS, {'a': ['b']})
        self.assertEqual(with_twins(['a', 'c']), 3)
        self.assertEqual(os.listdir(self.w), [])

    def test_a_vertex_shader_padded_otherwise_is_its_own(self):
        self.assertEqual(share_twins(['v', 'x', 'y']), ['v', 'y'])

    def test_a_twin_has_its_own_name(self):
        vk_batch.TWINS['a'] = ['b']; refl = {'key': 'a', 'source': 'ps.bin#0', 'pc_paired': 'pca', 'flags': 7}
        self.assertEqual(write_twins('a', (refl, ['mod'])), [('tmpb', 'b')])
        self.assertEqual(self.wrote, [(('b', 'ok', '', ({'key': 'b', 'source': 'ps.bin#1', 'pc_paired': 'pcb', 'flags': 7}, ['mod']), {0}), False)])
        self.assertEqual(refl['key'], 'a')


if __name__ == '__main__':
    unittest.main()
