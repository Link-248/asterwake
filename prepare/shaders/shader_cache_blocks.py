"""Versioned NX shader cache blocks. A record may start in any block."""
import struct

import unmarked
from shader_generic import gen_decode
from shader_members import read_at
from shader_records import scan_records

BLOCK = 32 << 10


def blocks(stream, size, count, width, state):
    at = 8
    for i in range(count):
        if at + width > size: raise ValueError('truncated cache block length')
        desc = read_at(stream, at, width)
        n = int.from_bytes(desc[:4], 'little')
        at += width
        if not 6 <= n <= 2 * BLOCK or at + n > size:
            raise ValueError(f'invalid cache block size at {at:#x}')
        if state.left <= 0: raise ValueError(f'cache exceeds decode budget at {at:#x}')
        data = read_at(stream, at, n)
        frame = gen_decode(memoryview(data), min(state.left, BLOCK))
        if data[:1] != b'x' or not isinstance(frame, tuple) or frame[1] != n or not frame[0]:
            raise ValueError(f'invalid cache block at {at:#x}')
        length = len(frame[0])
        if (width == 8 and int.from_bytes(desc[4:], 'little') != length
                or width == 4 and i < count - 1 and length != BLOCK):
            raise ValueError(f'invalid expanded length at {at:#x}')
        state.left -= length
        yield frame[0]
        at += n
    if at != size: raise ValueError('extra cache blocks')


def fields(d, at):
    own, n, a, b = struct.unpack_from('<4I', d, at)
    if not a and not b and own and n: return own, n


def cache_blocks(stream, size, label, found):
    if size < 18: return NotImplemented
    version, count, length = struct.unpack('<3I', read_at(stream, 0, 12))
    width = {13: 4, 28: 8}.get(version)
    if (not width or not 0 < count <= unmarked.FILE_LENGTHS or not 6 <= length <= 2 * BLOCK
            or read_at(stream, 8 + width, 1) != b'x'):
        stream.seek(16)
        return NotImplemented
    return scan_records(size, label, found, lambda state: blocks(stream, size, count, width, state), 16, fields)
