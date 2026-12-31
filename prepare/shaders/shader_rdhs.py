"""NVN2 shader caches. Only the descriptor can distinguish compute code from adjacent metadata."""
import os
import struct
import zlib

import unmarked
from scan_windows import finditer
from shader_generic import GenState, Held, gen_add, gen_ctl, gen_stage, gen_why
from shader_key import CTL_MAGIC, nvn2_ctl
from shader_program import nvn2_ray


def static_start(d, end):
    """Version 8 has an uncounted preamble. Require the control and descriptor to agree on both lengths."""
    for match in finditer(CTL_MAGIC + b'\xc9\0\0\0', d):
        c = match.start()
        if c + 0x48 > end: break
        nc, nk = struct.unpack_from('<I16xI', d, c + 0x30)
        start = c - nk - 0x3c
        if start < 0 or nc < 0x68 or nk < 4: continue
        size, code, ctl = struct.unpack_from('<I8xII', d, start + 8)
        if (code, ctl) == (nk, nc) and c + nc <= start + 12 + size <= end: return start
    raise ValueError('RDHS 8 missing first static record')


def directory(d, version):
    """Return the record range, key length and optional count. A repeated offset identifies v5 material."""
    if version == 8:
        end = len(d) - 32
        if end < 0: raise ValueError('RDHS 8 short footer')
        count, = struct.unpack_from('<I', d, end + 4)
        if not 0 < count <= end // (0x3c + 0x68 + 4): raise ValueError('RDHS 8 invalid static count')
        return static_start(d, end), end, 8, count
    footer = len(d) - (48 if version == 10 else 32)
    if footer < 0: raise ValueError(f'RDHS {version} short footer')
    if version == 5:
        index, = struct.unpack_from('<Q', d, footer + 16)
        if not index or index != struct.unpack_from('<Q', d, footer)[0]:
            count, = struct.unpack_from('<I', d, footer + 4)
            if not 0 < count <= (footer + 4) // (20 + 0x30 + 0x68 + 4): raise ValueError('RDHS 5 invalid static count')
            return 0, footer + 4, 16, count
    else:
        index, = struct.unpack_from('<Q', d, footer + 8)
    if not 0 < index <= footer: raise ValueError(f'RDHS {version} invalid material index {index:#x}')
    return 0, index, 16, None


def inflate(d, at, end, state):
    start = at + 17
    if start > end: raise ValueError('short compressed record header')
    flag, raw, size = struct.unpack_from('<BII', d, at + 8)
    if flag != 1 or not 0 < size <= min(end - start, unmarked.STREAM_BYTES):
        raise ValueError('invalid compression flag or stored length')
    if not 0 < raw <= min(state.left, unmarked.STREAM_BYTES): raise ValueError('record exceeds decode budget')
    state.left -= raw
    decoder = zlib.decompressobj()
    data = decoder.decompress(memoryview(d)[start:start + size], raw + 1)
    if len(data) != raw or not decoder.eof or decoder.unused_data:
        raise ValueError('zlib stream does not match both lengths')
    return data, start + size


def program(d, pos, end, state):
    k = pos + 0x30
    if k > end: raise ValueError('truncated descriptor')
    nk, nc, count = struct.unpack_from('<II28xI', d, pos + 8)
    c = k + nk
    if nk < 4 or not 0x68 <= nc < 0x10000 or c + nc + 3 * count != end:
        raise ValueError('inconsistent code, control or metadata length')
    ctl = d[c:c + nc]
    if not nvn2_ctl(ctl) or struct.unpack_from('<I', ctl, 0x30)[0] != nc or gen_ctl(ctl, 0) != (nc, nk):
        raise ValueError('inconsistent control section')
    code = d[k:c]
    stage = gen_stage(ctl, code, True)
    if not stage and nvn2_ray(ctl):
        state.ray += 1
        return None
    if not stage or gen_why(stage, ctl, code, probe=True): raise ValueError('invalid program')
    return stage, ctl, code


def rdhs(d, label, found):
    if d[-8:-4] == b'RDHS' and d[-4:] in (b'\x05\0\0\0', b'\x0a\0\0\0'): version = d[-4]
    elif d[-16:-8] == b'RDHS\x08\0\0\0': version = 8
    else: return NotImplemented
    if os.environ.get('DM_SPLIT_NVN') == '1': return
    at, end, key, count = directory(d, version)
    state, programs, seen = GenState(len(d), False), Held(), 0
    while at < end:
        where = f'{label}#RDHS{version}@{at:#x}'
        try:
            if version == 5 and count is None:
                data, at = inflate(d, at, end, state)
                item = program(data, 0, len(data), state)
                del data
            else:
                pos = at + key + 4
                if pos > end: raise ValueError('short record header')
                size, = struct.unpack_from('<I', d, pos - 4)
                at = pos + size
                if at > end: raise ValueError('record crosses the index or footer')
                item = program(d, pos, at, state)
        except (ValueError, zlib.error) as e:
            raise ValueError(f'{where}: {e}') from e
        if item: programs.append((where, *item))
        seen += 1
    if count is not None and count != seen: raise ValueError(f'RDHS {version} expected {count} records, read {seen}')
    state.finish(label)
    gen_add(found, programs)
