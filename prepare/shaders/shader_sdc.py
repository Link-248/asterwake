"""SDC shader records. The directory or a dated header describes complete zlib streams."""
import io
import re
import struct

import unmarked
from game_archives import ZIP
from shader_generic import gen_stage
from shader_key import CTL_MAGIC
from shader_members import Member, read_at, scan_members
from shader_sections import gen_ctl, gen_header


def padded(z, info):
    """Stored SDC entries can count trailing zero padding in the on-disk length only."""
    n = info.compress_size - info.file_size
    if info.compress_type or not 0 < n <= 15 or info.flag_bits & 8: return None
    h = read_at(z.fp, info.header_offset, 30)
    fields = struct.unpack_from('<3I2H', h, 14)
    if h[:4] != ZIP or fields[:3] != (info.CRC, info.compress_size, info.file_size):
        raise ValueError('inconsistent SDC local header')
    start = info.header_offset + 30 + fields[3] + fields[4]
    if read_at(z.fp, start + info.file_size, n) != bytes(n): raise ValueError('invalid SDC padding')
    return z.read(info)   # bounds, name and checksum are still checked on the logical file


def directory(stream, size):
    count, total, length = struct.unpack('<3I', read_at(stream, 0, 12))
    if count == 20230112:
        if size != 12 + total: raise ValueError('invalid SDC stream length')
        return [Member(12, total, length, 'zlib')]
    data = size - length
    if not 0 < count <= total <= unmarked.FILE_LENGTHS or data < 16 + 8 * count + 12 * total:
        raise ValueError('invalid SDC index')
    table = read_at(stream, 16, data - 16)
    pos, at, members = 0, data, []
    for _ in range(count):
        stored, n = struct.unpack_from('<II', table, pos)
        if not 0 < n <= total or not 0 < stored <= size - at: raise ValueError('invalid SDC block')
        total -= n
        pos += 8
        raw = 0
        for _ in range(n):
            _, decoded, suffix = struct.unpack_from('<3I', table, pos)
            raw += decoded
            pos += 12 + suffix
        members.append(Member(at, stored, raw, 'zlib'))
        at += stored
    if pos != len(table) or total or at != size: raise ValueError('inconsistent SDC index')
    return members


def records(member, data, label, state):
    end = 0
    for match in re.finditer(CTL_MAGIC, data):
        c = match.start()
        if c < end + 32: continue
        start, own, n, offset = struct.unpack_from('<4Q', data, c - 32)
        if start != 32: continue
        where = f'{label}+{c - 32:#x}'
        k = c + own
        if offset != start + own or own > 0x20000 or k + n > len(data):
            raise ValueError(f'{where}: invalid SDC record extent')
        ctl, code = data[c:k], data[k:k + n]
        sizes = gen_ctl(ctl, 0, legacy=True)
        if not sizes or sizes[1] != n: raise ValueError(f'{where}: inconsistent SDC sizes')
        # Some NVN2 caches use the graphics pipeline's fragment ordinal (4).
        stage = gen_stage(ctl, code, False, pixel_tags=(1, 4))
        if not stage or not ctl[4] and not gen_header(ctl, code, stage):
            raise ValueError(f'{where}: inconsistent SDC stage')
        yield where, stage, ctl, code
        end = k + n
    if not end: raise ValueError('missing SDC shader record')


def sdc(data, label, found, lost):
    first = int.from_bytes(data[:4], 'little')
    if first != 20230112 and not 0 < first <= unmarked.FILE_LENGTHS: return NotImplemented
    return scan_members(io.BytesIO(data), len(data), label, found, directory, records, lost=lost)
