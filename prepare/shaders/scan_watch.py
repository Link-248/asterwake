"""Says which file the search is reading when it stands still: a report of a preparation that stopped moving had only the count of files."""
import contextlib
import os   # not romfs: a mounted file belongs to the thread that reads it
import threading

EVERY = 60   # seconds between two looks
NAMED = 3


def size(path):
    try: return os.path.getsize(path)
    except (OSError, ValueError): return -1


def text(jobs):
    """The files of one batch, the largest first: the search does not say which of them a worker has reached.
    The size stands before the name: a report removes the rest of a line after a folder that could be the player's (/data/)"""
    sizes = sorted(((size(job[0]), str(job[1])) for job in jobs), key=lambda s: -s[0])
    named = ', '.join((f'{n >> 20} MiB ' if n >= 0 else '') + ' '.join(name.split()) for n, name in sizes[:NAMED])
    return (f'one of {len(jobs)} files: ' if len(jobs) > 1 else '') + named + (', ...' if len(jobs) > NAMED else '')


def look(reading, seen):
    """What is being read now, with the number of looks that found it. Prints what was there one, two, four, ... looks ago"""
    now = {id(jobs): (jobs, seen.get(id(jobs), (jobs, -1))[1] + 1) for jobs in reading}
    for jobs, n in now.values():
        if n and not n & (n - 1): print(f'split: reading for over {n * EVERY // 60} min: {text(jobs)}\n', end='', flush=True)
    return now


@contextlib.contextmanager
def watching(reading):
    """reading() → the lists of jobs in hand, each list the same object while it is"""
    done = threading.Event()
    def run():
        seen = {}
        while not done.wait(EVERY): seen = look(reading(), seen)
    thread = threading.Thread(target=run, daemon=True)
    thread.start()
    try: yield
    finally:
        done.set()
        thread.join()
