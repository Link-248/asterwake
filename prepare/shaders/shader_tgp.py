"""TGP0 directories index members of a shared LZ4 block. Only an NHSHD member identifies variations."""
import os
import struct

import split_config
import unmarked
from lz4_members import lz4_members
from scan_errors import Lost
from shader_generic import GEN_FLOOR, GEN_SPACE, GEN_STREAM, Held, gen_add, gen_stage, gen_why
from shader_key import CTL_MAGIC
from shader_sections import gen_ctl, gen_header
from split_decoder import ForParent


class OtherLayout(ValueError):
    """A directory entry promises consecutive stages. A loose filename alone cannot."""


def directory(d, label, count, total):
    """Paths are labels only. Prove the complete directory before starting the decoder."""
    end, selected = 0, []
    for i in range(count):
        at = 16 + 112 * i
        name = d[at:at + 96].split(b'\0', 1)[0]
        start, size = struct.unpack_from('<II', d, at + 96)
        if not name or start != end or size > total - end:
            raise ValueError(f'TGP0 invalid member at {at:#x}')
        end += size
        if name.lower().endswith(b'.nhshd'):
            if not 0 < size <= unmarked.STREAM_BYTES: raise ValueError(f'TGP0 invalid shader size at {at:#x}')
            path = name.decode('utf-8', 'replace').replace('\\', '/')
            selected.append((start, end, f'{label}#TGP0@{at:#x}/{path}'))
    if end != total: raise ValueError('TGP0 members do not fill the block')
    return selected


def stages(data):
    at = 0
    while at < len(data):
        if data[at:at + 4] != CTL_MAGIC or data[at + 4:at + 8] not in (bytes(4), b'\1\0\0\0'):
            raise OtherLayout(f'NHSHD expected a control section at {at:#x}')
        sizes = gen_ctl(data, at, legacy=True)
        if not sizes: raise ValueError(f'NHSHD invalid control section at {at:#x}')
        own, n = sizes
        start, end = at + own, at + own + n
        if end > len(data): raise ValueError(f'NHSHD short code at {start:#x}')
        ctl, code = bytes(data[at:start]), bytes(data[start:end])
        stage = gen_stage(ctl, code, False)
        if not stage or gen_why(stage, ctl, code, probe=True) or (not ctl[4] and not gen_header(ctl, code, stage)):
            raise ValueError(f'NHSHD invalid program at {at:#x}')
        yield stage, ctl, code
        at = end


def variations(data, label):
    """Each pixel stage shares the one vertex stage. An optional geometry stage keeps its own identity."""
    label = label.replace('#', '%23')   # stage_pairs reserves #var and #BAHS#prog
    programs = list(stages(data))
    if not programs: raise ValueError('NHSHD empty program list')
    first = 2 if len(programs) > 1 and programs[1][0] == 'gs' else 1
    if programs[0][0] != 'vs' or any(st != 'ps' for st, *_ in programs[first:]):
        return [(label, *p) for p in programs]
    out = [(label, *p) for p in programs[:first]]
    for i, p in enumerate(programs[first:]):
        where = f'{label}#var{i}'
        out.extend(((where, *programs[0]), (where, *p)))
    return out


def tgp(d, label, found):
    if d[:4] != b'TGP0':
        if not label.lower().endswith('.nhshd') or os.environ.get('DM_SPLIT_NVN') == '2': return NotImplemented
        if not 0 < len(d) <= unmarked.STREAM_BYTES: return NotImplemented
        try: programs = variations(d, label)
        except OtherLayout: return NotImplemented
        gen_add(found, programs)
        return
    if d[4:8] != b'\3\0\2\0':
        print(f'[RED] {label}: TGP0 prefix without a matching header', flush=True)
        return NotImplemented
    if os.environ.get('DM_SPLIT_NVN') == '2': return
    if len(d) < 16: raise ValueError('TGP0 truncated header')
    count, total = struct.unpack_from('<II', d, 8)
    start = 16 + 112 * count
    if start >= len(d) or not 0 < count <= unmarked.FILE_LENGTHS:
        raise ValueError('TGP0 invalid directory size')
    if not 0 < total <= min(GEN_STREAM, GEN_SPACE * len(d) + GEN_FLOOR):
        raise ValueError('TGP0 block exceeds decode budget')
    if split_config.IN_WORKER and total >= split_config.WORKER_LARGEST: raise ForParent
    ranges = directory(d, label, count, total)
    if not ranges: return
    programs, lost = Held(), Lost()

    def visit(where, data):
        with lost.part(where):
            programs.extend(variations(data, where))

    lz4_members(memoryview(d)[start:], total, ranges, visit, unmarked.current())
    gen_add(found, programs)
    return lost.extra()
