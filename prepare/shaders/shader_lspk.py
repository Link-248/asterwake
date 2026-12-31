"""Version 13 LSPK file tables and the BSHD stage directory inside a material."""
import struct

import unmarked
from decomp import lz4_block
from shader_generic import gen_decode
from shader_glslc import glslc_layout, glslc_shaders
from shader_members import Member, checked, ordinary, read_at, scan_members
from shader_pieces import GLSLC


def directory(stream, size, footer):
    version, at, length, parts, flags = struct.unpack_from('<IIIHB', footer)
    if version != 13 or parts != 1 or flags & 4 or length < 5 or at + length != size - 40:
        raise ValueError('invalid or unsupported LSPK directory')
    raw = read_at(stream, at, length)
    count = struct.unpack_from('<I', raw)[0]
    if not 0 < count <= unmarked.FILE_LENGTHS: raise ValueError('invalid LSPK file count')
    table = lz4_block(memoryview(raw)[4:], count * 280)
    if table is None: raise ValueError('invalid LSPK table block')
    entries = []
    for pos in range(0, len(table), 280):
        name = table[pos:pos + 256].partition(b'\0')[0]
        start, n, size, part, codec = struct.unpack_from('<5I', table, pos + 256)
        if part: raise ValueError('invalid LSPK volume')
        if not n and not size: continue
        codec &= 15
        method = {0: 'stored', 1: 'zlib', 2: 'lz4'}.get(codec, f'LSPK method {codec}')
        entries.append(Member(start, n, size if codec else n, method, name.lower().endswith(b'.bshd')))
    return checked(entries, 0, at)


def sections(blob, state):
    if len(blob) < 4: raise ValueError('short BSHD header')
    word = int.from_bytes(blob[:4], 'big')
    size = word & 0x7fffffff
    if not 6 <= size <= min(state.left, unmarked.STREAM_BYTES): raise ValueError('invalid BSHD size')
    if word >> 31:
        state.left -= size
        frame = gen_decode(memoryview(blob)[4:], size)
        if blob[4:5] != b'x' or not isinstance(frame, tuple) or frame[1] != len(blob) - 4:
            raise ValueError('invalid BSHD stream')
        data = frame[0]
    else: data = blob[4:]
    if len(data) != size or data[:5] != b'\xff\xff\xff\xff\x01': raise ValueError('invalid BSHD header')
    count = data[5]
    if not count or 6 + 9 * count > size: raise ValueError('invalid BSHD stage count')
    spans = []
    for i in range(count):
        tag, at, n = struct.unpack_from('<BII', data, 6 + i * 9)
        if not n: raise ValueError('empty BSHD stage')
        spans.append(Member(at, n, n, 'stored', tag))
    for m in checked(spans, 6 + 9 * count, size):
        yield m.info, data[m.start:m.start + m.size]


def material(member, data, where, state):
    if not member.info: return ordinary(member, data, where, state)
    programs = {}
    for tag, d in sections(data, state):
        if not d.startswith(GLSLC): continue
        stage = {1: 'vs', 3: 'ps', 4: 'cs'}.get(tag)
        if tag in programs or not stage or glslc_layout(d, 0)[0] != len(d): raise ValueError('invalid BSHD section')
        records = glslc_shaders(d, where)
        if len(records) != 1 or records[0][1] != stage: raise ValueError('BSHD stage mismatch')
        programs[tag] = (where + '#var', *records[0][1:])
    return programs.values()


def lspk(stream, size, label, found):
    if size < 40: return NotImplemented
    footer = read_at(stream, size - 40, 40)
    if footer[-8:] != b'(\0\0\0LSPK' or footer[:4] != b'\x0d\0\0\0' or footer[12:14] != b'\1\0' or footer[14] & 4:
        stream.seek(16)
        return NotImplemented
    return scan_members(stream, size, label, found, lambda f, n: directory(f, n, footer), material)
