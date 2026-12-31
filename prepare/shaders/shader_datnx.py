"""DATNX directories. Hashes follow the records, with no names to filter by."""
import struct

import lzham
import split_config
import unmarked
from romfs import mapped_bytes, mapped_part, open, os
from shader_members import Member, checked, ordinary, read_at, scan_members

DATNX = b'DATNX'
LZHAM = 0x04040404


def directory(stream, size):
    if size < 24: return None
    start, length = struct.unpack('<QQ', read_at(stream, 0, 16))
    if not 16 <= start <= size - 8: return None
    version, count = struct.unpack('<iI', read_at(stream, start, 8))
    if version != -1: return None
    if start + length > size or length != 8 + 28 * count or count > unmarked.FILE_LENGTHS:
        raise ValueError('invalid DATNX index extent')
    table = read_at(stream, start + 8, count * 24)
    members = []
    for at, marker, packed, raw, kind in struct.iter_unpack('<QIIII', table):
        if marker != 0x12345678 or kind not in (0, LZHAM) or not kind and raw != packed:
            raise ValueError(f'invalid DATNX entry at {at:#x}')
        if not packed and not raw and at <= size: continue
        if not packed or at < start + length and at + packed > start:
            raise ValueError(f'invalid DATNX range at {at:#x}')
        members.append(Member(at, packed, raw, 'lzham' if kind else 'stored'))
    return checked(members, 16, size)


def load(stream, entry, state):
    if entry.codec == 'stored':
        if entry.stored > unmarked.STREAM_BYTES:
            data = mapped_bytes(stream, split_limit=split_config.WORKER_FILE)
            return mapped_part(data, entry.start, entry.start + entry.stored)
        return read_at(stream, entry.start, entry.stored)
    if entry.size > min(unmarked.STREAM_BYTES, state.left): raise ValueError('LZHAM member exceeds decode budget')
    state.left -= entry.size
    return lzham.decompress(read_at(stream, entry.start, entry.stored), entry.size)


def datnx(stream, size, label, found):
    members = directory(stream, size)
    if members is None:
        stream.seek(16)
        return NotImplemented
    return scan_members(stream, size, label, found, lambda *_: members, ordinary, load=load)


def groups(members, limit):
    group, work = [], 0
    for entry in members:
        n = max(entry.size, entry.stored)
        if group and work + n > limit:
            yield tuple(group)
            group, work = [], 0
        group.append(entry)
        work += n
    if group: yield tuple(group)


def datnx_jobs(files):
    jobs, taken = [], set()
    for path, rel in files:
        size = os.path.getsize(path)
        if size < split_config.WORKER_FILE: continue
        try:
            with open(path, 'rb') as f: members = directory(f, size)
        except ValueError:
            continue  # let the ordinary file reader report a bad index
        if members is None: continue
        for group in groups(members, unmarked.STREAM_BYTES):
            jobs.append((path, rel, (DATNX, group)))
        taken.add(path)
    return jobs, taken


def datnx_range(path, rel, group, found):
    with open(path, 'rb') as f:
        return scan_members(f, sum(m.stored for m in group), '/' + rel, found, lambda *_: group, ordinary, load=load)
