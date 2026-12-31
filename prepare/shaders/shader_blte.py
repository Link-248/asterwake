"""BLTE blocks around a SHAD stream. The kind byte and block digests are outside each piece."""
import hashlib
import struct

import unmarked
from scan_errors import Lost
from shader_generic import gen_decode
from shader_members import read_at
from shader_records import scan_records


def blocks(stream, start, table, state):
    at = start
    header = bytearray()
    total = sum(raw for _, raw, _ in table)
    for n, raw, digest in table:
        if not 1 < n <= unmarked.STREAM_BYTES or not 0 < raw <= min(state.left, unmarked.STREAM_BYTES):
            raise ValueError(f'invalid BLTE block lengths at {at:#x}')
        block = read_at(stream, at, n)
        if digest != bytes(16) and digest != hashlib.md5(block, usedforsecurity=False).digest():
            raise ValueError(f'incorrect BLTE block checksum at {at:#x}')
        if block[:1] == b'N' and n == raw + 1:
            data = block[1:]
        elif block[:2] == b'Zx':
            frame = gen_decode(memoryview(block)[1:], raw)
            if not isinstance(frame, tuple) or frame[1] != n - 1 or len(frame[0]) != raw:
                raise ValueError(f'invalid BLTE compressed block at {at:#x}')
            data = frame[0]
        else: raise ValueError(f'unsupported BLTE block at {at:#x}')
        state.left -= raw
        at += n
        if len(header) < 28:
            take = min(28 - len(header), raw)
            header.extend(data[:take])
            if len(header) < 28: continue
            if header[:8] != b'SHADSHAD' or struct.unpack_from('<III', header, 16) != (28, 28, total):
                raise ValueError('invalid SHAD record bounds')
            data = data[take:]
        yield data
    if len(header) < 28: raise ValueError('incomplete SHAD header')


def fields(d, at):
    tag, own, span, n, kind = struct.unpack_from('<5I', d, at)
    if tag == 5 and kind == 4 and span == n + 12: return own, n


def blte(stream, size, label, found):
    if size < 12: return NotImplemented
    start, flags = struct.unpack('>II', read_at(stream, 4, 8))
    count = flags & 0xffffff
    if flags >> 24 != 15 or not start or start + 5 > size or read_at(stream, start, 5) != b'NSHAD':
        stream.seek(16)
        return NotImplemented
    lost = Lost()
    with lost.part(label):
        if not 0 < count <= unmarked.FILE_LENGTHS or start != 12 + 24 * count:
            raise ValueError('invalid BLTE index length')
        table = list(struct.iter_unpack('>II16s', read_at(stream, 12, start - 12)))
        if start + sum(n for n, _, _ in table) != size or table[0][0] < 5:
            raise ValueError('invalid BLTE block ranges')
        return scan_records(size, label, found, lambda state: blocks(stream, start, table, state), 20, fields)
    return lost.extra()
