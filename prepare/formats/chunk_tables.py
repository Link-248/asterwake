"""Tables of independently stored or framed pieces. Validate the entire directory before decoding."""
import re
import struct

from decomp import LZ4_FRAME_MAGIC, ZSTD_MAGIC


# Count followed by (stored, expanded) pairs. Locate a short directory in the prefix,
# without turning an arbitrary file into thousands of decompression attempts.
_COUNT = re.compile(rb'(?s)\0(?<=\0\0)(?<!\0\0\0\0)(?=...\0...\0)')
PREFIX = 64 << 10
MAX_BLOCK = 24 << 20


def framed(d, pos, stored):
    return (d[pos:pos + 4] in (ZSTD_MAGIC, LZ4_FRAME_MAGIC) or d[pos:pos + 3] == b'\x1f\x8b\x08'
            or d[pos:pos + 2] in (b'x\x01', b'x\x5e', b'x\x9c', b'x\xda'))


def directory(d, offset, count, stride):
    """Yield the start, stored length and expanded length. FZLC also names the absolute end."""
    start = offset + count * stride
    if not count or start > len(d): raise ValueError('short piece directory')
    for at in range(offset, start, stride):
        stored, raw = struct.unpack_from('<II', d, at)
        if not (0 < stored <= MAX_BLOCK and 0 < raw <= MAX_BLOCK and start + stored <= len(d)):
            raise ValueError(f'invalid piece sizes at {at:#x}')
        if stride == 12 and struct.unpack_from('<I', d, at + 8)[0] != start + stored:
            raise ValueError(f'wrong piece end at {at:#x}')
        yield start, stored, raw
        start += stored
    if start != len(d): raise ValueError(f'piece directory ends at {start:#x} of {len(d):#x}')


def fzlc(d):
    if len(d) < 12: raise ValueError('short FZLC header')
    count, start = struct.unpack_from('<II', d, 4)
    if start != 12 + count * 12: raise ValueError('wrong FZLC data offset')
    for _ in directory(d, 12, count, 12): pass
    return directory(d, 12, count, 12)


def frame_table(d, marker, accepts=framed):
    """One exact table ending at EOF. Each compressed piece must fit the same reader."""
    if len(d) < 20: return None
    left = 4096
    for match in _COUNT.finditer(d, 3, min(PREFIX, len(d))):
        pos = match.end()
        count = struct.unpack_from('<I', d, pos - 4)[0]
        if not 2 <= count <= 4096 or pos + count * 8 >= len(d): continue
        seen = False
        try:
            for at, stored, raw in directory(d, pos, count, 8):
                left -= 1
                if not left: return None
                if stored != raw:
                    if not accepts(d, at, stored): break
                    seen = True
            else:
                if seen or d[pos + count * 8:pos + count * 8 + 4] == marker:
                    return directory(d, pos, count, 8)
        except ValueError: pass
    return None


def plain_run(d, marker):
    """Stored blocks with a length or two equal lengths. Require a shader header and account for every byte."""
    left = 4096
    # Locate the first literal in C and check the length's high byte before
    # unpacking a word. A stored piece cannot exceed 24 MiB.
    starts = re.compile(re.escape(marker[:1]) + rb'(?<=[\0\1].)', re.DOTALL)
    for match in starts.finditer(d, 4, min(PREFIX, len(d))):
        # A split may fall inside the marker itself. Only a short first
        # piece can qualify without all four bytes right here.
        first = struct.unpack_from('<I', d, match.start() - 4)[0]
        n = min(first, len(marker))
        if not n or d[match.start():match.start() + n] != marker[:n]: continue
        for stride in (8, 4):
            pos = match.start() - stride
            pieces = []
            while 0 <= pos < len(d) - stride:
                left -= 1
                if not left: return None
                stored = struct.unpack_from('<I', d, pos)[0]
                if not 1 <= stored <= MAX_BLOCK: break
                if stride == 8 and stored != struct.unpack_from('<I', d, pos + 4)[0]: break
                pieces.append((pos + stride, stored, stored))
                pos += stride + stored
            if pos == len(d) and len(pieces) > 1:
                prefix = bytearray()
                for at, size, _ in pieces:
                    prefix += d[at:at + min(size, len(marker) - len(prefix))]
                    if len(prefix) == len(marker): break
                if prefix == marker: return pieces
    return None
