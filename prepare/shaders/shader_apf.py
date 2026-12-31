"""APF version 7. Amended entries may follow the directory."""
import struct

import unmarked
from shader_members import Member, checked, ordinary, read_at, scan_members


def checksum(data):
    value = 0x811c9dc5
    for byte in data: value = (value ^ byte) * 0x1000193 & 0xffffffff
    return value


def directory(stream, size):
    header = read_at(stream, 0, 60)
    version, start, count, length, digest = struct.unpack_from('<5I', header, 4)
    if version != 7 or checksum(header[:56]) != struct.unpack_from('<I', header, 56)[0]:
        raise ValueError('invalid APF header')
    end = start + length
    if start < 60 or end > size or count > min(length // 21, unmarked.FILE_LENGTHS):
        raise ValueError('invalid APF directory range')
    table = read_at(stream, start, length)
    if checksum(table) != digest: raise ValueError('incorrect APF directory checksum')
    members, at = [], 0
    for _ in range(count):
        stop = table.find(b'\0', at)
        if stop < 0 or stop + 21 > length: raise ValueError('truncated APF directory')
        pos, raw, stored, expected, _, method = struct.unpack_from('<4I2H', table, stop + 1)
        at = stop + 21
        if not raw and not stored: continue
        if pos < end and pos + stored > start: raise ValueError('APF member overlaps directory')
        codec = {0: 'stored', 1: 'zlib', 5: 'lz4'}.get(method, f'APF codec {method}')
        members.append(Member(pos, stored, raw, codec, expected))
    if at != length: raise ValueError('extra APF directory data')
    # Preserve the loose scan's priority for stored programs over indexed compressed ones.
    return sorted(checked(members, 60, size), key=lambda m: m.codec != 'stored')


def asset(member, data, where, state):
    programs = ordinary(member, data, where, state)
    if programs and checksum(data) != member.info: raise ValueError('incorrect APF asset checksum')
    return programs


def apf(stream, size, label, found):
    return scan_members(stream, size, label, found, directory, asset)
