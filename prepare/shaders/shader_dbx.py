"""SHADERS libraries have a trailing directory and two sets of uniform records."""
import os
import struct

import unmarked
from scan_errors import Lost
from shader_generic import Held, gen_add
from shader_records import declared_stage

UNIFORM = 127
ENTRY = struct.Struct('<6IBI')


def directory(d):
    if len(d) < 25 or d[8] != 1: raise ValueError('invalid SHADERS header')
    strings, = struct.unpack_from('<I', d, 9)
    pos = 13 + strings
    if not strings or pos + 8 > len(d) or d[pos - 1]: raise ValueError('invalid string table')
    uniforms, = struct.unpack_from('<I', d, pos)
    pos += 4 + uniforms * UNIFORM
    if pos + 8 > len(d): raise ValueError('short uniform table')
    length, = struct.unpack_from('<I', d, pos)
    base, stop = pos + 4, pos + 4 + length
    if stop + 4 > len(d): raise ValueError('short program data')
    count, = struct.unpack_from('<I', d, stop)
    if not 0 < count <= unmarked.FILE_PROGRAMS or stop + 4 + count * ENTRY.size != len(d):
        raise ValueError('invalid entry count')
    refs = []
    for name, entry, start, n, offset, size, kind, _ in ENTRY.iter_unpack(memoryview(d)[stop + 4:]):
        if max(name, entry) >= strings or start + n > uniforms or kind > 1:
            raise ValueError('invalid program reference')
        if offset + size > length or size < 20 + n * UNIFORM:
            raise ValueError(f'invalid program size at {base + offset:#x}')
        refs.append((base + offset, size, n, ('vs', 'ps')[kind]))
    refs.sort()
    last = base
    for at, size, *_ in refs:
        if at < last: raise ValueError(f'programs overlap at {at:#x}')
        last = at + size
    return refs


def program(data, uniforms, expected):
    n, own, count = struct.unpack_from('<3I', data)
    start = 20 + count * UNIFORM
    if count != uniforms or start + n + own != len(data): raise ValueError('inconsistent program layout')
    return declared_stage(data[start + n:], data[start:start + n], expected)


def dbx(d, label, found):
    if d[:8] != b'SHADERS\0': return NotImplemented
    if os.environ.get('DM_SPLIT_NVN') == '2': return
    lost, programs = Lost(), Held()
    left = unmarked.FILE_RECORD_BYTES
    for at, size, n, expected in directory(d):
        where = f'{label}#{at:#x}'
        with lost.part(where):
            if size - n * UNIFORM > left: raise ValueError('programs exceed record budget')
            record = program(memoryview(d)[at:at + size], n, expected)
            # Preserve the loose reader's control offset and single-stage pairing rules.
            control = at + size - len(record[1])
            programs.append((f'{label}#FOUND@{control:#x}', *record))
            left -= size - n * UNIFORM
    gen_add(found, programs)
    return lost.extra()
