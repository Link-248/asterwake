"""Extent checks shared by the mapped and streaming readers of unmarked pieces."""
import ctypes
import functools
import os
import re
import struct
import sys


_PAIR = re.compile(rb'(?s)\0(?<!\0{4})(?=...\0)(?!\0{4})')
_SIZE = re.compile(rb'\0(?<=[\0-\x3f]\0)(?<!\0{4})')


@functools.cache
def native():
    """Optional negative filter. Source checkouts and older packaged readers still use the checked paths."""
    if sys.byteorder != 'little': return None
    path = os.environ.get('DM_AES_LIB')
    if sys.platform == 'darwin' and not path:
        import reader_host
        lib = reader_host.load('piece_lengths.c')
        if lib is None: return None
    else:
        try: lib = ctypes.CDLL(path or 'libnxaes.so')
        except OSError: return None
    try: lengths, frames = lib.nx_piece_lengths, lib.nx_piece_frames
    except AttributeError: return None
    buffer = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_size_t]
    lengths.argtypes = buffer + [ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32), ctypes.c_uint]
    frames.argtypes = buffer + [ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t), ctypes.c_uint]
    lengths.restype = frames.restype = ctypes.c_int
    return lib


class _Buffer(ctypes.Structure):
    """CPython Py_buffer for a borrowed, contiguous read-only mapping (PyBUF_SIMPLE)."""
    _fields_ = [('buf', ctypes.c_void_p), ('obj', ctypes.c_void_p), ('length', ctypes.c_ssize_t),
                ('itemsize', ctypes.c_ssize_t), ('readonly', ctypes.c_int), ('ndim', ctypes.c_int),
                ('format', ctypes.c_void_p), ('shape', ctypes.c_void_p), ('strides', ctypes.c_void_p),
                ('suboffsets', ctypes.c_void_p), ('internal', ctypes.c_void_p)]


def search(find, data, *args):
    """ctypes.from_buffer requires writable storage. Pin a mapping for just this one call."""
    if isinstance(data, bytes): return find(data, len(data), *args)
    if sys.implementation.name != 'cpython': return -1
    view = _Buffer()
    try: ctypes.pythonapi.PyObject_GetBuffer(ctypes.py_object(data), ctypes.byref(view), 0)
    except (TypeError, BufferError): return -1
    try: return find(view.buf, view.length, *args)
    finally: ctypes.pythonapi.PyBuffer_Release(ctypes.byref(view))


def frame_starts(data, start, end):
    """Offsets and the next unsearched byte, or None for the portable search."""
    if not (lib := native()): return None
    starts = (ctypes.c_size_t * 256)()
    n = search(lib.nx_piece_frames, data, start, end, starts, len(starts))
    if n == -2: return starts[:], starts[-1] + 1   # full batch, resume after its last match
    return (starts[:n], end) if n >= 0 else None


class Source:
    """A buffer or its prefix. On a stream, follow offsets without reading the intervening data."""
    def __init__(self, data, size=None, stream=None):
        self.data = data
        self.size = len(data) if size is None else size
        self.stream = stream
        self.starts = None

    def possible(self, marker, end):
        """A missing or inconclusive filter still needs the Python check."""
        if len(marker) != 4 or not (lib := native()): return True
        starts = (ctypes.c_uint32 * 256)()
        # A plain piece can start on the last byte searched, with its literal crossing the boundary.
        n = search(lib.nx_piece_lengths, self.data, end + len(marker) - 1, int.from_bytes(marker, 'little'), starts, len(starts))
        if n < 0: return True
        self.starts = starts[:n]
        return bool(n)

    def matches(self, pattern, end):
        if self.starts is None:
            yield from pattern.finditer(self.data, 3, end)
            return
        starts = self.starts
        if pattern is _PAIR:  # the stored length may be second
            starts = sorted(set(starts).union(at - 4 for at in starts if at >= 4))
        for at in starts:
            if hit := pattern.match(self.data, at + 3, end): yield hit

    def read(self, at, count):
        if at + count <= len(self.data): return self.data[at:at + count]
        if at + count > self.size: return b''
        self.stream.seek(at)
        block = self.stream.read(count)
        if len(block) < count: raise EOFError('short piece header')
        return block

    def words(self, at, stride):
        fmt = '<I' if stride == 4 else '<II'
        if at + stride <= len(self.data):
            return struct.unpack_from(fmt, self.data, at)
        return struct.unpack(fmt, self.read(at, stride))


class Chains:
    """Try each size order separately. A failed suffix fails for all earlier starts in that order."""
    def __init__(self, source, end, left, tries, stored, expanded):
        self.source, self.end, self.left = source, end, left
        self.tries, self.stored, self.expanded = tries, stored, expanded
        self.words = {}

    def length(self, pos):
        """All three layouts share the same words. Read and charge each position only once."""
        if pos not in self.words:
            if not self.left: return 0
            self.left -= 1
            self.words[pos] = self.source.words(pos, 4)[0]
        return self.words[pos]

    def follow(self, pos, stride, reverse, failed):
        path = []
        size = self.source.size
        while pos + stride < size and pos not in failed:
            stored, raw = self.length(pos), None
            if stride == 8:
                raw = self.length(pos + 4)
                if not reverse: raw, stored = stored, raw
                if not 0 < raw <= self.expanded: break
            if not 0 < stored <= self.stored or pos + stride + stored > size: break
            path.append(pos)
            pos += stride + stored
            if pos == size:
                # A shorter suffix may still fit. Finish checking long paths once
                # instead of walking the same prefix up to the limit at every start.
                if len(path) > self.tries:
                    failed.update(path[:-self.tries])
                    return None
                if stride == 4: return [(at + 4, self.words[at], None) for at in path]
                first, second = (0, 4) if reverse else (4, 0)
                return [(at + 8, self.words[at + first], self.words[at + second]) for at in path]
        failed.add(pos)
        failed.update(path)
        return None

    def singles(self):
        failed = set()
        for match in self.source.matches(_SIZE, self.end):
            if self.left <= 0: return
            if struct.unpack_from('<I', self.source.data, match.end() - 4)[0] > self.source.size - match.end(): continue
            if blocks := self.follow(match.end() - 4, 4, False, failed): yield blocks

    def pairs(self, single=None):
        failed = set(), set()
        for match in self.source.matches(_PAIR, self.end):
            pos = match.end() - 4
            # The last bytes of a deflate piece are not a raw size for its neighbour.
            if single and pos + 8 > single[0][0]: break
            a, b = struct.unpack_from('<II', self.source.data, pos)
            if a == b or min(a, b) > min(self.stored, self.source.size - pos - 8): continue
            for reverse in (False, True):
                if self.left <= 0: return
                if blocks := self.follow(pos, 8, reverse, failed[reverse]): yield blocks
