"""32-bit MVGL archives. The older index uses 16-bit tree references and Doboz blocks."""
import struct

import split_config
import unmarked
from mvgl import MVGL, doboz
from romfs import mapped_part, open, os
from scan_windows import map_file
from shader_members import Member, checked, ordinary, read_at, scan_members
from shader_records import declared_stage

NARROW = 'MVGL32'
STAGE = {b'NXVS': 'vs', b'NXFS': 'ps', b'NXPS': 'ps', b'NXCS': 'cs', b'NXGS': 'gs', b'NXHS': 'hs', b'NXDS': 'ds'}


def entries(stream, head):
    if head[:4] != MVGL or len(head) < 20: return []
    trees, names, count, start, size = struct.unpack_from('<HH3I', head, 4)
    if not count or not trees or not names: return []
    strings = trees * 8
    records = strings + names * 64
    consistent = start == 20 + records + 12 * count
    exact = stream.seek(0, 2) == size
    if not consistent and not exact: return []
    if count > trees or not consistent or not exact or start > size:
        raise ValueError('invalid 32-bit MVGL regions')
    index = read_at(stream, 20, start - 20)
    if not any(index[i:i + 4].lower() == b'shad' for i in range(strings, records, 64)): return []
    seen, members = set(), []
    for k in range(trees):
        slot, = struct.unpack_from('<H', index, k * 8 + 2)
        if slot == 0xffff: continue
        if k >= names or slot >= count or slot in seen: raise ValueError('invalid MVGL tree reference')
        seen.add(slot)
        at = strings + 64 * k
        shader = index[at:at + 4].lower() == b'shad'
        offset, raw, stored = struct.unpack_from('<III', index, records + slot * 12)
        if stored > raw or raw and not stored: raise ValueError('invalid MVGL lengths')
        members.append(Member(start + offset, stored, raw, 'stored' if raw == stored else 'doboz', shader))
    if len(seen) != count: raise ValueError('incomplete MVGL tree')
    if not any(m.info for m in members): return []
    return checked(members, start, size)


def ranges(stream, head, path, rel):
    """Split at member boundaries. Keep ordinary stored files visible to the general search."""
    jobs, group, cost = [], [], 0
    for m in entries(stream, head):
        if not m.size or not m.info and m.codec != 'stored': continue
        if group and (cost + m.size > split_config.WORKER_FILE or len(group) >= unmarked.FILE_PROGRAMS):
            jobs.append((path, rel, (NARROW, tuple(group))))
            group, cost = [], 0
        group.append(m)
        cost += m.size
    if group: jobs.append((path, rel, (NARROW, tuple(group))))
    return jobs


def visit(m, data, where, state):
    stage = STAGE.get(data[:4])
    if stage is None: return ordinary(m, data, where, state)
    if os.environ.get('DM_SPLIT_NVN') == '2': return ()
    if len(data) < 28: raise ValueError('short NX shader header')
    length, reserved, c, own, k, n = struct.unpack_from('<6I', data, 4)
    if (length != len(data) or reserved or not 28 <= c < c + own <= length or not 28 <= k < k + n <= length
            or c < k + n and k < c + own): raise ValueError('invalid NX shader ranges')
    view = memoryview(data)
    return [(where, *declared_stage(view[c:c + own], view[k:k + n], stage))]


def narrow(path, rel, group, found):
    def load(stream, m, state):
        if m.codec == 'stored':
            if m.size > unmarked.STREAM_BYTES: return mapped_part(map_file(path), m.start, m.start + m.size)
            return read_at(stream, m.start, m.size)
        if m.size > min(unmarked.STREAM_BYTES, state.left): raise ValueError('Doboz member exceeds decode budget')
        state.left -= m.size
        return doboz(read_at(stream, m.start, m.stored), expected=m.size)

    with open(path, 'rb') as f:
        return scan_members(f, sum(m.stored for m in group), '/' + rel, found, lambda *_: group, visit, load=load)
