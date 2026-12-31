"""Order translation by stage, or publish live groups in dependency order."""
import collections, concurrent.futures as cf, heapq, os, sys, threading, time
import shader_library
from shader_library import VK
from spv_module import Module, SC_INPUT
from vk_batch import run_batch, share_twins
from vk_package import open_packs
from vk_results import ResultCut, read_result, result_head, result_path, stored_bytes
from vk_state import progress, stage, zstd
from vk_workers import Threads, pool_for
from vk_writer import write_library


def bind_schedule(start, procs, order):
    global BATCH, NJ, PAIRS, PS_INPUTS, STAGE_OF, XLATE_J, loc
    from vk_state import BATCH, NJ, PAIRS, PS_INPUTS, STAGE_OF, XLATE_J, loc
    global START, PROCS, VK_BUILD_ORDER
    START, PROCS, VK_BUILD_ORDER = start, procs, order


def phase_batches(phase, batch, procs):
    """At most batch shaders a translator call; share a small phase between the available workers too"""
    if not phase: return []
    size = min(batch, (len(phase) + procs - 1) // procs)
    return [phase[i:i + size] for i in range(0, len(phase), size)]


def live_groups(order, stages, pairs, limit, cap=0):
    """Groups of new keys in request order. The first stage of a program brings its vertex shader and every pixel shader it still needs; a shared pixel is built once.
    With cap, the limit doubles after each group up to cap: the first group comes as soon as with small groups, the rest with fewer publishes (each rewrites the whole library)"""
    rank = {k: i for i, k in enumerate(order)}
    remaining = set(order)
    vertex = {}
    for v in order:
        if stages[v] == 'vs':
            for p in pairs.get(v, ()):
                if p in remaining and stages[p] == 'ps': vertex.setdefault(p, v)
    group = []
    for k in order:
        if k not in remaining: continue
        v = vertex.get(k, k)
        pixels = [p for p in pairs.get(v, ()) if p in remaining and stages[p] == 'ps'] if stages[v] == 'vs' else []
        program = sorted([v, *pixels], key=rank.__getitem__)
        remaining.difference_update(program)
        if group and len(group) + len(program) > limit:
            yield group
            group = []
            limit = max(limit, min(cap, 2 * limit))
        if len(program) > limit:   # one vertex with more partners than fit: build the excess pixels first, so its padding still sees every input
            program.remove(v)
            excess = len(program) + 1 - limit
            for i in range(0, excess, limit): yield program[i:min(i + limit, excess)]
            program = program[excess:] + [v]
        group.extend(program)
    if group: yield group


def pixel_inputs(vs_keys):
    """The inputs of the pixel shaders these vertex shaders pair with, from their results (this run's and earlier runs') into PS_INPUTS"""
    for k in set().union(*[PAIRS.get(v, ()) for v in vs_keys]):
        if k in STAGE_OF and STAGE_OF[k] != 'vs' and k not in PS_INPUTS:
            h = result_head(result_path(k))
            if h and h['ps_inputs'] is not None: PS_INPUTS[k] = set(h['ps_inputs'])
            elif h and h.get('reused'):   # kept from an older library: the inputs its base module reads, as finish() takes them
                try: _r = read_result(k)[3]
                except ResultCut:   # cut since the check: translated here, which gives its inputs (finish)
                    print(f'[RED] {result_path(k)} is cut short: translated again', flush=True)
                    os.unlink(result_path(k))
                    if open_packs([k]): run_batch([k], False)
                    continue
                _b = next(m for m in _r[1] if m[0] == VK['MOD_BASE'])
                PS_INPUTS[k] = set(Module(shader_library.spirv(stored_bytes(_b[2]), _b[3], zstd)).io(SC_INPUT))


def translate_keys(ks, count=True):
    """Translate the shaders ks (pixel shaders first, then the vertex shaders their inputs pad) and write their result files"""
    for _phase in ([k for k in ks if STAGE_OF[k] != 'vs'], [k for k in ks if STAGE_OF[k] == 'vs']):
        if _phase and STAGE_OF[_phase[0]] == 'vs':
            stage('reading what the pixel shaders take from the vertex shaders')
            pixel_inputs(_phase)
        batches = phase_batches(share_twins(_phase), BATCH, PROCS)
        if not batches: continue
        pool = pool_for(len(batches))
        if pool: pool.run(batches, count); continue
        with cf.ThreadPoolExecutor(NJ) as ex:
            # A smaller batch on the phone must not queue more futures for the same library.
            queue = dict(buffersize=32 * NJ) if BATCH < 64 and sys.version_info >= (3, 14) else {}
            for _ in ex.map(lambda b: run_batch(b, count), batches, **queue): pass


def read_results(ks, in_memory=False):
    """The results by key. A result cut after the check at the start (#82) is translated again."""
    rs = {}
    for attempt in range(2):
        cut, missing = [], []
        stage(f'reading the translated shaders: 0 of {len(ks):,}')
        for n, k in enumerate(ks, 1):
            try: rs[k] = read_result(k, in_memory)
            except FileNotFoundError: missing.append(k)
            except ResultCut: cut.append(k)
            stage(f'reading the translated shaders: {n:,} of {len(ks):,}', 0.5)
        if missing: sys.exit(f'[RED] {len(missing)} shaders have no result (the translator wrote neither a module nor a reason for them, from {missing[0]}): run again')
        if not cut: return rs
        if attempt: sys.exit(f'[RED] {len(cut)} result files are still cut short after translating them again (from {result_path(cut[0])}): the storage does not keep whole files')
        print(f'[RED] {len(cut)} result files are cut short (from {cut[0]}): translated again', flush=True)
        for k in cut: os.unlink(result_path(k))
        repair = open_packs(cut)
        translate_keys(repair, False)
        if in_memory: ks = repair


def live_published(results, done, total):
    n = sum(r[1] == 'ok' for r in results)
    print(f"live: library with {n} shaders ({done} of this run's {total}) at {time.monotonic() - START:.1f} s", flush=True)


def run_graph(seq, waits, ex, before, after, cap):
    """Each key of seq translated as a batch of its own on ex (the Pool, or Threads), at most cap at once: of the keys whose waits (keys of seq that must be done first) are
    done, the earliest in seq. before(key) runs as it is sent, after(done: the keys done) after each batch; both in this thread. No phase waits for its slowest shader: a
    vertex shader goes as soon as its own pixel shaders are done, the next program's pixel shaders meanwhile (translate_live). cap holds the rest here, in order: sent
    ahead to the workers, the next groups' pixel shaders took the translator before a vertex shader of the first group ready after them (the Thor, aw155: the first
    library 4 s later than with groups)"""
    rank = {k: i for i, k in enumerate(seq)}
    left = {k: set(waits.get(k, ())) for k in seq}
    users = collections.defaultdict(list)
    for k, ws in left.items():
        for p in ws: users[p].append(k)
    ready = [rank[k] for k in seq if not left[k]]; heapq.heapify(ready)
    done, busy = set(), 0
    while len(done) < len(seq):
        while ready and busy < cap:
            k = seq[heapq.heappop(ready)]; before(k); ex.submit([k]); busy += 1
        if not busy: raise RuntimeError(f'run_graph: {len(seq) - len(done)} shaders wait for shaders never translated, from {next(k for k in seq if k not in done)}')
        b = ex.wait(); busy -= 1
        progress('translate', len(b))
        for k in b:
            done.add(k)
            for u in users.pop(k, ()):
                left[u].discard(k)
                if not left[u]: heapq.heappush(ready, rank[u])
        after(done)


def translate_live(ks, available):
    """Translate as a graph (run_graph): a vertex shader waits only for its own pixel shaders in this run, whose inputs pad it, so no core waits for a phase's slowest shader
    (the Thor, 2026-11-28: groups of pixels then vertices used 1.5 of the 3 small cores a game leaves). Publish completed groups from the stored modules in memory, in order,
    each publish on a thread of its own while the translation goes on: on the Thor a publish took as long as the final write (1.3-1.4 s for a 12 MB layer, 2026-11-27).
    One publish at a time (the library has one temporary file), joined before the next and however the loop ends. The last group goes through the ordinary final write
    and check. A pixel shader's inputs depend on nothing else of the run, a vertex shader's padding on its pixel shaders' inputs only: the results are those of groups"""
    pending = set(ks)
    order = [k for k in (VK_BUILD_ORDER or loc) if k in pending]   # pick()'s order from shader_layer.run_build, or the map's order for a standalone build
    fixed = os.environ.get('DMSH_VK_LIVE_GROUP')
    limit = max(2, int(fixed or 2 * PROCS))
    cap = 0 if fixed else 4 * limit   # (2 workers: groups of 4, 8, 16, 16, ...; on the Thor each publish took ~1.3 s of a small core, 6 a 24-shader run at a fixed 4)
    groups = list(live_groups(order, STAGE_OF, PAIRS, limit, cap))
    seq = [k for g in groups for k in g]
    first = set((os.environ.get('DMSH_VK_LIVE_FIRST') or '').split())   # shaders of the library in use this run translates again: nothing is published without them
    hold = max((i for i, g in enumerate(groups) if not first.isdisjoint(g)), default=-1)
    waits = {v: [p for p in PAIRS.get(v, ()) if p in pending and STAGE_OF.get(p) == 'ps'] for v in seq if STAGE_OF[v] == 'vs'}
    st = {'next': 0, 'done': 0, 'pub': None}
    def publish(rs, n):
        try: write_library(rs); live_published(rs, n, len(ks))
        except Exception as e: print(f'[RED] live: library not published ({type(e).__name__}: {e}); the run\'s end writes it', flush=True)
    def before(k):
        if STAGE_OF[k] == 'vs': pixel_inputs([k])   # (the Pool sends them with the batch; this process's threads have this run's in PS_INPUTS already)
    def after(done):
        new = []
        while st['next'] < len(groups) and done.issuperset(groups[st['next']]): new += groups[st['next']]; st['next'] += 1
        if not new: return
        available.update(read_results(new, in_memory=True))
        st['done'] += len(new)
        if st['done'] < len(seq) and st['next'] > hold:
            if st['pub']: st['pub'].join()
            st['pub'] = threading.Thread(target=publish, args=(list(available.values()), st['done']), name='live-publish')
            st['pub'].start()
    ex = pool_for(len(seq)) or Threads(NJ)
    try: run_graph(seq, waits, ex, before, after, min(XLATE_J + 1, ex.n * ex.t))   # (one more than the translator calls at once: a shader's own steps after its call overlap the next's call)
    finally:
        if st['pub']: st['pub'].join()
        if isinstance(ex, Threads): ex.close()
