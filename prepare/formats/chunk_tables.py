"""Tables of independently stored or framed pieces. Validate the entire directory before decoding."""
import re
import struct

import piece_lengths
from decomp import LZ4_FRAME_MAGIC, ZSTD_MAGIC


# Count followed by (stored, expanded) pairs. Locate a short directory in the prefix,
# without turning an arbitrary file into thousands of decompression attempts.
_COUNT = re.compile(rb'(?s)\0(?<=\0\0)(?<!\0\0\0\0)(?=...\0...\0)')
PREFIX = 64 << 10
MAX_BLOCK = 24 << 20


def framed(d, pos, stored):
    return (d[pos:pos + 4] in (ZSTD_MAGIC, LZ4_FRAME_MAGIC) or d[pos:pos + 3] == b'\x1f\x8b\x08'
            or d[pos:pos + 2] in (b'x\x01', b'x\x5e', b'x\x9c', b'x\xda'))


def directory(source, offset, count, stride):
    """Yield the start, stored length and expanded length. FZLC also names the absolute end."""
    start = offset + count * stride
    if not count or start > source.size: raise ValueError('short piece directory')
    for at in range(offset, start, stride):
        stored, raw = source.words(at, 8)
        if not (0 < stored <= MAX_BLOCK and 0 < raw <= MAX_BLOCK and start + stored <= source.size):
            raise ValueError(f'invalid piece sizes at {at:#x}')
        if stride == 12 and source.words(at + 8, 4)[0] != start + stored:
            raise ValueError(f'wrong piece end at {at:#x}')
        yield start, stored, raw
        start += stored
    if start != source.size: raise ValueError(f'piece directory ends at {start:#x} of {source.size:#x}')


def fzlc(d):
    if len(d) < 12: raise ValueError('short FZLC header')
    count, start = struct.unpack_from('<II', d, 4)
    if start != 12 + count * 12: raise ValueError('wrong FZLC data offset')
    source = piece_lengths.Source(d)
    for _ in directory(source, 12, count, 12): pass
    return directory(source, 12, count, 12)


def tables(source):
    """Check the arithmetic before inspecting any payload bytes, even if they are far away."""
    d = source.data
    left = 4096
    for match in source.matches(_COUNT, min(PREFIX, len(d))):
        pos = match.end()
        count = struct.unpack_from('<I', d, pos - 4)[0]
        if not 2 <= count <= 4096 or pos + count * 8 >= source.size: continue
        rows = []
        try:
            for row in directory(source, pos, count, 8):
                left -= 1
                if not left: return
                rows.append(row)
        except ValueError: pass
        else: yield rows


def frame_table(source, marker, accepts=framed):
    """One exact table ending at EOF. Each compressed piece must fit the same reader."""
    d = source.data
    for rows in tables(source):
        seen = False
        for at, stored, raw in rows:
            if stored == raw: continue
            if not accepts(d, at, stored): break
            seen = True
        else:
            start = rows[0][0]
            if seen or d[start:start + len(marker)] == marker: return rows
    return None


def plain_run(source, marker):
    """Stored blocks with a length or two equal lengths. Require a shader header and account for every byte."""
    d = source.data
    left = 4096
    # Locate the first literal in C and check the length's high byte before
    # unpacking a word. A stored piece cannot exceed 24 MiB.
    starts = re.compile(re.escape(marker[:1]) + rb'(?<=[\0\1].)', re.DOTALL)
    for match in starts.finditer(d, 4, min(PREFIX, len(d))):
        # A split may fall inside the marker itself. Only a short first
        # piece can qualify without all four bytes right here.
        first = struct.unpack_from('<I', d, match.start() - 4)[0]
        n = min(first, len(marker))
        if not n or source.read(match.start(), n) != marker[:n]: continue
        for stride in (8, 4):
            pos = match.start() - stride
            pieces = []
            while 0 <= pos < source.size - stride:
                left -= 1
                if not left: return None
                sizes = source.words(pos, stride)
                stored = sizes[0]
                if not 1 <= stored <= MAX_BLOCK: break
                if stride == 8 and stored != sizes[1]: break
                pieces.append((pos + stride, stored, stored))
                pos += stride + stored
            if pos == source.size and len(pieces) > 1:
                prefix = bytearray()
                for at, size, _ in pieces:
                    prefix += source.read(at, min(size, len(marker) - len(prefix)))
                    if len(prefix) == len(marker): break
                if prefix == marker: return pieces
    return None
