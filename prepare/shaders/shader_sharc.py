"""SHARC version 11 stores raw LZMA members between property records and names."""
import struct

import unmarked
from shader_glslc import glslc_layout, glslc_shaders
from shader_members import Member, read_at, scan_members
from shader_pieces import GLSLC


def directory(stream, size):
    header, meta, count, levels = struct.unpack('<4I', read_at(stream, 16, 16))
    at = header + 24 * meta + 32 * count + 20 * levels
    if header < 44 or at > size or max(meta, count) > unmarked.FILE_LENGTHS:
        raise ValueError('invalid SHARC table bounds')
    for n, props in struct.iter_unpack('<IH18x', read_at(stream, header, 24 * meta)):
        at += n + 5 * props
    table = read_at(stream, header + 24 * meta, 32 * count)
    entries, left = [], unmarked.FILE_LENGTHS
    for stored, props, records, names in struct.iter_unpack('<III16xI', table):
        if stored <= 5: raise ValueError(f'short SHARC member at {at:#x}')
        entries.append(Member(at, stored, 0, 'lzma'))
        at += stored + 5 * props + 16 * records
        left -= names
        if left < 0 or at > size: raise ValueError('invalid SHARC side records')
        for _ in range(names):
            at += 2 + read_at(stream, at, 2)[1]
    if at > size: raise ValueError('truncated SHARC directory')
    return entries


def expand(stream, member, state):
    import lzma

    packed = read_at(stream, member.start, member.stored)
    prop, window = struct.unpack_from('<BI', packed)
    limit = min(unmarked.STREAM_BYTES, state.left)
    if prop >= 225 or not 0 < window <= unmarked.STREAM_BYTES or limit < 104:
        raise ValueError('invalid SHARC properties or exhausted decode budget')
    options = dict(id=lzma.FILTER_LZMA1, dict_size=window, lc=prop % 9, lp=prop // 9 % 5, pb=prop // 45)
    decoder = lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=[options])
    try: data = decoder.decompress(memoryview(packed)[5:], max_length=limit + 1)
    except lzma.LZMAError:
        state.left -= limit
        raise
    state.left -= len(data)
    # A missing end marker is common. Require exactly the size of one compiler output.
    if (not 104 <= len(data) <= limit or data[:4] != GLSLC or decoder.unused_data
            or glslc_layout(data, 0)[0] != len(data)):
        raise ValueError('incomplete SHARC shader output')
    return data


def shader(member, data, where, state):
    return glslc_shaders(data, where)


def sharc(stream, size, label, found):
    if size < 8 or read_at(stream, 4, 4) != b'\x0b\0\0\0':
        stream.seek(16)
        return NotImplemented
    return scan_members(stream, size, label, found, directory, shader, load=expand)
