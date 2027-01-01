"""One raw LZO1X block with an exact output length."""
import ctypes
import functools

import reader_host


@functools.cache
def decoder():
    fn = getattr(reader_host.load('lzo1x.c'), 'nx_lzo1x', None)
    if fn is not None:
        fn.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t]
        fn.restype = ctypes.c_int
    return fn


def decompress(data, size):
    # Even an extended match adds at most 255 bytes per input byte.
    if not 0 <= size <= 255 * len(data): raise ValueError('impossible LZO1X output length')
    read = decoder()
    if read is None: raise ValueError('LZO1X decoder unavailable')
    if not isinstance(data, bytes): data = bytes(data)
    raw = bytearray(size)
    dst = (ctypes.c_char * size).from_buffer(raw)
    if not read(data, len(data), dst, size): raise ValueError('invalid LZO1X stream or length')
    return raw
