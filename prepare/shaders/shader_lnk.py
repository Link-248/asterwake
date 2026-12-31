"""LNK tables refer to stored members or a sequence of aligned 16 KiB pieces."""
import struct

import unmarked
from shader_generic import Held, gen_buffer, gen_stage
from shader_members import Member, checked, decode, read_at, scan_members
from shader_pieces import ProgramTail
from shader_sections import gen_ctl

BLOCK = 1 << 14


def directory(stream, size):
    count, total, align = struct.unpack('<3Q', read_at(stream, 8, 24))
    if (size != total or not 0 < count <= unmarked.FILE_LENGTHS or not 16 <= align <= 1 << 20
            or align & (align - 1) or total % align or 32 + count * 32 > size):
        raise ValueError('invalid LNK header')
    members = []
    for start, n, stored, flags in struct.iter_unpack('<4Q', read_at(stream, 32, count * 32)):
        if not stored and not n: continue
        if start % align: raise ValueError(f'unaligned member at {start:#x}')
        members.append(Member(start, stored, n, {0: 'stored', 1: 'chunks'}.get(flags)))
    return checked(members, 32 + count * 32, total)


def blocks(stream, member, state):
    at, end, left = member.start, member.start + member.stored, member.size
    if member.codec == 'stored':
        yield decode(stream, member, state)
        return
    if member.codec != 'chunks' or not left: raise ValueError('invalid LNK member')
    while at < end and left:
        raw = min(BLOCK, left)
        if at + 4 > end: raise ValueError('short LNK chunk header')
        tag = int.from_bytes(read_at(stream, at, 4), 'little')
        n = tag & 0x7fff
        stop = (at + 4 + n + 15) & ~15
        if tag >> 16 or not n or stop > end: raise ValueError(f'invalid LNK span at {at:#x}')
        codec = 'zlib' if tag & 0x8000 else 'stored'
        yield decode(stream, Member(at + 4, n, raw, codec), state)
        at, left = stop, left - raw
    if at != end or left: raise ValueError('inconsistent LNK lengths')


def scan_blocks(member, pieces, where, state):
    tail, programs = ProgramTail(gen_ctl, gen_stage), Held()
    for i, piece in enumerate(pieces):
        for data, origin in tail.feed(piece, f'{where}.{i}'):
            programs += gen_buffer(data, origin, state, 1)
    for data, origin in tail.finish(state.short): programs += gen_buffer(data, origin, state, 1)
    return programs


def lnk(stream, size, label, found):
    if size < 8 or read_at(stream, 4, 4) != bytes(4):
        stream.seek(16)
        return NotImplemented
    return scan_members(stream, size, label, found, directory, scan_blocks, load=blocks)
