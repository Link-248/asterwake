"""Bounded, read-only native scans for patch_nso. Results are in input order."""
import ctypes as ct
import os
from pathlib import Path
import re
import sys

import capstone

SIZE, PTR = ct.c_size_t, ct.c_void_p


class Decoder(ct.Structure):
    # Function pointers from the same Capstone library that owns the handles.
    _fields_ = [(name, PTR) for name in ('cs_malloc', 'cs_free', 'cs_disasm_iter', 'cs_errno')]


class Lane(SIZE):
    """Own the handle even if cancellation arrives as cs_open returns."""
    def __init__(self, cs_open, cs_close):
        self.close = cs_close
        err = cs_open(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM, ct.byref(self))
        if err: raise capstone.CsError(err)

    def __del__(self):
        if self.value: self.close(ct.byref(self))


def load(image, workers):
    if sys.byteorder != 'little' or sys.platform == 'win32':
        raise OSError('no native rewriter for this platform')
    if sys.platform == 'android':
        path = 'librewrite_scan.so'   # Bionic maps the arm64-v8a entry in the APK
    else:
        path = Path(__file__).with_name('librewrite_scan.dylib' if sys.platform == 'darwin' else 'librewrite_scan.so')
    lib = ct.CDLL(str(path))
    return Scan(lib, image, workers)


class Scan:
    def __init__(self, lib, image, workers):
        self.lib = lib
        self.buf = (ct.c_ubyte * len(image)).from_buffer(image)
        self.ptr = ct.addressof(self.buf)
        lib.rewrite_scan.argtypes = [PTR, SIZE, SIZE, PTR, PTR, PTR, SIZE, ct.c_uint, PTR, ct.POINTER(Decoder), SIZE]
        lib.rewrite_scan.restype = ct.c_int
        lib.rewrite_function.argtypes = [PTR, PTR, SIZE, SIZE]
        lib.rewrite_function.restype = ct.c_bool
        cs = capstone._cs
        self.decoder = Decoder(*(ct.cast(getattr(cs, name), PTR) for name, _ in Decoder._fields_))
        self.operands = capstone._cs_insn.op_str.offset
        cs_open, cs_close = cs.cs_open, cs.cs_close
        # A word batch covers at most 256 KiB, with one lane per 256 words.
        self.workers = min(workers, (min(len(image), 0x40000) + 1023) // 1024)
        self.lanes = [Lane(cs_open, cs_close) for _ in range(self.workers)]
        self.handles = (SIZE * self.workers)(*(lane.value for lane in self.lanes))

    def batch(self, base, count, heads=None, stops=None, validity_only=False):
        # Limit work per return to Python for both kinds of interrupt. Each lane
        # owns a Capstone handle and an output slice, with no Python callbacks.
        workers = min(self.workers, (count + 255) // 256)
        flags = bytearray(count)
        err = self.lib.rewrite_scan(self.ptr, base, count, (ct.c_ubyte * count).from_buffer(flags),
                                    heads, stops, len(stops)//2 if stops is not None else 0,
                                    workers, self.handles, ct.byref(self.decoder), 0 if validity_only else self.operands)
        if err: raise OSError(err, os.strerror(err))
        return flags

    def undecodable(self, start, end):
        count = 0
        for lo in range(start, end, 0x40000):
            flags = self.batch(lo, (min(end, lo+0x40000)-lo)//4, validity_only=True)
            count += flags.count(4) + flags.count(6)
        return count

    def words(self, ranges, progress):
        from array import array
        x18, sites = set(), array('I')
        self.flags = bytearray([128]) * ((max(end for _, end in ranges) + 3)//4)
        self.flagbuf = (ct.c_ubyte * len(self.flags)).from_buffer(self.flags)
        total = sum(end-start for start, end in ranges)
        done = 0
        for start, end in ranges:
            # scan's unpack_from reads the last word into the next segment if
            # text ends mid-word; disasm_lite sees only the bytes inside text.
            for lo in range(start, end, 0x40000):
                size = min(0x40000, end-lo)
                flags = self.batch(lo, size//4) if size >= 4 else b''
                self.flags[lo//4:lo//4+len(flags)] = flags
                for m in re.finditer(rb'[\x01-\x03\x06\x07]', flags):
                    i = m.start()
                    at = lo + 4*i
                    if flags[i] & 1: x18.add(at)
                    sites.append(at)
                if size % 4: sites.append(lo + (size & ~3))
                done += size
                progress('x18', done, total)
        return x18, sites

    def function(self, start, end, select_end):
        if start % 4 or not 0 <= start <= end <= len(self.flags)*4: return True
        return self.lib.rewrite_function(self.ptr + start, ct.addressof(self.flagbuf) + start//4, end-start,
                                         select_end-start if start < select_end <= end else 0)

    def spin_heads(self, heads, candidates, stops):
        masks = (ct.c_uint32 * (2*len(stops)))(*(v for pair in stops for v in pair))
        for first in range(0, len(heads), 4096):
            batch = heads[first:first+4096]
            edges = (ct.c_int64 * (2*len(batch)))(*(v for h in batch for v in (h, max(candidates[h]))))
            flags = self.batch(0, len(batch), edges, masks)
            yield from ((h, flag == 1) for h, flag in zip(batch, flags) if flag)
