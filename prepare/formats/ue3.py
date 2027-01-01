"""Unreal Engine 3 package summaries and compressed chunks."""
import struct, zlib
from archive_fields import red
from decomp import oodle_stream
import lzo1x


UE3_TAG = bytes.fromhex('c1832a9e')
ZLIB, LZO, LZX = 1, 2, 4
HEADER = struct.Struct('<4sIII')
ROW = struct.Struct('<IIII')
SIZES = struct.Struct('<II')
LZO_END = b'\x11\0\0'


class BlockError(SystemExit):
    """A generic scan of the compressed bytes cannot recover this block's contents."""


def _whole(head, length=None):
    # A fully compressed package starts with the chunk itself. Its second word
    # is a block size, with the version and summary inside the compressed data.
    if len(head) < 16: return False
    _, block, stored, raw = HEADER.unpack_from(head)
    if block in (0x8000, 0x10000, 0x20000, 0x40000): return True
    # A smaller block size can look like a version. Require a complete
    # chunk and the first block's corresponding output size in that case.
    return (0 < block < 0x8000 and raw > 0 and 16 + 8 * ((raw + block - 1) // block) + stored == (length or len(head))
            and SIZES.unpack_from(head, 16)[1] == min(raw, block))


def ue3_package(head):
    """UE3 has a positive file version followed by a licensee version. UE4 has a negative legacy version."""
    return head[:4] == UE3_TAG and len(head) >= 6 and (0 < struct.unpack_from('<H', head, 4)[0] < 0x8000 or _whole(head))


def _first(d, length=None):
    return 0 if _whole(d, length) else d.find(UE3_TAG, 4)


def _flags(d, first, raw, stored, read=None):
    """CompressionFlags precedes TArray<FCompressedChunk>. The folder string, generations and
    licensee fields before it vary. Find the array by the first chunk's own sizes and position.
    Each row gives the raw offset and length, then the on-disk offset and length including headers."""
    if first < 32 or first > 0xffffffff or stored > 0xffffffff: return None
    key = struct.pack('<III', raw, first, stored)
    pos = d.find(key, 20, first)
    if pos < 0 or d.find(key, pos + 1, first) >= 0: return None
    flags, count = SIZES.unpack_from(d, pos - 12)
    row = pos - 4
    if not count or count > (first - row) // 16: return None
    offset, at, end = first + stored, row + 16, row + 16 * count
    while at < end:
        rows = read(at, min(4096, end - at)) if read else memoryview(d)[at:end]
        if not rows: return None
        for _, size, start, length in ROW.iter_unpack(rows):
            if not size or start != offset or length < 24: return None
            offset += length
        at += len(rows)
    return flags


def _bad_block(label, flags, data, why):
    value = 'unknown' if flags is None else f'{flags:#x}'
    raise BlockError(f'[RED] {label}: {why}, flags {value}, first 16 bytes {data[:16].hex(" ")}')


def _method(flags):
    return flags & 15 if flags is not None else None   # higher bits include compression preferences


def _ambiguous(data, size):
    # Even an Oodle header (8c 0a) can be a literal count and a literal.
    # Without a directory only a failed LZO1X parse rules it out.
    if lzo1x.decoder() is None: return True
    try: lzo1x.decompress(data, size)
    except ValueError: return False
    return True


def _decode(data, size, flags, method, label, oodle):
    if method == LZX: _bad_block(label, flags, data, 'unsupported LZX block')
    why = 'unknown UE3 compression'
    if method == ZLIB or flags is None and data and data[0] & 0x8f == 8:
        try:
            z = zlib.decompressobj()
            # Leave room for one maximum DEFLATE match so inflate can stay
            # on its fast path through the last match. Only size bytes pass.
            raw = z.decompress(data, size + 258)
            if z.eof and len(raw) == size and not z.unused_data: return raw
        except zlib.error: pass
        if method == ZLIB: why = 'invalid zlib stream or length'
    if method == LZO:
        try: return lzo1x.decompress(data, size)
        except ValueError as e: why = e
    # A port can give Oodle a bit of its own, or keep the flag of the format Oodle replaced. Check the whole stream first.
    if oodle_stream(data, size):
        if flags is None and data[-3:] == LZO_END and _ambiguous(data, size):
            _bad_block(label, flags, data, 'ambiguous LZO1X and Oodle block')
        return oodle(data, size)
    if flags is None and data[-3:] == LZO_END:
        try: return lzo1x.decompress(data, size)
        except ValueError as e: why = e
    _bad_block(label, flags, data, why)


def ue3_body(d, label, oodle):
    """Keep the summary at its original offsets. Each chunk has a tag, block size, total stored and
    raw sizes, then a pair of sizes per block. Equal sizes mean stored bytes in every format."""
    first = _first(d)
    if first < 0: return d
    i = first
    view = memoryview(d)
    out = [view[:i]]
    while i < len(d):
        if i + 16 > len(d) or (header := HEADER.unpack_from(d, i))[0] != UE3_TAG:
            red(f'{label}: no compressed chunk at {i:#x} (the chunks do not run to the end of the package)')
        _, bs, cs, us = header
        if not bs: red(f'{label}: chunk at {i:#x} has block size 0')
        nb = (us + bs - 1) // bs
        pos = i + 16 + 8 * nb
        end = pos + cs
        if end > len(d): red(f'{label}: truncated UE3 chunk at {i:#x}')
        if i == first:
            flags = _flags(d, first, us, end - i)
            method = _method(flags)
        for c, u in SIZES.iter_unpack(view[i + 16:pos]):
            if u != (bs if us >= bs else us) or c > end - pos: red(f'{label}: invalid block sizes in chunk at {i:#x}')
            block = view[pos:pos + c]
            out.append(block if c == u else _decode(block, u, flags, method, label, oodle))
            pos += c
            us -= u
        if pos != end: red(f'{label}: wrong compressed size in UE3 chunk at {i:#x}')
        i = end
    return b''.join(out)


def _oodle_block(read, pos, stored, raw, flags):
    def frame(offset):
        return read(pos + offset, min(5, stored - offset)) if offset < stored else b''

    if not oodle_stream(frame, raw, stored=stored): return False
    if flags is not None and _method(flags) != LZO: return True
    tail = read(pos + stored - 3, 3)
    if not tail: return False
    return tail != LZO_END or not _ambiguous(read(pos, stored), raw)


def _long_directory(head, length):
    # A large chunk array can push the first tag past the survey prefix.
    # For PKG_StoreCompressed after the folder FString, look for two adjacent
    # entries pointing outside it. _flags checks them against the real chunk.
    folder, = struct.unpack_from('<i', head, 12)
    pos = 16 + (folder if folder >= 0 else -2 * folder)
    if pos + 4 > len(head) or not struct.unpack_from('<I', head, pos)[0] & 0x02000000: return -1
    for p in range(pos + 4, len(head) - 31):
        count, _, raw, first, size, _, _, second = struct.unpack_from('<8I', head, p)
        if (count >= 2 and raw and size >= 24 and len(head) - 3 <= first and p + 4 + 16 * count <= first
                and first + size == second and second + 24 <= length):
            return first
    return -1


def oodle_package(stream):
    """The survey takes the first compressed block, skipping stored bytes by their sizes.
    Read only headers except when the same block could also be a complete LZO1X stream."""
    head = stream.read(16)
    if not ue3_package(head): return False
    head += stream.read(0x1000 - len(head))
    length = len(head) if len(head) < 0x1000 else stream.seek(0, 2)
    first = _first(head, length)
    if first < 0 and length > len(head): first = _long_directory(head, length)
    if first < 0: return False

    def read(at, n):
        if at + n <= len(head): return head[at:at + n]
        stream.seek(at)
        data = stream.read(n)
        return data if len(data) == n else b''

    i = first
    flags = None
    while header := read(i, 16):
        tag, bs, cs, us = HEADER.unpack(header)
        if tag != UE3_TAG or not bs or not us: return False
        blocks = (us + bs - 1) // bs
        pos = i + 16 + 8 * blocks
        end = pos + cs
        if end > length: return False
        if i == first:
            flags = _flags(head, i, us, end - i, read)
            if i + 4 > len(head) and flags is None: return False
            if _method(flags) == LZX: return False
        for k in range(blocks):
            row = read(i + 16 + 8 * k, 8)
            if not row: return False
            c, u = SIZES.unpack(row)
            if u != min(bs, us) or c > end - pos: return False
            if c != u: return _oodle_block(read, pos, c, u, flags)
            pos += c
            us -= u
        if pos != end: return False
        i = end
    return False
