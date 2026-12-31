"""Exactly one LZHAM stream with a 32 KiB dictionary and a zlib wrapper."""
import ctypes
import functools
import zlib

import reader_host


@functools.cache
def decoder():
    lib = reader_host.load('lzham.c')
    fn = getattr(lib, 'nx_lzham15', None)
    if fn is not None:
        fn.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t]
        fn.restype = ctypes.c_int
    return fn


def decompress(data, size):
    if len(data) < 7 or data[0] != 14 or data[1] & 32 or int.from_bytes(data[:2], 'big') % 31:
        raise ValueError('invalid LZHAM header')
    read = decoder()
    if read is None: raise ValueError('LZHAM decoder unavailable')
    raw = ctypes.create_string_buffer(size)
    if not read(data, len(data), raw, size): raise ValueError('invalid LZHAM blocks or length')
    if zlib.adler32(raw) != int.from_bytes(data[-4:], 'big'): raise ValueError('incorrect LZHAM checksum')
    return raw.raw
