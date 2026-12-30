"""Native multi-threaded C accelerator loader (dm/tools/nxfastprep.c -> libnxfastprep.so / .dylib).

Provides drop-in accelerated implementations for:
  - patch_nso.py: shape scanners, ARM64 direct bitmask scanner, branch_entries, spin_region CFG analyzer
  - shader_split.py / cra.py / nso.py: thread-safe & Python 3.14 sub-interpreter-safe LZ4 block & frame
    decompression (eliminating the NoLz4 main-interpreter stall) and multi-threaded magic scanning.

Falls back cleanly to None when the native library is absent or DM_NXFASTPREP=0.
"""
import array
import contextlib
import ctypes
import os
import sys

ENV_ENABLE = 'DM_NXFASTPREP'
ENV_LIB = 'DM_NXFASTPREP_LIB'

_KIND_NAMES = (
    None,
    'x18',
    'svc',
    'tpidr_r',
    'tpidr_w',
    'tpidrro_r',
    'cntpct',
    'cntvct',
    'ctr',
    'sp_align',
)
_KIND_HAS_ARG = (False, False, True, False, False, False, True, True, True, True)


class _PyBuffer(ctypes.Structure):
    _fields_ = [
        ('buf', ctypes.c_void_p),
        ('obj', ctypes.c_void_p),
        ('len', ctypes.c_ssize_t),
        ('itemsize', ctypes.c_ssize_t),
        ('readonly', ctypes.c_int),
        ('ndim', ctypes.c_int),
        ('format', ctypes.c_char_p),
        ('shape', ctypes.c_void_p),
        ('strides', ctypes.c_void_p),
        ('suboffsets', ctypes.c_void_p),
        ('internal', ctypes.c_void_p),
    ]


_get_buf = ctypes.pythonapi.PyObject_GetBuffer
_get_buf.argtypes = [ctypes.py_object, ctypes.POINTER(_PyBuffer), ctypes.c_int]
_get_buf.restype = ctypes.c_int

_rel_buf = ctypes.pythonapi.PyBuffer_Release
_rel_buf.argtypes = [ctypes.POINTER(_PyBuffer)]
_rel_buf.restype = None


@contextlib.contextmanager
def _pin_buffer(obj):
    """Zero-copy read-only (ptr, length) view over bytes/bytearray/memoryview/mmap/romfs.Slice."""
    vb = _PyBuffer()
    delta = 0
    length = None
    target = obj
    if hasattr(obj, 'mapping') and hasattr(obj, 'delta'):
        target = obj.mapping
        delta = int(obj.delta)
        length = len(obj)
    if _get_buf(target, ctypes.byref(vb), 0) != 0:
        # Clear any pending C-API exception before raising TypeError
        raise TypeError(f'object of type {type(obj).__name__} does not export a contiguous buffer')
    try:
        ptr = (vb.buf or 0) + delta
        n = vb.len - delta if length is None else min(length, max(0, vb.len - delta))
        yield ctypes.c_void_p(ptr), int(n)
    finally:
        _rel_buf(ctypes.byref(vb))


class _ScanSite(ctypes.Structure):
    _fields_ = [('off', ctypes.c_uint32), ('kind', ctypes.c_uint16), ('arg', ctypes.c_uint16)]


class _SpinEdge(ctypes.Structure):
    _fields_ = [('target', ctypes.c_uint32), ('branch_off', ctypes.c_uint32)]


def _u32_pairs(ranges):
    arr = array.array('I')
    for a, b in ranges:
        arr.append(int(a))
        arr.append(int(b))
    return arr


def _default_workers(workers):
    if workers and workers > 0:
        return int(workers)
    return max(1, min(8, os.cpu_count() or 1))


class FastPrep:
    def __init__(self, lib, path):
        self.lib = lib
        self.path = path
        u8p = ctypes.c_void_p
        u32p = ctypes.POINTER(ctypes.c_uint32)
        u64p = ctypes.POINTER(ctypes.c_uint64)
        szp = ctypes.POINTER(ctypes.c_size_t)

        lib.nx_free.argtypes = [ctypes.c_void_p]
        lib.nx_free.restype = None

        for fn_name in (
            'nx_exclusive_order_sites',
            'nx_store_load_sites',
            'nx_flag_store_sites',
            'nx_ring_sites',
            'nx_fill_sites',
            'nx_odd_sp_cands',
        ):
            f = getattr(lib, fn_name)
            f.argtypes = [u8p, u32p, ctypes.c_size_t, ctypes.c_uint, ctypes.POINTER(u32p), szp]
            f.restype = ctypes.c_int

        lib.nx_arm64_x18_classify.argtypes = [ctypes.c_uint32]
        lib.nx_arm64_x18_classify.restype = ctypes.c_int

        lib.nx_arm64_undec_cands.argtypes = [
            u8p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint,
            ctypes.POINTER(u32p), szp,
        ]
        lib.nx_arm64_undec_cands.restype = ctypes.c_int

        lib.nx_arm64_scan.argtypes = [
            u8p, u32p, ctypes.c_size_t, ctypes.c_uint, ctypes.c_int,
            ctypes.POINTER(ctypes.POINTER(_ScanSite)), szp,
            ctypes.POINTER(ctypes.POINTER(_SpinEdge)), szp,
            ctypes.POINTER(u32p), szp,
        ]
        lib.nx_arm64_scan.restype = ctypes.c_int

        lib.nx_branch_entries.argtypes = [
            u8p, u32p, ctypes.c_size_t, u32p, ctypes.c_size_t, ctypes.c_uint,
            ctypes.POINTER(u64p), szp,
        ]
        lib.nx_branch_entries.restype = ctypes.c_int

        lib.nx_spin_analyze.argtypes = [
            u8p, ctypes.c_size_t,
            u32p, ctypes.c_size_t,
            u32p, ctypes.c_size_t,
            u32p, ctypes.c_size_t,
            ctypes.c_uint, ctypes.c_void_p,
        ]
        lib.nx_spin_analyze.restype = ctypes.c_int

        lib.nx_lz4_decompress_block.argtypes = [
            u8p, ctypes.c_size_t, u8p, ctypes.c_size_t, u8p, ctypes.c_size_t,
        ]
        lib.nx_lz4_decompress_block.restype = ctypes.c_int64

        lib.nx_lz4_decompress_frame.argtypes = [
            u8p, ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_void_p), szp, szp,
            ctypes.c_size_t, ctypes.c_size_t,
        ]
        lib.nx_lz4_decompress_frame.restype = ctypes.c_int

        lib.nx_scan_magic.argtypes = [
            u8p, ctypes.c_size_t, u8p, ctypes.c_size_t,
            ctypes.c_size_t, ctypes.c_size_t, ctypes.c_uint,
            ctypes.POINTER(u64p), szp,
        ]
        lib.nx_scan_magic.restype = ctypes.c_int

        lib.nx_find_magic.argtypes = [
            u8p, ctypes.c_size_t, u8p, ctypes.c_size_t,
            ctypes.c_size_t, ctypes.c_size_t, ctypes.c_uint,
        ]
        lib.nx_find_magic.restype = ctypes.c_int64

        lib.nx_yaz0_decompress.argtypes = [
            u8p, ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_void_p), szp, szp, szp,
        ]
        lib.nx_yaz0_decompress.restype = ctypes.c_int

        lib.nx_scan_gen_streams.argtypes = [
            u8p, ctypes.c_size_t, ctypes.c_size_t, ctypes.c_size_t,
            ctypes.POINTER(u64p), szp,
        ]
        lib.nx_scan_gen_streams.restype = ctypes.c_int

    def _run_u32_list(self, fn, img, ranges, workers):
        if not ranges:
            return []
        ra = _u32_pairs(ranges)
        rptr = ctypes.cast(ra.buffer_info()[0], ctypes.POINTER(ctypes.c_uint32))
        out_p = ctypes.POINTER(ctypes.c_uint32)()
        out_n = ctypes.c_size_t(0)
        with _pin_buffer(img) as (ptr, _):
            rc = fn(ptr, rptr, len(ranges), _default_workers(workers), ctypes.byref(out_p), ctypes.byref(out_n))
        if rc != 0:
            raise MemoryError('nxfastprep scan failed')
        n = out_n.value
        if not n:
            if out_p:
                self.lib.nx_free(out_p)
            return []
        try:
            arr = array.array('I')
            arr.frombytes(ctypes.string_at(out_p, n * 4))
            return arr.tolist()
        finally:
            self.lib.nx_free(out_p)

    def _run_u32_pairs(self, fn, img, ranges, workers):
        if not ranges:
            return []
        ra = _u32_pairs(ranges)
        rptr = ctypes.cast(ra.buffer_info()[0], ctypes.POINTER(ctypes.c_uint32))
        out_p = ctypes.POINTER(ctypes.c_uint32)()
        out_n = ctypes.c_size_t(0)
        with _pin_buffer(img) as (ptr, _):
            rc = fn(ptr, rptr, len(ranges), _default_workers(workers), ctypes.byref(out_p), ctypes.byref(out_n))
        if rc != 0:
            raise MemoryError('nxfastprep pair scan failed')
        n = out_n.value
        if not n:
            if out_p:
                self.lib.nx_free(out_p)
            return []
        try:
            arr = array.array('I')
            arr.frombytes(ctypes.string_at(out_p, n * 8))
            return [(arr[i], arr[i + 1]) for i in range(0, len(arr), 2)]
        finally:
            self.lib.nx_free(out_p)

    def exclusive_order_sites(self, img, ranges, workers=0):
        return self._run_u32_list(self.lib.nx_exclusive_order_sites, img, ranges, workers)

    def store_load_sites(self, img, ranges, workers=0):
        return self._run_u32_pairs(self.lib.nx_store_load_sites, img, ranges, workers)

    def flag_store_sites(self, img, ranges, workers=0):
        return self._run_u32_list(self.lib.nx_flag_store_sites, img, ranges, workers)

    def ring_sites(self, img, ranges, workers=0):
        return self._run_u32_list(self.lib.nx_ring_sites, img, ranges, workers)

    def fill_sites(self, img, ranges, workers=0):
        return self._run_u32_pairs(self.lib.nx_fill_sites, img, ranges, workers)

    def odd_sp_cands(self, img, ranges, workers=0):
        return self._run_u32_list(self.lib.nx_odd_sp_cands, img, ranges, workers)

    def arm64_undec_cands(self, img, start, end, workers=0):
        """Return offsets in [start, end) that C bitmask decoder could not prove valid AArch64."""
        if end <= start + 3:
            return []
        out_p = ctypes.POINTER(ctypes.c_uint32)()
        out_n = ctypes.c_size_t(0)
        with _pin_buffer(img) as (ptr, _):
            rc = self.lib.nx_arm64_undec_cands(
                ptr, int(start), int(end), _default_workers(workers),
                ctypes.byref(out_p), ctypes.byref(out_n),
            )
        if rc != 0:
            raise MemoryError('nx_arm64_undec_cands failed')
        n = out_n.value
        if not n:
            if out_p:
                self.lib.nx_free(out_p)
            return []
        try:
            arr = array.array('I')
            arr.frombytes(ctypes.string_at(out_p, n * 4))
            return arr.tolist()
        finally:
            self.lib.nx_free(out_p)

    def arm64_scan(self, img, ranges, workers=0, do_x18=True):
        """Scan ranges in parallel C -> (kinds_dict, spin_cand_dict, x18_set, ambig_offs)."""
        kinds = {}
        spin_cand = {}
        x18_set = set()
        ambig = []
        if not ranges:
            return kinds, spin_cand, x18_set, ambig
        ra = _u32_pairs(ranges)
        rptr = ctypes.cast(ra.buffer_info()[0], ctypes.POINTER(ctypes.c_uint32))
        s_p = ctypes.POINTER(_ScanSite)()
        s_n = ctypes.c_size_t(0)
        e_p = ctypes.POINTER(_SpinEdge)()
        e_n = ctypes.c_size_t(0)
        a_p = ctypes.POINTER(ctypes.c_uint32)()
        a_n = ctypes.c_size_t(0)
        with _pin_buffer(img) as (ptr, _):
            rc = self.lib.nx_arm64_scan(
                ptr, rptr, len(ranges), _default_workers(workers), 1 if do_x18 else 0,
                ctypes.byref(s_p), ctypes.byref(s_n),
                ctypes.byref(e_p), ctypes.byref(e_n),
                ctypes.byref(a_p), ctypes.byref(a_n),
            )
        if rc != 0:
            raise MemoryError('nx_arm64_scan failed')
        try:
            ns = s_n.value
            if ns:
                raw = ctypes.string_at(s_p, ns * 8)
                u32 = array.array('I')
                u32.frombytes(raw)
                # Each ScanSite is (off: u32, kind: u16, arg: u16) -> 2 u32s (little-endian)
                names = _KIND_NAMES
                has_arg = _KIND_HAS_ARG
                for i in range(0, len(u32), 2):
                    off = u32[i]
                    ka = u32[i + 1]
                    k = ka & 0xFFFF
                    if k == 1:
                        kinds[off] = ('x18', None)
                        x18_set.add(off)
                    else:
                        kinds[off] = (names[k], (ka >> 16) if has_arg[k] else None)
            ne = e_n.value
            if ne:
                raw = ctypes.string_at(e_p, ne * 8)
                u32 = array.array('I')
                u32.frombytes(raw)
                setdefault = spin_cand.setdefault
                for i in range(0, len(u32), 2):
                    setdefault(u32[i], []).append(u32[i + 1])
            na = a_n.value
            if na:
                arr = array.array('I')
                arr.frombytes(ctypes.string_at(a_p, na * 4))
                ambig = arr.tolist()
        finally:
            if s_p:
                self.lib.nx_free(s_p)
            if e_p:
                self.lib.nx_free(e_p)
            if a_p:
                self.lib.nx_free(a_p)
        return kinds, spin_cand, x18_set, ambig

    def branch_entries(self, img, code_ranges, fn_ranges, workers=0):
        out = {r: set() for r in fn_ranges}
        if not fn_ranges or not code_ranges:
            return out
        ca = _u32_pairs(code_ranges)
        fa = _u32_pairs(fn_ranges)
        cptr = ctypes.cast(ca.buffer_info()[0], ctypes.POINTER(ctypes.c_uint32))
        fptr = ctypes.cast(fa.buffer_info()[0], ctypes.POINTER(ctypes.c_uint32))
        h_p = ctypes.POINTER(ctypes.c_uint64)()
        h_n = ctypes.c_size_t(0)
        with _pin_buffer(img) as (ptr, _):
            rc = self.lib.nx_branch_entries(
                ptr, cptr, len(code_ranges), fptr, len(fn_ranges),
                _default_workers(workers), ctypes.byref(h_p), ctypes.byref(h_n),
            )
        if rc != 0:
            raise MemoryError('nx_branch_entries failed')
        try:
            nh = h_n.value
            if nh:
                arr = array.array('Q')
                arr.frombytes(ctypes.string_at(h_p, nh * 8))
                for packed in arr:
                    out[fn_ranges[packed >> 32]].add(packed & 0xFFFFFFFF)
        finally:
            if h_p:
                self.lib.nx_free(h_p)
        return out

    def spin_analyze(self, img, heads_hi, touched_sorted, data_blocks, workers=0):
        """Analyze candidate spin heads in parallel C -> bytes of {0=reject, 1=accepted, 2=fallback}."""
        n = len(heads_hi)
        if not n:
            return b''
        ha = _u32_pairs(heads_hi)
        ta = array.array('I', touched_sorted)
        da = _u32_pairs(data_blocks)
        hptr = ctypes.cast(ha.buffer_info()[0], ctypes.POINTER(ctypes.c_uint32))
        tptr = ctypes.cast(ta.buffer_info()[0], ctypes.POINTER(ctypes.c_uint32)) if ta else ctypes.POINTER(ctypes.c_uint32)()
        dptr = ctypes.cast(da.buffer_info()[0], ctypes.POINTER(ctypes.c_uint32)) if da else ctypes.POINTER(ctypes.c_uint32)()
        status = bytearray(n)
        with _pin_buffer(img) as (iptr, ilen), _pin_buffer(status) as (sptr, _):
            rc = self.lib.nx_spin_analyze(
                iptr, ilen, hptr, n, tptr, len(ta), dptr, len(data_blocks),
                _default_workers(workers), sptr,
            )
        if rc != 0:
            raise MemoryError('nx_spin_analyze failed')
        return bytes(status)

    def lz4_decompress(self, src, uncompressed_size, dict=None):
        """Thread-safe & sub-interpreter-safe LZ4 block decompression (raises ValueError on error)."""
        sz = int(uncompressed_size)
        if sz < 0:
            raise ValueError('negative uncompressed_size')
        if sz == 0:
            if len(src) == 0:
                return b''
        out = bytearray(sz)
        with _pin_buffer(src) as (sptr, slen):
            if sz:
                d_ctx = _pin_buffer(out)
            else:
                d_ctx = contextlib.nullcontext((ctypes.c_void_p(0), 0))
            with d_ctx as (dptr, _):
                if dict is not None and len(dict):
                    with _pin_buffer(dict) as (kptr, klen):
                        n = self.lib.nx_lz4_decompress_block(sptr, slen, dptr, sz, kptr, klen)
                else:
                    n = self.lib.nx_lz4_decompress_block(sptr, slen, dptr, sz, None, 0)
        if n < 0:
            raise ValueError(f'LZ4 block decompression failed ({n})')
        if n != sz:
            del out[n:]
        return bytes(out)

    def lz4_decompress_frame(self, src, limit=None):
        """LZ4 frame decompression matching shader_split.lz4_frame (budget=None)."""
        lim = 0 if limit is None else int(limit)
        if limit is not None and lim <= 0:
            return b'', None
        out_p = ctypes.c_void_p(0)
        out_n = ctypes.c_size_t(0)
        consumed = ctypes.c_size_t(0)
        with _pin_buffer(src) as (sptr, slen):
            rc = self.lib.nx_lz4_decompress_frame(
                sptr, slen, ctypes.byref(out_p), ctypes.byref(out_n),
                ctypes.byref(consumed), lim, 0,
            )
        if rc < 0:
            if out_p.value:
                self.lib.nx_free(out_p)
            raise ValueError(f'LZ4 frame decompression failed ({rc})')
        try:
            data = ctypes.string_at(out_p.value, out_n.value) if out_n.value else b''
        finally:
            if out_p.value:
                self.lib.nx_free(out_p)
        if limit is None:
            return data
        return (data, None) if rc == 1 else (data, int(consumed.value))

    def scan_magic(self, buf, needle, start=0, end=None, workers=0):
        """Multi-threaded non-overlapping literal scan in buf[start:end] -> sorted list of offsets."""
        if not needle:
            return []
        blen = len(buf)
        s = max(0, int(start))
        e = blen if end is None else min(blen, int(end))
        if e - s < len(needle):
            return []
        out_p = ctypes.POINTER(ctypes.c_uint64)()
        out_n = ctypes.c_size_t(0)
        with _pin_buffer(buf) as (bptr, real_len), _pin_buffer(needle) as (nptr, nlen):
            rc = self.lib.nx_scan_magic(
                bptr, real_len, nptr, nlen, s, min(e, real_len),
                _default_workers(workers), ctypes.byref(out_p), ctypes.byref(out_n),
            )
        if rc != 0:
            raise MemoryError('nx_scan_magic failed')
        n = out_n.value
        if not n:
            if out_p:
                self.lib.nx_free(out_p)
            return []
        try:
            arr = array.array('Q')
            arr.frombytes(ctypes.string_at(out_p, n * 8))
            return arr.tolist()
        finally:
            self.lib.nx_free(out_p)

    def find_magic(self, buf, needle, start=0, end=None, workers=0):
        """Multi-threaded first literal match in buf[start:end] -> offset or -1."""
        if not needle:
            return start if 0 <= start <= len(buf) else -1
        blen = len(buf)
        s = max(0, int(start))
        e = blen if end is None else min(blen, int(end))
        if e - s < len(needle):
            return -1
        with _pin_buffer(buf) as (bptr, real_len), _pin_buffer(needle) as (nptr, nlen):
            return int(self.lib.nx_find_magic(
                bptr, real_len, nptr, nlen, s, min(e, real_len), _default_workers(workers),
            ))

    def yaz0_decompress(self, src):
        """Native C Yaz0 decompressor -> (rc, bytes_or_None, err_pos, err_val)."""
        out_p = ctypes.c_void_p(0)
        out_n = ctypes.c_size_t(0)
        err_pos = ctypes.c_size_t(0)
        err_val = ctypes.c_size_t(0)
        with _pin_buffer(src) as (sptr, slen):
            rc = self.lib.nx_yaz0_decompress(
                sptr, slen, ctypes.byref(out_p), ctypes.byref(out_n),
                ctypes.byref(err_pos), ctypes.byref(err_val),
            )
        if rc != 0:
            if out_p.value:
                self.lib.nx_free(out_p)
            return int(rc), None, int(err_pos.value), int(err_val.value)
        try:
            data = ctypes.string_at(out_p.value, out_n.value) if out_n.value else b''
        finally:
            if out_p.value:
                self.lib.nx_free(out_p)
        return 0, data, 0, 0

    def scan_gen_streams(self, buf, start=0, end=None):
        """Single-pass C scan for zstd/LZ4/zlib/gzip stream headers in buf[start:end]."""
        blen = len(buf)
        s = max(0, int(start))
        e = blen if end is None else min(blen, int(end))
        if s >= e:
            return []
        out_p = ctypes.POINTER(ctypes.c_uint64)()
        out_n = ctypes.c_size_t(0)
        with _pin_buffer(buf) as (bptr, real_len):
            rc = self.lib.nx_scan_gen_streams(
                bptr, real_len, s, min(e, real_len),
                ctypes.byref(out_p), ctypes.byref(out_n),
            )
        if rc != 0:
            raise MemoryError('nx_scan_gen_streams failed')
        n = out_n.value
        if not n:
            if out_p:
                self.lib.nx_free(out_p)
            return []
        try:
            arr = array.array('Q')
            arr.frombytes(ctypes.string_at(out_p, n * 8))
            return arr.tolist()
        finally:
            self.lib.nx_free(out_p)


_UNSET = object()
_CACHED = _UNSET


def _candidate_path():
    if os.environ.get('DM_NXFASTPREP') == '0':
        return None
    explicit = os.environ.get('DM_NXFASTPREP_LIB')
    if explicit:
        return explicit
    if sys.platform == 'android':
        return 'libnxfastprep.so'
    here = os.path.dirname(os.path.abspath(__file__))
    ext = 'dylib' if sys.platform == 'darwin' else 'so'
    local = os.path.join(here, f'libnxfastprep.{ext}')
    return local if os.path.isfile(local) else None


def get():
    """Return the loaded FastPrep instance, or None if disabled / unavailable."""
    global _CACHED
    if _CACHED is not _UNSET:
        return _CACHED
    path = _candidate_path()
    if not path:
        _CACHED = None
        return None
    try:
        lib = ctypes.CDLL(path)
        _CACHED = FastPrep(lib, path)
    except OSError:
        _CACHED = None
    return _CACHED


def reload():
    """Drop the cached handle and probe again (for tests and benchmarks)."""
    global _CACHED
    _CACHED = _UNSET
    return get()
