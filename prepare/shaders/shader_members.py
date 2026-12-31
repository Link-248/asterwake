"""Read indexed members individually with one decode budget for a file."""
from typing import NamedTuple

import unmarked
from decomp import lz4_block
from scan_errors import Lost
from shader_generic import GenState, Held, gen_add, gen_buffer, gen_decode, gen_results


class Member(NamedTuple):
    start: int
    stored: int
    size: int
    codec: str
    info: object = None


def read_at(stream, start, n):
    if not 0 <= n <= unmarked.STREAM_BYTES: raise ValueError('member exceeds input budget')
    stream.seek(start)
    data = stream.read(n)
    if len(data) != n: raise ValueError(f'short read at {start:#x}')
    return data


def checked(members, start, end):
    members.sort(key=lambda entry: entry.start)
    for m in members:
        if m.start < start or m.start + m.stored > end: raise ValueError(f'invalid member at {m.start:#x}')
        start = m.start + m.stored
    return members


def decode(stream, m, state):
    if not 0 < m.size <= min(unmarked.STREAM_BYTES, state.left): raise ValueError('member exceeds decode budget')
    state.left -= m.size
    data = read_at(stream, m.start, m.stored)
    if m.codec == 'stored' and m.size == len(data): return data
    if m.codec == 'lz4':
        raw = lz4_block(data, m.size)
        if raw is not None: return raw
    if m.codec == 'zlib' and data[:1] == b'x':
        frame = gen_decode(memoryview(data), m.size)
        if isinstance(frame, tuple) and len(frame[0]) == m.size and frame[1] == m.stored: return frame[0]
    raise ValueError(f'invalid {m.codec} member')


def scan_members(stream, size, label, found, reader, visit, *, load=decode, lost=None):
    """Check the whole directory first. One damaged member costs only itself."""
    if lost is None: lost = Lost()
    programs = Held()
    state = GenState(size, False)
    with lost.part(label):
        members = reader(stream, size)
        for m in members:
            where = f'{label}#{m.start:#x}'
            with lost.part(where):
                data = load(stream, m, state)
                programs += visit(m, data, where, state)
                del data
        result, short = gen_results(state, programs, label)
        gen_add(found, result)
        if short: raise ValueError(short)
    return lost.extra()


def indexed_stream(reader):
    """Adapt a decoded member iterator shared by file and executable scans."""
    def scan(stream, size, label, found):
        if label.endswith('/main'): return NotImplemented  # executable data can contain multiple archives
        state, programs, lost = GenState(size, False), Held(), Lost()
        with lost.part(label):
            for data, where in reader(lambda at, n: read_at(stream, at, n), size, label, state):
                with lost.part(where): programs += gen_buffer(data, where, state, 1)
                del data
            result, short = gen_results(state, programs, label)
            gen_add(found, result)
            if short: raise ValueError(short)
        return lost.extra()
    return scan


def ordinary(m, data, where, state):
    return gen_buffer(data, where, state, 1)
