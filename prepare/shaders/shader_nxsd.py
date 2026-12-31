"""NXSD v1 stores a permutation of control and code offsets in each descriptor table."""
import os
import struct

import unmarked
from scan_errors import Lost
from shader_generic import GenState
from shader_key import CTL_MAGIC
from shader_pools import emit
from shader_sections import gen_ctl

STRIDE = 0x880


def directory(d):
    version, size, base, _, count, controls, codes = struct.unpack_from('<7I', d, 4)
    table, start, end = struct.unpack_from('<3Q', d, 40)
    if (version != 0x100 or size != len(d) or base != end or not 0 < count <= unmarked.FILE_PROGRAMS
            or controls != count * STRIDE or controls + codes > unmarked.FILE_RECORD_BYTES
            or table < 64 or table + count * 24 != start or start + controls != end or end + codes != size):
        raise ValueError('invalid NXSD regions')
    used, refs = set(), []
    for i in range(count):
        c, k = struct.unpack_from('<I4xI', d, table + 24 * i)
        if c in used or c % STRIDE or c >= controls or d[start + c:start + c + 4] != CTL_MAGIC:
            raise ValueError(f'NXSD control {i} is missing or repeated')
        used.add(c)
        sizes = gen_ctl(d, start + c, legacy=True)
        if not sizes or sizes[0] != STRIDE: raise ValueError(f'invalid NXSD control {i}')
        refs.append((start + c, end + k, *sizes, i, None))
    cursor = end
    for k, n in sorted((r[1], r[3]) for r in refs):
        if k != cursor: raise ValueError('NXSD code ranges overlap or leave a gap')
        cursor += n
    if cursor != size: raise ValueError('invalid NXSD code extent')
    return refs


def nxsd(d, label, found):
    if os.environ.get('DM_SPLIT_NVN') == '2': return
    if len(d) < 64: raise ValueError('short NXSD header')
    version, size, base = struct.unpack_from('<3I', d, 4)
    end, = struct.unpack_from('<Q', d, 56)
    if not (version == 0x100 and size == len(d) or 64 <= base == end <= len(d)):
        raise ValueError('invalid NXSD prefix')
    # These pools are separate even if the index is corrupt. Never pair across their boundary.
    lost = Lost()
    with lost.part(label):
        refs = directory(d)
        codes = {k: bytes(d[k:k + n]) for _, k, _, n, *_ in refs}
        emit(d, refs, codes, label, found, GenState(len(d), False))
    return lost.extra()
