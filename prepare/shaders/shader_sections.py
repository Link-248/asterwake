"""NVN control sizes, layout tables and header constraints shared by the loose and indexed readers."""
import os
import struct

from shader_key import CTL_MAGIC, nvn2_ctl
from shader_program import CS_MAGIC, GFX_MAGIC, SPH_STAGE


def control_header_size(version, *, legacy):
    """Bytes needed to read the section lengths. Ignore the other SDK generation even on a cut header."""
    if version not in (1, 0xc9) and not (legacy and version == 0): return 0
    gen = os.environ.get('DM_SPLIT_NVN')
    if gen in ('1', '2') and (version == 0xc9) != (gen == '2'): return 0
    return 0x48 if version == 0xc9 else 0x7f0


def gen_ctl(d, c, *, partial=False, legacy=False):
    """The control section at c, as the generic finder takes one → (its own length, its code area's length), or None. NVN2 (version 0xc9): the code area's length at +0x44
    and its own at +0x30 (0xd8 or 0x108 in BNSH files and in Metroid Prime 4: Beyond's records; 0 in memory and in agl's files, then 0xd8). NVN (version 1, or zero where allowed): +0x704 and +0x20
    (0x840 on SDK 4, 0x880 on SDK 12), and the data GLSLC puts after the section (+0x7e8 / +0x7ec, as snvn_records)"""
    if c + 0x48 > len(d): return None
    ver, = struct.unpack_from('<I', d, c + 4)
    header = control_header_size(ver, legacy=legacy)
    if not header or c + header > len(d): return None
    if ver == 0xc9:
        own, n = struct.unpack_from('<I', d, c + 0x30)[0] or 0xd8, struct.unpack_from('<I', d, c + 0x44)[0]
        if not 0x68 <= own < 0x10000: return None   # at least to the thread group and shared memory (compute_facts)
    else:
        own, n = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
        if not 0x760 <= own < 0x10000: return None
        x, xn = struct.unpack_from('<II', d, c + 0x7e8)
        if xn and own <= x < 0x10000 and xn < 0x10000: own = x + xn
    return (own, n) if 0 < n < 1 << 24 and (partial or c + own <= len(d)) else None


def gen_index(d):
    """Control offset and size, code offset and size, expected stage, in the file's own order.
    None for no index, [] for a recognized but invalid one. Only fixed-size tables at the start of a member.
    No search of gaps, and no candidate data copied here."""
    if len(d) < 16: return [] if d[:4] == b'HBH1' else None
    a, b, x, y = struct.unpack_from('<4I', d)
    if d[4:8] == CTL_MAGIC and x == 1 and 0x760 <= a < 0x10000:   # a length before each NVN section
        info = gen_ctl(d, 4)
        if info and d[4 + info[0]:8 + info[0]] in (GFX_MAGIC, CS_MAGIC): return None   # ordinary adjacent code
        k = 8 + a
        if k > len(d): return []
        n, = struct.unpack_from('<I', d, k - 4)
        return [(4, a, k, n, None)] if k + n == len(d) else []
    if d[:4] == b'HBH1':   # the embedded NXGL offsets are relative to the block
        if len(d) < 0x40: return []
        start, size = struct.unpack_from('<II', d, 0x24)
        if start < 0x40 or size < 32 or start + size > len(d): return []
        magic, version, k, n, c, own = struct.unpack_from('<4s5I', d, start)
        if magic != b'NXGL' or version != 1 or k < 32 or k + n > c or c + own > size: return []
        return [(start + c, own, start + k, n, None)]
    if a == 2 and len(d) >= 24 and 0 < b <= len(d) - 24 and not d[23 + b]:   # GLSLCOBJ: name and two stage records
        first, second = struct.unpack_from('<QQ', d, 8)
        if not (24 + b <= first < second < len(d)): return None
        ranges = []
        for start, end in ((first, second), (second, len(d))):
            k = start + 16
            if k > end: return []
            slot, n, own, c = struct.unpack_from('<4I', d, start)
            if slot > 1 or k + n > c or c + own > end: return []
            ranges.append((c, own, k, n, ('vs', 'ps')[slot]))
        return ranges if ranges[0][-1] != ranges[1][-1] else []
    if a == 16 and d[a:a + 4] == CTL_MAGIC and not nvn2_ctl(d[a:a + 0x48]):   # same four offsets as sead_prim_shaders
        if not a < b < x < y < len(d): return []
        ranges = []
        for c, end, k, stop, st in ((a, b, x, y, 'vs'), (b, x, y, len(d), 'ps')):
            if c + 0x760 > end: return []
            own, n = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
            if c + own > end or k + n > stop: return []
            ranges.append((c, own, k, n, st))
        return ranges
    if 0x760 <= a < 0x10000 and b >= 16 and d[b:b + 4] == CTL_MAGIC:   # loose NVN: size and offset of each
        if y < 16 or max(b + a, y + x) > len(d) or not (b + a <= y or y + x <= b): return []
        return [(b, a, y, x, None)]
    return None


def gen_header(ctl, code, st):
    """Additional checks for indexed and unversioned NVN stages, after gen_stage."""
    c1 = struct.unpack_from('<I', ctl, 0x700)[0]
    if c1 and not 0x80 <= c1 <= len(code): return False
    if st == 'cs': return len(code) > 0x100 and not any(code[0x30:0x100])
    if len(code) < 0x80: return False
    w = struct.unpack_from('<I', code, 0x30)[0]
    return w & 31 == 1 + (st == 'ps') and w >> 5 & 31 == 3 and w >> 10 & 15 in SPH_STAGE
