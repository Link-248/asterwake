"""TAFS v3 resource collections and their multi-part CDRM shader libraries."""
from contextlib import ExitStack
import struct

from romfs import open
from shader_members import Member, decode, read_at, scan_members
from shader_records import stage_at
import unmarked

TAFS = b'TAFS\x03\0\0\0'
MAX_LIBRARY = 16 << 20


def rows(stream, start, count):
    for i in range(0, count, 4096):
        yield from struct.iter_unpack('<4I', read_at(stream, start + 16 * i, 16 * min(count - i, 4096)))


def location(packed, stored, limits):
    part, offset = packed & 15, packed & ~2047
    if packed & 0x7f0 or part >= len(limits) or not 0 < stored <= limits[part] - offset:
        raise ValueError(f'invalid TAFS extent at {packed:#x}')
    return part, offset


def libraries(streams, count):
    """Resolve only local shader references. An archive can have many unrelated resources."""
    limits = [f.seek(0, 2) for f in streams]
    left = unmarked.FILE_SEQUENCES
    if not 0 < count <= min(left, (limits[0] - 52) // 16): raise ValueError('invalid TAFS index size')
    result = {}
    for _, _, n, packed in rows(streams[0], 52, count):
        if n < 32 or packed & 0x7f0: continue
        part, at = location(packed, n, limits)
        head = read_at(streams[part], at, 32)
        version, includes, deps, num = struct.unpack_from('<III12xI', head)
        refs = 32 + num * 20 + includes + deps
        if version != 22 or refs + num * 16 != n: continue
        if num > left: raise ValueError('too many TAFS references')
        left -= num
        for key, address, length, _ in rows(streams[part], at + refs, num):
            if key >> 24 != 9: continue
            pos = location(address, length, limits)
            if length > MAX_LIBRARY or result.setdefault(pos, length) != length:
                raise ValueError(f'inconsistent TAFS library at {address:#x}')
            if len(result) > unmarked.FILE_LENGTHS: raise ValueError('too many TAFS libraries')
    for (part, start), length in sorted(result.items()):
        yield part, start, length


def tiger_jobs(files):
    jobs, used = [], set()
    if not files: return jobs, used
    paths = {rel.lower(): (path, rel) for path, rel in files}
    for name, (path, _) in paths.items():
        if not name.endswith('.000.tiger'): continue
        with ExitStack() as stack:
            stream = stack.enter_context(open(path, 'rb'))
            header = stream.read(52)
            if header[:8] != TAFS or header[20:23] != b'nx-': continue
            parts, count = struct.unpack_from('<II', header, 8)
            if not 1 <= parts <= 16: raise ValueError('invalid TAFS part count')
            items = [paths.get(f'{name[:-10]}.{k:03}.tiger') for k in range(parts)]
            if None in items: raise ValueError(f'missing TAFS volume for {name}')
            streams = [stream] + [stack.enter_context(open(p, 'rb')) for p, _ in items[1:]]
            end = {}
            for part, at, n in libraries(streams, count):
                if at < end.get(part, 0): raise ValueError('overlapping TAFS libraries')
                end[part] = at + n
                jobs.append((*items[part], (TAFS, at, n)))
            if end: used.update(p for p, _ in items)
    return jobs, used


def unpack(stream, m, state):
    head = read_at(stream, m.start, 16)
    count, = struct.unpack_from('<I', head, 8)
    if head[:8] != b'CDRM' + bytes(4) or not 0 < count <= unmarked.FILE_LENGTHS or 16 + 8 * count > m.stored:
        raise ValueError('invalid CDRM header')
    table = read_at(stream, m.start + 16, 8 * count)
    at, size, blocks = 16 + len(table), 0, []
    for descriptor, n in struct.iter_unpack('<II', table):
        at = (at + 15) & ~15
        raw = descriptor >> 8
        method = {1: 'stored', 2: 'zlib'}.get(descriptor & 255)
        if not method or not 0 < raw <= MAX_LIBRARY - size or not 0 < n <= m.stored - at:
            raise ValueError('invalid CDRM block')
        blocks.append(Member(m.start + at, n, raw, method))
        at += n
        size += raw
    if at != m.stored: raise ValueError('inconsistent CDRM extent')
    data = bytearray()
    for block in blocks: data += decode(stream, block, state)
    return data


def records(m, data, label, state):
    if len(data) < 12: raise ValueError('short shader library')
    version, table, size = struct.unpack_from('<III', data)
    if version not in (1, 2) or size + 4 != len(data) or not 0 < table <= min(len(data) - 12, 4 * unmarked.FILE_LENGTHS):
        raise ValueError('invalid shader library')
    if table % (4 if version == 1 else 16): raise ValueError('misaligned shader library table')
    offsets = sorted({p + 4 for p, in struct.iter_unpack('<I', data[12:12 + table]) if p != 0xffffffff})
    for start, end in zip(offsets, offsets[1:] + [len(data)]):
        if not 12 + table <= start <= end - 24 or end > len(data): raise ValueError('invalid library offsets')
        tag, length, code, ctl = struct.unpack_from('<II8xII', data, start)
        own, n = ctl & 0xffff, code >> 16
        header = length - own - n
        if tag != 0xbaadf00d or header < 24 or length > end - start or own < 0x760 or not n:
            raise ValueError(f'invalid library record at {start:#x}')
        record = stage_at(memoryview(data)[start:start + length], header, own, n)
        if not record: raise ValueError(f'inconsistent stage at {start:#x}')
        yield f'{label}+{start:#x}', *record


def tiger(path, rel, job, found):
    _, start, length = job
    with open(path, 'rb') as stream:
        entry = Member(start, length, 0, 'cdrm')
        return scan_members(stream, length, '/' + rel, found, lambda *_: [entry], records, load=unpack)
