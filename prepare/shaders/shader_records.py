"""Code-first NVN records in consecutive pieces. Retain only an incomplete record or header."""
import re

from scan_errors import Lost
from shader_generic import GenState, Held, gen_add, gen_results, gen_stage, gen_why
from shader_key import CTL_MAGIC
from shader_program import CS_MAGIC, GFX_MAGIC
from shader_sections import gen_ctl, gen_header

CODE = re.compile(b'|'.join(map(re.escape, (GFX_MAGIC, CS_MAGIC))))


def declared_stage(ctl, code, expected):
    """An independent stage field and two exact extents identify an NVN record even without a version."""
    if (ctl[:4] != CTL_MAGIC or ctl[4:8] not in (bytes(4), b'\1\0\0\0')
            or gen_ctl(ctl, 0, legacy=True) != (len(ctl), len(code))):
        raise ValueError('control and record lengths disagree')
    stage = gen_stage(ctl, code, False)
    if not stage or stage != expected or gen_why(stage, ctl, code, probe=True):
        raise ValueError('stage and record disagree')
    return stage, bytes(ctl), bytes(code)


def stage_at(record, header, own, n):
    code, ctl = bytes(record[header:header + n]), bytes(record[header + n:])
    if ctl[:4] != CTL_MAGIC or gen_ctl(ctl, 0, legacy=True) != (own, n): return
    stage = gen_stage(ctl, code, False)
    if stage and (ctl[4] == 1 or gen_header(ctl, code, stage)): return stage, ctl, code


def records(blocks, label, state, header, fields):
    data = bytearray()
    base, need = 0, 0
    for block in blocks:
        data.extend(block)
        if len(data) < need: continue
        pos, need = 0, 0
        while True:
            match = CODE.search(data, pos + header)
            if match is None:
                pos = max(pos, len(data) - header - 3)
                break
            start = match.start() - header
            sizes = fields(data, start)
            if not sizes:
                pos = start + 1
                continue
            own, n = sizes
            total = header + own + n
            where = f'{label}@{base + start:#x}'
            if not 0x7f0 <= own < 0x10000 or not 0 < n < 1 << 24:
                state.short.append(f'{where}: invalid record sizes')
                pos = start + 1
                continue
            if start + total > len(data):
                pos, need = start, total
                break
            record = stage_at(memoryview(data)[start:start + total], header, own, n)
            if record:
                yield where, *record
                pos = start + total
            else:
                state.short.append(f'{where}: inconsistent record')
                pos = start + 1
        base += pos
        del data[:pos]
    if need: state.short.append(f'{label}@{base:#x}: truncated record')


def scan_records(size, label, found, blocks, header, fields):
    lost, programs, state = Lost(), Held(), GenState(size, False)
    with lost.part(label):
        programs += records(blocks(state), label, state, header, fields)
    with lost.part(label):
        result, short = gen_results(state, programs, label)
        gen_add(found, result)
        if short: raise ValueError(short)
    return lost.extra()
