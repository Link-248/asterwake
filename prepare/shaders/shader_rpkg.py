"""RPKG v2 base packages. Material code offsets are relative to each program."""
import struct

import unmarked
from archive_fields import field
from shader_generic import gen_stage
from shader_key import nvn2_ctl
from shader_members import Member, checked, ordinary, read_at, scan_members


def directory(stream, size):
    count, index, metadata = struct.unpack('<3I', read_at(stream, 13, 12))
    base = 25 + index + metadata
    if count > unmarked.FILE_LENGTHS or index != count * 20 or metadata < count * 24 or base > size:
        raise ValueError('invalid RPKG index size')
    entries = read_at(stream, 25, index)
    info = read_at(stream, 25 + index, metadata)
    at, members = 0, []
    for _, start, packed in struct.iter_unpack('<QQI', entries):
        kind, refs, length = field(info, '<4sI4xI8x', at, 'RPKG metadata')
        at += 24 + refs
        if not length and not packed: continue
        members.append(Member(start, packed or length, length, 'lz4' if packed else 'stored', kind))
    if at != metadata: raise ValueError('inconsistent RPKG reference lengths')
    return checked(members, base, size)


def record(program, where):
    code_size, own, pos = field(program, '<3I', 0, where)
    if pos != 144 + code_size or pos + own != len(program) or own < 0x68 or code_size < 4:
        raise ValueError('invalid material program offsets')
    ctl, code = program[pos:], program[144:pos]
    if not nvn2_ctl(ctl) or struct.unpack_from('<I', ctl, 48)[0] != own:
        raise ValueError('invalid material control length')
    stage = gen_stage(ctl, code, True)
    if not stage: raise ValueError('invalid material stage')
    return where, stage, ctl, code


def material(member, data, where, state):
    if member.info != b'ETAM': return ordinary(member, data, where, state)
    base, size = field(data, '<II', 0, where)
    if base < 8 or base + size > len(data): raise ValueError('invalid material range')
    body = memoryview(data)[base:base + size]
    count, table = field(body, '<II', 8, where)
    start = table + count * 80
    if table < 16 or start > size or count > unmarked.FILE_PROGRAMS: raise ValueError('invalid material table range')
    spans = []
    for i in range(count):
        tag, at, n = struct.unpack_from('<I12xII', body, table + i * 80)
        if tag != 0xf0f1f2f3: raise ValueError('invalid material program tag')
        spans.append(Member(at, n, n, 'stored'))
    return [record(bytes(body[m.start:m.start + m.size]), f'{where}@{m.start:#x}') for m in checked(spans, start, size)]


def rpkg(stream, size, label, found):
    if size < 5 or read_at(stream, 4, 1) != b'\x01':
        stream.seek(16)
        return NotImplemented
    return scan_members(stream, size, label, found, directory, material)
