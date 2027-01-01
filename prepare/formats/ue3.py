"""Unreal Engine 3 package summaries and compressed chunks."""
import struct, zlib
from archive_fields import red
import lzo1x, uepak


UE3_TAG = bytes.fromhex('c1832a9e')
ZLIB, LZO, LZX = 1, 2, 4
HEADER = struct.Struct('<4sIII')
SIZES = struct.Struct('<II')
LZO_END = b'\x11\0\0'


class BlockError(SystemExit):
    """A generic scan of the compressed bytes cannot recover this block's contents."""


def _whole(head):
    # A fully compressed package starts with the chunk itself. Its second word
    # is a block size, with the version and summary inside the compressed data.
    if len(head) < 16: return False
    _, block, stored, raw = HEADER.unpack_from(head)
    if block in (0x8000, 0x10000, 0x20000, 0x40000): return True
    # A smaller block size can look like a version. Require a complete
    # chunk and the first block's corresponding output size in that case.
    return (0 < block < 0x8000 and raw > 0 and 16 + 8 * ((raw + block - 1) // block) + stored == len(head)
            and SIZES.unpack_from(head, 16)[1] == min(raw, block))


def ue3_package(head):
    """UE3 has a positive file version followed by a licensee version. UE4 has a negative legacy version."""
    return head[:4] == UE3_TAG and len(head) >= 6 and (0 < struct.unpack_from('<H', head, 4)[0] < 0x8000 or _whole(head))


def _flags(d, first, raw, stored):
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
    offset = first + stored
    for i in range(1, count):
        _, size, at, length = struct.unpack_from('<IIII', d, row + 16 * i)
        if not size or at != offset or length < 24: return None
        offset += length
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
    if method == ZLIB or flags is None and data and data[0] & 0x8f == 8:
        try:
            z = zlib.decompressobj()
            # Leave room for one maximum DEFLATE match so inflate can stay
            # on its fast path through the last match. Only size bytes pass.
            raw = z.decompress(data, size + 258)
            if z.eof and len(raw) == size and not z.unused_data: return raw
        except zlib.error: pass
        if method == ZLIB: _bad_block(label, flags, data, 'invalid zlib stream or length')
    if method == LZX: _bad_block(label, flags, data, 'unsupported LZX block')
    # A port can assign Oodle a bit of its own. Check the whole stream first.
    if method != LZO and uepak.oodle_stream(data, size):
        if flags is None and data[-3:] == LZO_END and _ambiguous(data, size):
            _bad_block(label, flags, data, 'ambiguous LZO1X and Oodle block')
        return oodle(data, size)
    if method == LZO or flags is None and data[-3:] == LZO_END:
        try: return lzo1x.decompress(data, size)
        except ValueError as e: _bad_block(label, flags, data, e)
    _bad_block(label, flags, data, 'unknown UE3 compression')


def ue3_body(d, label, oodle):
    """Keep the summary at its original offsets. Each chunk has a tag, block size, total stored and
    raw sizes, then a pair of sizes per block. Equal sizes mean stored bytes in every format."""
    first = 0 if _whole(d) else d.find(UE3_TAG, 4)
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
