"""Last resort for the shader split. A length can name an LZ4 block. The first words of a file can name raw deflate.
Only a complete decode is offered to the program finder. A split spends one allowance in file order. A worker may try a file ahead on
an allowance of its own; the parent takes that result only if the split's allowance would have given the same one (Search.take)."""
import contextlib
import contextvars
from decomp import FileLimit, Limit, STEP, _CONTINUATION, lz4_append
import struct
import zlib


# Extra work on top of the normal readers. A chain and all live ancestors together fit in FILE_BYTES.
# FILE_TRIES counts individual decoder calls (each LZ4 block and each piece of a deflate stream).
STREAM_BYTES = 24 << 20
FILE_BYTES, FILE_TRIES = 32 << 20, 1024
SEARCH_BYTES, SEARCH_TRIES = 512 << 20, 1 << 20
SEARCH_FILES = 65536                # paths with live counters, including archive ranges and retries
FILE_INPUT, SEARCH_INPUT = 64 << 20, 1 << 30
WINDOW_LOG = 23                     # zstd inside a trial, at most 8 MiB of history
BLOCK_BYTES = 4 << 20                 # stored LZ4 length
BACK = 64 << 10                     # from the first literal marker back to the length
FILE_LOOK = 2 << 20                 # bytes searched for lengths, across all markers
FILE_MARKS, FILE_LENGTHS = 512, 16384
FILE_SEQUENCES = 1 << 20            # LZ4 tokens, including those in broken blocks
FILE_PROGRAMS, FILE_RECORD_BYTES = 8192, 16 << 20
SEARCH_PROGRAMS, SEARCH_RECORD_BYTES = 65536, 128 << 20
# Live payload, excluding the original input, allocator slack, codec internals and Python object headers.
# One bytearray per stream. A repeating LZ4 match can briefly hold its pattern, repetitions and a slice.
MAX_WORK_BYTES = FILE_BYTES + (1 << WINDOW_LOG) + 4 * STEP
MAX_FILE_PAYLOAD = MAX_WORK_BYTES + FILE_RECORD_BYTES
MAX_SEARCH_PAYLOAD = MAX_WORK_BYTES + SEARCH_RECORD_BYTES   # trials run one at a time in each interpreter
SHARED = 'left', 'tries', 'input', 'programs', 'records'   # what a file spends of the split's allowance


class Search:
    def __init__(self, ahead=False):
        self.ahead, self.tried = ahead, False   # one file in a worker, and whether it needed a trial
        self.left, self.tries, self.input = SEARCH_BYTES, SEARCH_TRIES, SEARCH_INPUT
        self.programs, self.records = SEARCH_PROGRAMS, SEARCH_RECORD_BYTES
        self.files = {}

    def spent(self, path):
        """In a worker, after its file → (what the trials spent, the file's own counters or None), or None without a trial"""
        if not self.tried: return None
        full, file = Search(), self.files.get(path)
        return {k: getattr(full, k) - getattr(self, k) for k in SHARED}, file and {k: v for k, v in vars(file).items() if isinstance(v, int)}

    def fits(self, spent):
        """Whether trials that spent this much never met a limit of the split. An output limit is passed to the decoder, so a whole file's must be left."""
        return self.left >= FILE_BYTES and all(getattr(self, k) > spent.get(k, 0) for k in SHARED)

    def spend(self, spent):
        for k, n in spent.items(): setattr(self, k, getattr(self, k) - n)

    def take(self, path, spent, file):
        """Spend what a worker's trials of a file spent → False when the file must be scanned here instead"""
        if path in self.files or len(self.files) >= SEARCH_FILES or not self.fits(spent): return False
        self.spend(spent)
        if file:
            budget = self.files[path] = Budget()
            vars(budget).update(file, search=self)
        return True


_search = contextvars.ContextVar('unmarked_search', default=None)
_file = contextvars.ContextVar('unmarked_file', default=None)


@contextlib.contextmanager
def search(ahead=False):
    """A split, including its main, targeted pass, full pass and any decoder retry; or one file a worker tries ahead."""
    if _search.get() is not None:
        yield _search.get()
        return
    budget = Search(ahead)
    token = _search.set(budget)
    try: yield budget
    finally:
        budget.files.clear()
        _search.reset(token)


def split_search():
    return _search.get() or Search()


def try_ahead():
    """Whether a trial may run in this worker"""
    split = _search.get()
    if not split or not split.ahead: return False
    split.tried = True
    return True


def current():
    return _file.get() or Budget()


def for_file(path):
    """One file can be split into many jobs. Keep just the counters of paths that incurred work."""
    split = _search.get()
    if split and path in split.files: return split.files[path]
    return Budget(path if split else None)


class Budget:
    """A file, including every part its reader hands over and a whole-file retry."""
    def __init__(self, path=None):
        self.path = path
        self.search = split_search()
        self.stream = STREAM_BYTES
        self.left, self.tries, self.input = FILE_BYTES, FILE_TRIES, FILE_INPUT
        self.look, self.marks, self.lengths = FILE_LOOK, FILE_MARKS, FILE_LENGTHS
        self.sequences = FILE_SEQUENCES
        self.programs, self.records = FILE_PROGRAMS, FILE_RECORD_BYTES
        self.short = self.issue = self.parts = self.file_limit = self.no_lengths = None

    def __enter__(self):
        self.short = self.issue = self.file_limit = None
        self.parts = []
        self.token = _file.set(self)
        return self

    def __exit__(self, *exc):
        _file.reset(self.token)
        self.token = self.no_lengths = None

    def track(self):
        if self.path is not None:
            if len(self.search.files) >= SEARCH_FILES: raise Limit('search files')
            self.search.files[self.path] = self
            self.path = None

    def marker(self, look):
        self.track()
        if not self.marks or look > self.look: raise FileLimit('file LZ4 marker search')
        self.marks -= 1
        self.look -= look

    def begin(self, size, stored):
        """One decoder call. Never pass a zero max_length to zlib (it means unlimited)."""
        self.track()
        if self.tries <= 0: raise FileLimit('file tries')
        if self.search.tries <= 0: raise Limit('search tries')
        n = min(self.left, self.search.left, self.stream - size)
        if n <= 0:
            if self.left <= 0: raise FileLimit('file bytes')
            raise Limit('search bytes' if self.search.left <= 0 else 'stream bytes')
        if stored > self.input: raise FileLimit('file input')
        if stored > self.search.input: raise Limit('search input')
        self.input -= stored
        self.search.input -= stored
        self.tries -= 1
        self.search.tries -= 1
        return n

    def charge(self, n):
        self.left -= n
        self.search.left -= n

    def record(self, size):
        # Charge before copying. Overlapping control sections can name the same large code area many times.
        self.track()
        for b, name in ((self, 'file'), (self.search, 'search')):
            if b.programs <= 0 or size > b.records: raise Limit(name + ' shader records')
            b.programs -= 1
            b.records -= size


def lz4_start(d, s, end):
    """The first block has no dictionary. Neither the length extension nor the offset can cross this block."""
    if s >= end: return False
    lit, k = d[s] >> 4, s + 1
    if lit == 15:
        i = _CONTINUATION.match(d, k, min(end, k + 1 + (end - k) // 256)).end()
        lit += (i - k) * 255; k = i
        if k == end or lit > end - k: return False
        lit += d[k]; k += 1
    k += lit
    return k == end or k + 2 < end and 0 < d[k] | d[k + 1] << 8 <= lit


def lz4_chain(d, p, order, gap, budget):
    """A chain of complete blocks. Roll back a failed last block without refunding its output."""
    out = bytearray()
    while p + gap < len(d):
        n = int.from_bytes(d[p:p + 4], order)
        s = p + gap
        if not 1 <= n <= BLOCK_BYTES or s + n > len(d): break
        start = len(out)
        room = budget.begin(start, n)
        try: ok = lz4_append(memoryview(d)[s:s + n], out, start + room, budget)
        finally: budget.charge(len(out) - start)
        if not ok:
            del out[start:]
            break
        p = s + n
    return out, p


_ZEROS = bytes(64)


def lengths(d, lo, m, budget):
    """Little- or big-endian u32 stored length 4, 8, 12 or 16 bytes before the block. Look closest first.
    Only consider words reaching the marker. Every possible length has a zero high byte."""
    # A borrowed memoryview has no rfind. Its search window is at most BACK bytes.
    window, base = (bytes(d[lo:m]), lo) if isinstance(d, memoryview) else (d, 0)
    i = m
    while (i := window.rfind(b'\0', lo - base, i - base) + base) >= lo:
        if i >= lo + 60 and d[i - 60:i + 4] == _ZEROS:   # no word in either byte order in this padding
            i -= 57
            continue
        if not budget.lengths: raise FileLimit('file LZ4 lengths')
        budget.lengths -= 1
        for p, order in ((i - 3, 'little'), (i, 'big')):
            if p < lo or p + 4 >= m: continue
            n = int.from_bytes(d[p:p + 4], order)
            if not max(15, m - p - 16) < n <= min(BLOCK_BYTES, len(d) - p - 4): continue
            for gap in (4, 8, 12, 16):
                s = p + gap
                if s >= m or s + n > len(d): break
                if s + n >= m + 4 and lz4_start(d, s, s + n): yield p, order, gap


# A fixed tree starts with zero or more literals. Check that the first match can refer to them before
# sending an otherwise ordinary file back from a worker. Codes are read most significant bit first.
_REVERSE = bytes(int(f'{i:08b}'[::-1], 2) for i in range(256))


def deflate_start(d, at, size=None, *, direct=False, continuation=False):
    """Necessary conditions on the first block header, without starting a decoder."""
    kind = d[at] >> 1 & 3
    if kind == 3: return False
    if kind == 0:   # stored: LEN and NLEN
        n, other = struct.unpack_from('<HH', d, at + 1)
        return n ^ other == 0xffff and n <= (len(d) if size is None else size) - at - 5
    if kind == 2:   # dynamic: the code length alphabet must make a complete prefix code
        bits = int.from_bytes(d[at:at + 10], 'little')
        if bits >> 3 & 31 > 29 or bits >> 8 & 31 > 29: return False
        count, total, bits = 4 + (bits >> 13 & 15), 0, bits >> 17
        for _ in range(count):
            if n := bits & 7: total += 128 >> n
            if total > 128: return False
            bits >>= 3
        return total == 128
    bits = int.from_bytes(d[at:at + 24], 'little') >> 3
    used = 3 + 7   # fixed header and end-of-block code, plus the literal widths below
    for literals in range(min(18, len(d) - at - 3)):
        code = _REVERSE[bits & 255]
        if 48 <= code < 192 or code >= 200:
            used += 8 + (code >= 200)
            bits >>= 8 + (code >= 200)
            continue
        if code < 2:
            if not d[at] & 1: return True
            if not literals: return continuation   # an empty frame can carry a pending tail forward
            if not direct: return True
            # A few literals alone cannot hold a program. A direct split needs
            # another frame immediately after this one. Never probe past a sniff.
            end = at + (used + 7) // 8
            if end + 24 > len(d) and size is not None and len(d) < size: return True
            return end + 5 <= len(d) and deflate_start(d, end, size, continuation=True)
        if code in (198, 199) or not literals: return False
        length = code >> 1 if code < 48 else code - 192 + 24
        bits >>= (7 if code < 48 else 8) + (0 if length == 29 else max(0, (length - 5) // 4))
        distance = _REVERSE[bits & 31] >> 3
        return distance < 4 and distance < literals or distance >= 4 and (2 + distance % 2) << (distance // 2 - 1) < literals
    return True


def offsets(d, size=None):
    """With the first 64 bytes and full size, keep every offset whose header might continue past the prefix."""
    if size is None: size = len(d)
    end = size - 16
    if end < 0: return
    words = struct.unpack_from('<16I', d) if end >= 48 else struct.unpack_from(f'<{len(d) // 4}I', d)
    named = {v for v in words if v <= end and v not in (0, 8, 16)}
    for at in sorted(named | {0, 8, 16}) if named else (0, 8, 16):
        if at > end: continue
        if (at + 24 > len(d) and len(d) < size) or deflate_start(d, at, size, direct=True): yield at


def inflate(d, at, budget, wbits=-15, zs=None):
    """One pass, including the trial prefix → (bytes, end) or None. An error hides what the last call put out,
    so charge its whole allowance. Use the same ceiling on a wrapped stream found inside the first one."""
    error = zs.ZstdError if zs else zlib.error
    z, out, mv, full = None, bytearray(), memoryview(d), False
    while z is None or not z.eof:
        if zs and z and not z.needs_input: piece = b''
        elif not zs and z and z.unconsumed_tail: piece = z.unconsumed_tail
        elif at < len(d):
            piece = mv[at:at + (STEP if out else 512)]
            at += len(piece)
        elif not zs and full: piece = b''   # zlib may still be copying a match after consuming the last byte
        else: return None
        cap = min(budget.begin(len(out), len(piece)), STEP if out else 512)
        before = len(out)
        try:
            if z is None:
                z = zs.ZstdDecompressor(options={zs.DecompressionParameter.window_log_max: WINDOW_LOG}) if zs else zlib.decompressobj(wbits)
            out += z.decompress(piece, max_length=cap)
        except error:
            budget.charge(cap)
            return None
        written = len(out) - before
        budget.charge(written)
        full = written == cap
    return out, at - len(z.unused_data)
