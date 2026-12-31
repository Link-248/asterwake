"""Search mapped data in bounded windows."""
import contextlib, re, split_config
from romfs import open, os, uncache


SCAN_WINDOW = split_config.WORKER_FILE   # bytes of a mapped file a search leaves in the process at a time (search_windows)

def search_windows(d, start=0, end=None):
    """The parts [a, b) a search of d goes through: d at once, or a mapped file of LARGE_FILE bytes or more in windows, each given back to the system when the search has passed it.
    Every page a search touches counts as the process's until then: Red Dead Redemption's 6 GB archive did so whole, and Android ended the preparation for lack of memory"""
    n, m, delta = len(d), getattr(d, 'mapping', d), getattr(d, 'delta', 0)   # romfs.py's map of a file inside a .nup starts delta bytes into its mapping
    if end is None: end = n
    if n < split_config.LARGE_FILE or not hasattr(m, 'madvise'): yield start, end; return
    import mmap
    for a in range(start, end, SCAN_WINDOW):
        b = min(a + SCAN_WINDOW, end)
        yield a, b
        page = (delta + a) // mmap.PAGESIZE * mmap.PAGESIZE
        with contextlib.suppress(OSError):   # only hints: the search goes on without them
            m.madvise(mmap.MADV_DONTNEED, page, delta + b - page)
            uncache(d, a, b)

def is_large_map(d): return len(d) >= split_config.LARGE_FILE and hasattr(getattr(d, 'mapping', d), 'madvise')

MOST_PLACES = 1 << 20   # of one marker: more are searched for as if nothing were known

def locate(d, markers):
    """Where each marker lies in a large mapped file, all found in one pass and kept with it for finditer and holds. A file of a GB and more holds every marker of four bytes by chance,
    and each reader's own search then read the whole file from storage again, ten times in all"""
    if not is_large_map(d) or hasattr(d, 'places'): return
    found = {m: [] for m in markers}
    for a, b in search_windows(d):
        for m, at in found.items():
            pos = max(a, at[-1] + len(m)) if at else a
            while len(at) <= MOST_PLACES and (pos := d.find(m, pos, min(b + len(m) - 1, len(d)))) >= 0:
                at.append(pos); pos += len(m)
    with contextlib.suppress(AttributeError):   # a plain mmap takes no attributes
        d.places = {key: at for m, at in found.items() if len(at) <= MOST_PLACES for key in (m, re.escape(m))}

def finditer(rx, d, start=0):
    """re.finditer(rx, d) by search_windows. Patterns can read at most 64 bytes beyond their start."""
    if not isinstance(rx, re.Pattern): rx = re.compile(rx)
    if (at := getattr(d, 'places', {}).get(rx.pattern)) is not None and not rx.flags:
        yield from (rx.match(d, i) for i in at if i >= start)
        return
    if len(d) < split_config.LARGE_FILE:
        yield from rx.finditer(d, start)
        return
    end = start
    for a, b in search_windows(d):
        for m in rx.finditer(d, max(a, end), min(b + 64, len(d))):
            if m.start() >= b: break
            end = m.end(); yield m

def find_magic(d, magic, start, end):
    """d.find(magic, start, end) within a file range. A chance GLSLC marker can name several GiB."""
    if end - start <= SCAN_WINDOW: return d.find(magic, start, end)
    for a, b in search_windows(d, start, end):
        pos = d.find(magic, a, min(b + len(magic) - 1, end))
        if pos >= 0: return pos
    return -1

def holds(d, magic):
    """magic in d by search_windows"""
    if not is_large_map(d): return magic in d
    if (at := getattr(d, 'places', {}).get(magic)) is not None: return bool(at)
    return find_magic(d, magic, 0, len(d)) >= 0

def map_file(path, *, split_limit=0):
    """A file's bytes as a mapping: its pages are the system's to take back, where a copy of a 4 GB movie file in the process had Android stop the preparation.
    Not closed here: a reader that stops leaves searches of it in its traceback, and closing it under them raises BufferError in place of the reader's reason.
    It goes with its last user"""
    from romfs import mapped_bytes
    with open(path, 'rb') as f: return mapped_bytes(f, split_limit=split_limit)

def whole(path):
    """A file's bytes for a reader that takes only its parts: mapped from LARGE_FILE bytes on (map_file), else read"""
    if os.path.getsize(path) >= split_config.LARGE_FILE:
        try: return map_file(path)
        except OSError: pass   # a split file has no single fd to map
    with open(path, 'rb') as f: return f.read()
