"""BPAK shader archives store raw LZ4 blocks before a directory of SBC records."""
import os
import struct

import unmarked
from shader_members import Member, checked, read_at, scan_members
from shader_program import NV_STAGES
from shader_records import declared_stage

HEADER = b'BPAK' + struct.pack('<3I', 1, 2, 1)


def contents(stream, size):
    count, length = struct.unpack('<2I', read_at(stream, 16, 8))
    end = size - length
    if not 0 < count <= min(unmarked.FILE_PROGRAMS, length // 30) or end < 24:
        raise ValueError('invalid BPAK directory')
    index = read_at(stream, end, length)
    pos, members = 0, []
    for _ in range(count):
        if pos + 30 > length: raise ValueError('short BPAK entry')
        kind, name = struct.unpack_from('<BI', index, pos)
        pos += 5 + name
        if kind or not name or pos + 24 > length: raise ValueError('invalid BPAK name')
        raw, stored, offset = struct.unpack_from('<2I8xQ', index, pos)
        pos += 24
        if not 16 <= raw <= min(256 * stored, unmarked.STREAM_BYTES):
            raise ValueError('invalid SBC length')
        members.append(Member(24 + offset, stored, raw, 'lz4'))
    if pos != length: raise ValueError('trailing BPAK index bytes')
    return checked(members, 24, end)


def sbc(member, data, where, state):
    kind, own, n = struct.unpack_from('<3I', data)
    if kind >= len(NV_STAGES) or len(data) != 16 + own + n: raise ValueError('invalid SBC record')
    view = memoryview(data)
    yield where, *declared_stage(view[16 + n:], view[16:16 + n], NV_STAGES[kind])


def bpak(stream, size, label, found):
    if size < 16 or read_at(stream, 0, 16) != HEADER: return NotImplemented
    if os.environ.get('DM_SPLIT_NVN') == '2': return
    return scan_members(stream, size, label, found, contents, sbc)
