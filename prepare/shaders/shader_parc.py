"""Version 2 PARC shader tables and their SLLZ v1 members."""
import struct

import unmarked
from shader_members import Member, checked, decode, ordinary, read_at, scan_members

EXTENSIONS = (b'.cso', b'.fxo', b'.pso', b'.vso')


def directory(stream, size):
    header = read_at(stream, 0, 32)
    order = ('<', '>')[header[5]]
    version, _, dirs, first, count, table = struct.unpack_from(order + '6I', header, 8)
    names = 32 + 64 * dirs
    start = table + 32 * count
    if (version != 0x20001 or names + 64 * count > first or first + 32 * dirs > table
            or start > size or count > unmarked.FILE_LENGTHS):
        raise ValueError('invalid PARC directory')
    strings = read_at(stream, names, count * 64)
    entries = read_at(stream, table, count * 32)
    members = []
    for i, (flags, raw, stored, low, high) in enumerate(struct.iter_unpack(order + '4I4xI8x', entries)):
        name = strings[i * 64:i * 64 + 64].partition(b'\0')[0].lower()
        if not stored and not raw: continue
        codec = 'sllz' if flags >> 31 else 'stored'
        members.append(Member(low | ((high & 15) << 32), stored, raw, codec, name))
    return [m for m in checked(members, start, size) if m.info.endswith(EXTENSIONS)]


def sllz(data, size):
    if len(data) < 17 or data[:4] != b'SLLZ' or data[4] > 1 or data[5] != 1:
        raise ValueError('invalid SLLZ header')
    fields = struct.unpack_from(('<', '>')[data[4]] + 'HII', data, 6)
    if fields != (16, size, len(data)) or size > (len(data) - 16) * 9:
        raise ValueError('invalid SLLZ lengths')
    out = bytearray()
    flags, mask, pos = data[16], 128, 17
    while len(out) < size:
        copy = flags & mask
        mask >>= 1
        if not mask:   # A new flag byte goes before the previous group's final token.
            if pos >= len(data): raise ValueError('missing SLLZ flags')
            flags, mask, pos = data[pos], 128, pos + 1
        if pos + bool(copy) >= len(data): raise ValueError('short SLLZ token')
        if copy:
            word, = struct.unpack_from('<H', data, pos)
            distance, n = 1 + (word >> 4), 3 + (word & 15)
            if distance > len(out) or len(out) + n > size: raise ValueError('invalid SLLZ copy')
            for _ in range(n): out.append(out[-distance])
            pos += 2
        else:
            out.append(data[pos])
            pos += 1
    if pos != len(data): raise ValueError('trailing SLLZ bytes')
    return bytes(out)


def expand(stream, member, state):
    if member.codec == 'stored': return decode(stream, member, state)
    if not 0 < member.size <= min(state.left, unmarked.STREAM_BYTES): raise ValueError('SLLZ exceeds decode budget')
    state.left -= member.size
    return sllz(read_at(stream, member.start, member.stored), member.size)


def parc(stream, size, label, found):
    if size < 6 or read_at(stream, 4, 2) not in (b'\2\0', b'\2\1'): return NotImplemented
    return scan_members(stream, size, label, found, directory, ordinary, load=expand)
