"""Run read-only scan jobs in order and reap the workers on cancellation."""
import multiprocessing
import os
import signal
import sys


def handle_termination():
    # The NSP script terminates a failed or cancelled rewrite with SIGTERM. Exit through the pool's context manager so it reaps the workers too.
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))


def worker_count():
    try: workers = int(os.environ.get('DM_REWRITE_J') or os.cpu_count() or 1)
    except ValueError: sys.exit('[RED] DM_REWRITE_J must be a positive integer')
    if workers < 1: sys.exit('[RED] DM_REWRITE_J must be a positive integer')
    return workers


def start_worker(fn):
    # Only set in the child. A fork shares the scan's image copy-on-write.
    global _scan
    signal.signal(signal.SIGTERM, signal.SIG_DFL)
    if hasattr(signal, 'pthread_sigmask'):
        signal.pthread_sigmask(signal.SIG_UNBLOCK, {signal.SIGTERM})
    _scan = fn


def run_job(args):
    return _scan(*args)


def collect(results, count, phase, progress):
    out = []
    for i, result in enumerate(results):
        out.append(result)
        if phase: progress(phase, i + 1, count)
    return out


def in_parallel(fn, jobs, phase=None, *, workers, progress=None, method=None):
    """Returns [fn(*job) for job in jobs], computed in worker processes (in this process, with progress lines for phase, with one worker or embedded, and with progress in job order on spawn).
    Pass the scan to each worker once at startup, never once per job.
    Pool.terminate takes the job queue's lock for good, sends each worker one SIGTERM and joins it with no timeout, so that SIGTERM must end a worker wherever it lands. Python's handler
    only sets a flag, which Python clears in a new child, so a worker just forked could lose the signal, wait for that lock forever and hang the rewrite (jobs too small for every worker to
    start first). So SIGTERM stays blocked across the fork, which keeps it pending in the kernel, until a worker has the default action back and that action can end it.
    In this process it acts only while waiting for the results: the handler's sys.exit raised during the pool's teardown could stop a terminate halfway and leave workers behind, or be discarded
    in a destructor."""
    if workers < 2 or len(jobs) < 2 or os.environ.get('DM_REWRITE_EMBEDDED') == '1':
        return collect((fn(*job) for job in jobs), len(jobs), phase, progress)
    if method is None:
        method = 'fork' if 'fork' in multiprocessing.get_all_start_methods() else 'spawn'
    ctx = multiprocessing.get_context(method)
    if method != 'fork':
        with ctx.Pool(min(workers, len(jobs)), initializer=start_worker, initargs=(fn,)) as pool:
            # Before the scans were importable, systems without fork ran these jobs
            # serially. Report the same completed jobs to the parent in the same order.
            return collect(pool.imap(run_job, jobs), len(jobs), phase, progress)
    mask = signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGTERM})   # the pool's threads inherit it: a worker that replaces a lost one starts the same way
    try:
        with ctx.Pool(min(workers, len(jobs)), initializer=start_worker, initargs=(fn,)) as pool:
            signal.pthread_sigmask(signal.SIG_SETMASK, mask)   # a SIGTERM that came meanwhile acts here, inside the with, which reaps the workers
            try: results = pool.map(run_job, jobs)
            finally: signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGTERM})
            pool.close(); pool.join()   # finished: the workers leave by the pool's own sentinels, so a finished rewrite sends no SIGTERM
            return results
    finally:
        pool = None   # its destructors run here, still blocked
        signal.pthread_sigmask(signal.SIG_SETMASK, mask)
