"""Self-relative program tables with a separate, possibly chunked code pool."""
import struct

from decomp import ZSTD_MAGIC, frame_size
from scan_errors import Lost
from shader_generic import GenState, Held, gen_add, gen_decode, gen_results, gen_stage, gen_why
from shader_key import CTL_MAGIC
from shader_sections import gen_ctl, gen_header
import unmarked

MAGIC = struct.pack('<I', 0x1cecf981)


def word(d, at):
    return struct.unpack_from('<I', d, at)[0]


def block(d, pos, state):
    size = word(d, pos)
    if not 8 < size <= len(d) - pos or d[pos + 4:pos + 8] != ZSTD_MAGIC: raise ValueError('invalid pool extent')
    frame = memoryview(d)[pos + 4:pos + size]
    raw = frame_size(frame)
    if not raw or raw > min(unmarked.STREAM_BYTES, state.left): raise ValueError('invalid pool frame size')
    return pos + size, frame, raw


def decode(frame, raw, state):
    state.left -= raw
    result = gen_decode(frame, raw)
    if not isinstance(result, tuple) or len(result[0]) != raw or result[1] != len(frame):
        raise ValueError('invalid pool frame')
    return result[0]


def prefixed_frames(d):
    """A stored length includes its own word and leads to another length and frame."""
    if d[4:8] != ZSTD_MAGIC: return False
    after = word(d, 0)
    return 8 < after < len(d) - 8 and d[after + 4:after + 8] == ZSTD_MAGIC


def identify(d, state):
    """The header names the exact trailing code length. Require a frame boundary between the pools."""
    if d[:4] == MAGIC:
        if len(d) < 64: raise ValueError('short pool header')
        if not (0 < word(d, 4) <= len(d) - 64 or 64 <= pointer(d, 40) < pointer(d, 44) < len(d)):
            raise ValueError('invalid pool prefix')
        return 0, memoryview(d)
    if not prefixed_frames(d): return
    try:
        pos, frame, size = block(d, 0, state)
        first = decode(frame, size, state)
    except ValueError: return
    if first[:4] != MAGIC or len(first) < 8: return
    return pos, first


def pools(d, state, pos, first):
    if not pos:
        at = len(d) - word(first, 4)
        if not 64 <= at < len(d): raise ValueError('invalid code pool size')
        return first[:at], (first[at:],)
    total, frames = len(first), []
    while pos < len(d):
        if pos + 8 > len(d) or len(frames) >= unmarked.FILE_LENGTHS: raise ValueError('invalid pool chunk count')
        pos, frame, size = block(d, pos, state)
        total += size
        if total - len(first) > state.left: raise ValueError('pool exceeds decode budget')
        frames.append((frame, size))
    at = total - word(first, 4)
    if not 64 <= at <= unmarked.FILE_RECORD_BYTES or at >= total: raise ValueError('invalid metadata size')
    main = bytearray(first)
    for i, (frame, size) in enumerate(frames):
        if len(main) == at:
            return main, (decode(f, n, state) for f, n in frames[i:])
        if len(main) + size > at: break
        main += decode(frame, size, state)
    raise ValueError('pool sizes disagree with frame boundaries')


def pointer(data, at):
    return at + struct.unpack_from('<i', data, at)[0]


def references(data):
    start, compute = pointer(data, 40), pointer(data, 44)
    if not 64 <= start <= compute - 4 <= len(data) - 8: raise ValueError('invalid program table offsets')
    graphs, kernels = word(data, start), word(data, compute)
    floor = compute + 4 + 128 * kernels
    if start + 4 + 128 * graphs > compute or floor > len(data) or graphs + kernels > unmarked.FILE_PROGRAMS:
        raise ValueError('invalid program table size')
    for i in range(graphs + kernels):
        cs = i >= graphs
        entry = compute + 4 + 128 * (i - graphs) if cs else start + 4 + 128 * i
        count = 1 if cs else word(data, entry)
        if count > 5: raise ValueError('invalid graphics stage count')
        for j in range(count):
            field = entry + (0 if cs else 4 + 8 * j)
            c, k = pointer(data, field + 4), word(data, field)
            if c < floor or data[c:c + 4] != CTL_MAGIC: raise ValueError('invalid control pointer')
            sizes = gen_ctl(data, c, legacy=True)
            if not sizes or k + sizes[1] > word(data, 4): raise ValueError('stage outside shader pools')
            yield c, k, *sizes, i, cs


def distinct(ranges):
    end = 0
    for start, n in sorted(set(ranges)):
        if start < end: raise ValueError('overlapping shader sections')
        yield start, n
        end = start + n


def read_codes(blocks, ranges):
    """Read each code range once, even when several programs share it."""
    codes, at, data = {}, 0, b''
    source = iter(blocks)
    for start, size in ranges:
        pieces, pos = [], start
        while pos < start + size:
            while pos >= at + len(data):
                at += len(data)
                data = next(source)
            n = min(at + len(data), start + size) - pos
            pieces.append(data[pos - at:pos - at + n])
            pos += n
        codes[start] = b''.join(pieces)
    for _ in source: pass  # verify any unreferenced trailing frames
    return codes


def shader_pools(d, label, found):
    state = GenState(len(d), False)
    start = identify(d, state)
    if start is None: return NotImplemented
    # No stage straddles the join. The last control may appear to fit the first code by chance.
    lost = Lost()
    with lost.part(label):
        main, blocks = pools(d, state, *start)
        read_pool(main, blocks, label, found, state)
    return lost.extra()


def read_pool(main, blocks, label, found, state):
    refs = list(references(main))
    if len(refs) > unmarked.FILE_PROGRAMS: raise ValueError('too many shader sections')
    total = sum(n for _, n in distinct((c, own) for c, _, own, *_ in refs))
    spans = list(distinct((k, n) for _, k, _, n, *_ in refs))
    total += sum(n for _, n in spans)
    if total > unmarked.FILE_RECORD_BYTES: raise ValueError('shader pools exceed record budget')
    codes = read_codes(blocks, spans)
    emit(main, refs, codes, label, found, state)


def emit(main, refs, codes, label, found, state):
    """Publish in descriptor order. An untyped reference promises neither a compute stage nor a pair."""
    programs = Held()
    for c, k, own, _, i, cs in refs:
        where = label + (f'#stage{i}' if cs is None else f'#cs{i}' if cs else f'#var{i}')
        ctl, code = bytes(main[c:c + own]), codes[k]
        stage = gen_stage(ctl, code, cs is True)
        if (not stage or cs is not None and (stage == 'cs') != cs or gen_why(stage, ctl, code, probe=True)
                or not ctl[4] and not gen_header(ctl, code, stage)):
            state.short.append(f'{where}: inconsistent pool stage')
            continue
        programs.append((where, stage, ctl, code))
    result, short = gen_results(state, programs, label)
    gen_add(found, result)
    if short: raise ValueError(short)
