"""Worker interpreter queues, shared translator gate and thread fallback."""
import concurrent.futures as cf, gc, itertools, json, os, sys, threading, time
from vk_batch import bind_batch, run_batch, with_twins
from vk_package import packs
from vk_state import progress


def bind_workers(script, work, procs):
    global NJ, PAIRS, PS_INPUTS, STAGE_OF, TWINS, XLATE_J, _split_scope, loc, pc_of
    from vk_state import NJ, PAIRS, PS_INPUTS, STAGE_OF, TWINS, XLATE_J, _split_scope, loc, pc_of
    global SCRIPT, w, PROCS
    SCRIPT, w, PROCS = script, work, procs


# ---- worker interpreters (DMSH_VK_PROCS): the phone's app may not start programs or fork, and the Python half holds the GIL, so
# the build's other cores come from sub-interpreters of this process (concurrent.interpreters, PEP 734), each with its own GIL. Each worker runs vk_android_build.py as the parent
# does, up to here (the same profile, tables and answers; no translator check, the parent made it), then serves batches: the parent's Pool sends each batch with every
# shader's package record (the worker reads it from its own descriptor), its paired PC and, for vertex shaders, the inputs of their pixel shaders
# (PS_INPUTS, which the parent takes from the result files as before); a worker writes the result files as a thread here does, so the library is the same.
# Messages are JSON strings: jobs [n, batch, {key: [file, record, offset, length, pc]}, {pixel shader: inputs} or None, {key: its twins}]; results ['ready' | 'ok' | 'stopped' | 'err' | 'fail', n, text]
class Stop(Exception):
    """The parent asked the workers to stop (Pool.close): raised in a worker that waits for the translator gate"""


def worker_message(kind, n, text=''): return json.dumps([kind, n, text])


def stopped(): return False   # (a worker's says whether the parent wants it to stop: serve)


def run_worker(WORKER):
    from vk_state import PS_INPUTS, STAGE_OF, TWINS, dm_dir, loc, pc_of
    from concurrent.interpreters import QueueEmpty
    _STOP = [False]

    def stopped():
        """The parent put something on the stop queue (Pool.close): the batch in hand ends after the shader in hand, no other batch starts"""
        if not _STOP[0] and not WORKER['stop'].empty(): _STOP[0] = True
        return _STOP[0]

    class QueueGate:
        """XLATE_GATE across the build's interpreters: a queue holding XLATE_J tokens (Pool), one taken for each translator call and put back. Polled, so a worker
        waiting for the translator stops when asked (the queue's own get waits whole seconds only: it takes int(timeout))"""
        def __init__(self, q): self.q = q
        def __enter__(self):
            while True:
                try: self.q.get_nowait(); return
                except QueueEmpty:
                    if stopped(): raise Stop()
                    time.sleep(0.01)
        def __exit__(self, *a): self.q.put(1)
    XLATE_GATE = QueueGate(WORKER['gate'])

    def serve():
        """A worker's loop: WORKER['threads'] threads take batches from the jobs queue and run them (run_batch, no progress: the parent counts) until the parent stops them"""
        w = WORKER['w']; jobs, results = WORKER['jobs'], WORKER['results']
        fds, at, flock = {}, {}, threading.Lock()
        def rec(name, k):   # the package record the parent named (its offsets): this interpreter's own descriptor, no record_index of a package of several GB per worker
            off, n = at[(name, k)]
            with flock:
                if name not in fds: fds[name] = os.open(os.path.join(dm_dir, name), os.O_RDONLY)
            return os.pread(fds[name], n, off)
        bind_batch(w, rec, stopped, XLATE_GATE)
        def loop():
            while not stopped():
                try: item = jobs.get(timeout=1)
                except QueueEmpty: continue
                n, batch, where, ps_in, twins = json.loads(item)
                try:
                    for key, (name, k, off, ln, pc) in where.items():
                        loc[key] = (name, k); at[(name, k)] = (off, ln)
                        pc_of[key] = pc; STAGE_OF[key] = name[:2]
                    if ps_in: PS_INPUTS.update((p, set(v)) for p, v in ps_in.items())
                    TWINS.update(twins)
                    run_batch(batch, count=False)
                    if WORKER['threads'] == 1:   # the phone: no sibling thread needs this batch's tables during collection
                        loc.clear(); at.clear(); pc_of.clear(); STAGE_OF.clear(); PS_INPUTS.clear(); TWINS.clear()
                    gc.collect()   # WORKER_RUN switched the collector off: a cycle in one shader's objects must not outlive its batch (8.8 GB with Mario Kart World's vertex shaders)
                    results.put(worker_message('stopped' if stopped() else 'ok', n))
                except Stop: results.put(worker_message('stopped', n))
                except BaseException as e:   # the parent raises it (as a thread's exception ended the build before)
                    import traceback
                    results.put(worker_message('err', n, f'{type(e).__name__}: {e}\n' + ''.join(traceback.format_exception(e))[-1500:]))
        ts = [threading.Thread(target=loop) for _ in range(max(1, WORKER['threads']))]
        gc.freeze()   # the tools' own objects: a collection looks only at what the batches left
        results.put(worker_message('ready', WORKER['id']))
        for t in ts: t.start()
        for t in ts: t.join()
        for fd in fds.values(): os.close(fd)

    serve()
    raise SystemExit(0)


WORKER_SETUP = '''if 1:
    import json, os, sys
    sys.argv, sys.path[:] = json.loads(argv), json.loads(path)
    _env = json.loads(env)   # the parent's os.environ (the phone's runner sets it in Python; a new interpreter's os reads the C environment)
    for _k in set(os.environ) - set(_env): del os.environ[_k]
    for _k, _v in _env.items():
        if os.environ.get(_k) != _v: os.environ[_k] = _v
    sys.stdout = sys.stderr = open(os.devnull, 'w')   # the parent prints the build's lines once
'''
WORKER_RUN = '''if 1:
    import gc, json, runpy, traceback
    gc.disable()   # a shader's words are lists by the ten thousand: collected once a batch (serve), not by their number
    try:
        runpy.run_path(script, run_name='__main__', init_globals={'VK_BUILD_WORKER': dict(json.loads(cfg), gate=gate, jobs=jobs, results=results, stop=stop)})
        results.put(json.dumps(['fail', -1, 'the worker ended without serving']))
    except SystemExit as e:
        if e.code not in (0, None): results.put(json.dumps(['fail', -1, f'exit: {e.code}']))
    except BaseException as e:
        results.put(json.dumps(['fail', -1, ''.join(traceback.format_exception(e))[-1500:]]))
'''


class WorkerSetupFailed(Exception):
    """A worker interpreter could not be made or did not reach its loop (a Python without sub-interpreters, a module that refuses them): the build goes on with threads"""


class Pool:
    """n worker interpreters (serve) of t threads each, made one at a time; run() sends batches and waits for them, close() stops the workers after the shaders in hand
    (a Pause: KeyboardInterrupt in this thread) and closes the interpreters. A worker's error ends the build as a thread's did"""
    def __init__(self, n, t):
        self.n, self.t, self.interps, self.threads, self.closed, self.stop = n, t, [], [], False, None
        self.sent, self.out, self.early = 0, {}, []   # batches sent so far (their numbers), those not done yet, those done that a wait for others took (wait)
        try:
            from concurrent import interpreters as ci
            self.gate, self.jobs, self.results, self.stop = (ci.create_queue() for _ in range(4))
            for _ in range(XLATE_J): self.gate.put(1)
            env, argv, path = json.dumps(dict(os.environ)), json.dumps(sys.argv), json.dumps(sys.path)
            for i in range(n):
                it = ci.create(); self.interps.append(it)
                it.prepare_main(argv=argv, path=path, env=env, script=os.path.abspath(SCRIPT), cfg=json.dumps({'id': i, 'w': w, 'threads': t, 'split_scope': _split_scope}),
                                gate=self.gate, jobs=self.jobs, results=self.results, stop=self.stop)
                it.exec(WORKER_SETUP)   # one at a time: the environment is the process's
            for it in self.interps:
                th = threading.Thread(target=self.serve, args=(it,)); th.start(); self.threads.append(th)
            ready = 0
            while ready < n:
                kind, _, text = self.next()
                if kind == 'fail': raise WorkerSetupFailed(text.strip().splitlines()[-1] if text.strip() else 'no reason')
                ready += kind == 'ready'
        except Exception as e:
            self.close()
            raise WorkerSetupFailed(f'{type(e).__name__}: {e}') from e
        except BaseException:   # a stop while the workers start
            self.close(); raise

    def serve(self, it):
        try: it.exec(WORKER_RUN)
        except Exception as e: self.results.put(worker_message('fail', -1, f'{type(e).__name__}: {e}'))

    def next(self):
        """The next message from the workers, polled (a KeyboardInterrupt reaches this thread between polls)"""
        from concurrent.interpreters import QueueEmpty
        while True:
            try: return json.loads(self.results.get_nowait())
            except QueueEmpty: pass
            if not any(th.is_alive() for th in self.threads):
                try: return json.loads(self.results.get_nowait())
                except QueueEmpty: raise RuntimeError('every shader worker ended') from None
            time.sleep(0.01)

    def submit(self, b):
        """Send batch b to the workers (a vertex shaders' batch with the inputs of their pixel shaders) → its number"""
        where, twins = {}, {k: TWINS[k] for k in b if k in TWINS}
        for k in itertools.chain(b, *twins.values()):
            name, i = loc[k]; offs = packs[name][1]
            where[k] = [name, i, offs[i], offs[i + 1] - offs[i], pc_of[k]]
        ps_in = {p: sorted(PS_INPUTS[p]) for k in where for p in PAIRS.get(k, ()) if p in PS_INPUTS} if STAGE_OF[b[0]] == 'vs' else None   # (its twins' too: a failure leaves them on their own)
        n = self.sent; self.sent += 1; self.out[n] = b
        self.jobs.put(json.dumps([n, b, where, ps_in, twins]))
        return n

    def wait(self, mine=None):
        """The next batch done, of the numbers in mine (None: any). One of another caller's done meanwhile is kept for its own wait: a cut result translated again
        (read_results → translate_keys → run) while run_graph's batches are out"""
        for j, (n, b) in enumerate(self.early):
            if mine is None or n in mine: del self.early[j]; return b
        while True:
            kind, n, text = self.next()
            if kind == 'err': raise RuntimeError(f'shader worker, the batch from {self.out[n][0]}: {text}')
            if kind == 'fail': raise RuntimeError(f'shader worker ended: {text}')
            if kind != 'ok': raise RuntimeError(f'shader worker: {kind} for the batch from {self.out[n][0]}')   # ('stopped': only after close)
            b = self.out.pop(n)
            if mine is None or n in mine: return b
            self.early.append((n, b))

    def run(self, batches, count):
        """Each batch translated by a worker; at most two batches a worker thread are queued, so a stop leaves the others unsent"""
        mine, sent = set(), 0
        while sent < min(len(batches), 2 * self.n * self.t): mine.add(self.submit(batches[sent])); sent += 1
        for _ in batches:
            b = self.wait(mine)
            if count: progress('translate', with_twins(b))
            if sent < len(batches): mine.add(self.submit(batches[sent])); sent += 1

    def close(self):
        """Stop the workers (each ends after the shader in hand; a rerun translates what has no result) and close their interpreters"""
        if self.closed: return
        self.closed = True
        if self.stop is not None: self.stop.put(1)
        for th in self.threads:
            while th.is_alive(): th.join(0.1)
        for it in self.interps:
            try: it.close()
            except Exception as e: print(f'[RED] shader worker interpreter not closed: {type(e).__name__}: {e}', flush=True)


POOL = []   # the worker pool, made at the first translation with batches for it (translate_keys), closed with the package (the build's finally)


def pool_for(nbatches):
    """The worker pool (made once), or None for this process's threads: DMSH_VK_PROCS 1, a single batch and no pool yet, or workers that could not start"""
    if not POOL and (PROCS < 2 or nbatches < 2): return None
    if not POOL:
        try:
            t0 = time.monotonic()
            POOL.append(Pool(min(PROCS, nbatches), max(1, NJ // PROCS)))
            print(f'shader workers: {POOL[0].n} interpreters of {POOL[0].t} threads, {XLATE_J} translator calls at once, ready in {time.monotonic() - t0:.1f} s', flush=True)
        except WorkerSetupFailed as e:
            print(f'[RED] shader workers (DMSH_VK_PROCS={PROCS}) did not start ({e}): threads of this process only', flush=True); POOL.append(None)
    return POOL[0]


def close_pool():
    if POOL and POOL[0]: POOL[0].close()
    POOL.clear()


class Threads:
    """This process's threads behind the Pool's submit / wait (no worker interpreters: DMSH_VK_PROCS 1). The wait is polled, as the Pool's: a KeyboardInterrupt (Pause)
    reaches this thread between polls"""
    def __init__(self, n): self.n, self.t, self.ex, self.fs = 1, n, cf.ThreadPoolExecutor(n), {}

    def submit(self, b): self.fs[self.ex.submit(run_batch, b, False)] = b

    def wait(self):
        while True:
            done = cf.wait(self.fs, timeout=0.1, return_when=cf.FIRST_COMPLETED).done
            if done: f = next(iter(done)); b = self.fs.pop(f); f.result(); return b

    def close(self): self.ex.shutdown(cancel_futures=True)   # (the batches in hand end; run_graph holds the unsent ones)
