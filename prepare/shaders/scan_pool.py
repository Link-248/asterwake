"""Worker processes, result spills and ordered batches."""
import concurrent.futures as cf, pickle, scan_files, split_config, split_progress, time, unmarked
from romfs import open, os
from scan_cache import ResultUnpickler, ScanCache, _remove
from shader_generic import _PROBE_WORKER
from shader_program import share_bytes
from split_config import _pool_init
from split_decoder import ForParent
from split_progress import ArchiveProgress


def scan_batch(jobs):   # scan_file over a batch of jobs, in a pool worker
    if split_config.PREPARE_SCAN is not None: return split_config.PREPARE_SCAN.batch(jobs)
    return [scan_files.scan_file(j) for j in jobs]

def scan_batch_spilled(jobs, *, defer=False):
    """scan_batch in a pool worker, its result pickled here: ('b', bytes) when small, ('f', path) of a temporary file holding it when larger than SPILL.
    The pool sends a worker's result back through a pipe in one write; on Windows a write of a very large result (one archive's shaders, hundreds of MB)
    fails with WinError 87 (ERROR_INVALID_PARAMETER) in multiprocessing's PipeConnection, and the split stopped (Pokemon Pokopia, issue #202).
    unspill reads it back in the parent and deletes the file"""
    if defer:
        token = _PROBE_WORKER.set(True)
        try:
            results = []
            for job in jobs:
                try: results.append(scan_files.scan_file(job))
                except ForParent: results.append(None)
        finally: _PROBE_WORKER.reset(token)
    else: results = scan_batch(jobs)
    data = pickle.dumps(results, protocol=pickle.HIGHEST_PROTOCOL)
    if len(data) <= split_config.SPILL: return 'b', data
    import tempfile
    fd, path = tempfile.mkstemp(prefix='dm_split_', suffix='.pkl')
    try:
        with os.fdopen(fd, 'wb') as f: f.write(data)
    except BaseException:
        _remove(path); raise
    return 'f', path

def unspill(v):   # scan_batch_spilled's value → scan_batch's result; a file is deleted once read. Read with ResultUnpickler: only the types a scan result holds
    kind, x = v
    if kind == 'f':
        try:
            with open(x, 'rb') as f: return ResultUnpickler(f).load()
        finally: _remove(x)
    return ResultUnpickler(__import__('io').BytesIO(x)).load()


class InProcess:
    """J=1: the pool's jobs run in this process, one after the other, no worker processes (the phone's packer runs in the app's process, which must not
    fork: android/ONDEVICE.md); submit computes at once, map lazily"""
    def __init__(self, initializer, initargs): initializer(*initargs)
    def __enter__(self): return self
    def __exit__(self, *exc): pass
    def submit(self, fn, *a):
        f = cf.Future()
        try: f.set_result(fn(*a))
        except BaseException as e: f.set_exception(e)
        return f
    def map(self, fn, it): return map(fn, it)

def pool(J, common, trees, zdicts):
    """The scan's workers: J processes sharing one lock for the large files read whole (LARGE_LOCK), or this process when J is 1 (InProcess)"""
    if J <= 1: return InProcess(_pool_init, (common, trees, zdicts))
    import multiprocessing
    if split_config.GENERIC: _pool_init(common, trees, zdicts)   # files handed back by the workers need the same readers here
    return cf.ProcessPoolExecutor(J, initializer=_pool_init, initargs=(common, trees, zdicts, multiprocessing.Lock(), split_config.GENERIC))

@unmarked.search()
def pooled(ex, jobs, total, start=0, chunk=1, cache=None, archive_sizes=None, after_archives=False):
    """scan_file over jobs in the pool, the results in job order, with a 'progress: <done>/<total>' line at most twice a second (the NSP script shows it as
    the stage's count). The count is of the jobs finished in any order: counted in order it would stall behind one slow archive range while the others finish.
    start is the index of the first job among all the split's jobs (the count's start and ScanCache's keys)"""
    cache = cache or ScanCache(None)
    batches = []
    for i in range(0, len(jobs), chunk):
        end = min(i + chunk, len(jobs))
        if split_config.PREPARE_SCAN and cache.have:   # a stop or unreadable file can leave holes inside one batch
            for j in range(i + 1, end):
                if (start + j in cache.have) != (start + i in cache.have):
                    batches.append((start + i, jobs[i:j]))
                    i = j
        batches.append((start + i, jobs[i:end]))
    kept = {first: share_bytes(r) for first, b in batches if (r := cache.cached(first, len(b))) is not None}
    done, shown = start + sum(len(r) for r in kept.values()), 0.0
    todo = [(first, b) for first, b in batches if first not in kept]
    archive = ArchiveProgress(jobs, archive_sizes, (j for first, b in batches if first in kept for j in b)) if archive_sizes else None
    if archive and not archive.total: archive = None
    displayed = None
    def show(count):
        nonlocal shown, displayed
        if after_archives: print(f'progress {count - start} {len(jobs)} archive-files', flush=True)
        else: print(f'progress: {count}/{total}', flush=True)
        shown, displayed = time.monotonic(), count
    def progress(completed=0, handoff=False):
        if handoff and cache.new: cache.flush()   # save the workers' last results before the first large file
        count = done + completed
        if (handoff and count != displayed) or count == start + len(jobs) or time.monotonic() - shown >= 0.5: show(count)
    if jobs and (after_archives or kept and not archive): show(done)
    try:
        if isinstance(ex, InProcess):
            def completed(n, result):
                cache.add(first + n - 1, share_bytes([result]))
                if after_archives and n < len(b): progress(n)
            for first, b in todo:
                split_progress.AT = None if archive or after_archives else (done, total)
                if archive and id(b[0]) in archive.sizes:   # the archive pass uses one job per batch
                    split_progress._archive_progress = archive
                    archive.begin(b[0])
                if split_config.PREPARE_SCAN and len(b) > 1:
                    kept[first] = split_config.PREPARE_SCAN.batch(b, completed)
                else:
                    kept[first] = r = share_bytes(scan_batch(b)); cache.add(first, r)
                done += len(b)
                if split_progress._archive_progress:
                    archive.advance(archive.end - archive.done)
                    split_progress._archive_progress = None
                if not archive: progress()
        elif hasattr(ex, 'scan'):
            for first, results in ex.scan(todo, progress):
                kept[first] = r = share_bytes(results); cache.add(first, r)
        else:
            here = []
            futures = {ex.submit(scan_batch_spilled, b, defer=split_config.GENERIC): (first, b) for first, b in todo}
            pending = set(futures)
            while pending:   # a timed wait, not as_completed: the count is shown every half second even while one slow range is all that is left
                finished, pending = cf.wait(pending, timeout=0.5, return_when=cf.FIRST_COMPLETED)
                for f in finished:   # each result into the cache as it comes
                    first, b = futures[f]
                    r = share_bytes(unspill(f.result()))
                    if None in r: here.append((first, b, r)); continue
                    kept[first] = r; cache.add(first, r); done += len(r)
                if not pending or time.monotonic() - shown >= 0.5: show(done)
            for first, b, r in sorted(here):   # one allowance, spent in input order even when the workers finished out of order
                kept[first] = r = share_bytes([x if x is not None else scan_files.scan_file(j) for j, x in zip(b, r)])
                cache.add(first, r); done += len(r)
                progress()
    finally:
        split_progress.AT = split_progress._archive_progress = None
        cache.flush()   # also on an interrupt (KeyboardInterrupt): what finished is kept
    return [r for first in sorted(kept) for r in kept[first]]
