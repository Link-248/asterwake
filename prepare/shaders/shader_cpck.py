"""CPCK v10. Each compressed entry has a fresh 4 KiB LZSS window."""
import struct

import unmarked
from shader_members import Member, checked, decode, ordinary, read_at, scan_members


def expand(data, size):
    window = bytearray(b' ' * 4096)
    cursor, pos = 4096 - 18, 0
    out = bytearray()
    while len(out) < size:
        if pos == len(data): raise ValueError('short CPCK flags')
        flags = data[pos]
        pos += 1
        for bit in range(8):
            if len(out) == size: break
            if pos >= len(data): raise ValueError('short CPCK token')
            value = data[pos]
            pos += 1
            if flags & (1 << bit):
                window[cursor] = value
                out.append(value)
                cursor = (cursor + 1) & 4095
                continue
            if pos == len(data): raise ValueError('short CPCK reference')
            source, count = value + ((data[pos] & 240) << 4), 3 + (data[pos] & 15)
            pos += 1
            if len(out) + count > size: raise ValueError('long CPCK reference')
            for i in range(count):
                window[cursor] = window[(source + i) & 4095]
                out.append(window[cursor])
                cursor = (cursor + 1) & 4095
    if pos != len(data): raise ValueError('trailing CPCK bytes')
    return bytes(out)


def load(stream, m, state):
    if m.codec == 'stored': return decode(stream, m, state)
    if m.stored <= 4: raise ValueError('short CPCK entry')
    size, = struct.unpack('<I', read_at(stream, m.start, 4))
    if not 0 < size <= min(unmarked.STREAM_BYTES, state.left): raise ValueError('CPCK exceeds decode budget')
    state.left -= size
    return expand(read_at(stream, m.start + 4, m.stored - 4), size)


def directory(stream, size):
    count, table = struct.unpack('<II', read_at(stream, 8, 8))
    if count > unmarked.FILE_LENGTHS or table < 16: raise ValueError('invalid CPCK directory')
    members = []
    for _, field, start in struct.iter_unpack('<3I', read_at(stream, table, count * 12)):
        n = field & 0xffffff
        members.append(Member(start, n, n, 'lzss' if field >> 31 else 'stored'))
    return checked(members, 16, table)


def cpck(stream, size, label, found, *, lost=None):
    if size < 16: return NotImplemented
    version, count, table = struct.unpack('<3I', read_at(stream, 4, 12))
    if version != 10 or table + count * 12 != size: return NotImplemented   # also used for the lookup data
    return scan_members(stream, size, label, found, directory, ordinary, load=load, lost=lost)
