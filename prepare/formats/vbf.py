"""Virtuos SRYK archives (FFX/X-2 Switch): two MD5 tables, 32-byte file records, names and 64 KB zlib/raw blocks.
Read members through romfs.open so archives inside a RomFS image need no extraction. Missing/shared entries have offset UINT64_MAX.
"""
import struct
import zlib
from romfs import open
from decomp import lz4_block


def entries(path):
    with open(path, 'rb') as f:
        head = f.read(16)
        if len(head) != 16 or head[:4] != b'SRYK': raise ValueError('not a VBF archive')
        hlen, count = struct.unpack_from('<IQ', head, 4)
        if not 16 + count * 64 + 4 <= hlen <= 256 << 20: raise ValueError('invalid VBF header length')
        head += f.read(hlen - 16)
    if len(head) != hlen: raise ValueError('truncated VBF header')
    strings = 16 + count * 64
    slen = struct.unpack_from('<I', head, strings)[0]
    blocks = strings + slen
    if slen < 4 or blocks > hlen: raise ValueError('invalid VBF string table')
    out = []
    for i in range(count):
        bi, _, size, offset, name = struct.unpack_from('<IIQQQ', head, 16 + count * 32 + i * 32)
        if offset == 0xffffffffffffffff: continue
        start = strings + 4 + name
        if not strings + 4 <= start < blocks: raise ValueError('invalid VBF name offset')
        end = head.find(b'\0', start, blocks)
        if end < 0: raise ValueError('unterminated VBF name')
        n = (size + 65535) // 65536
        if blocks + (bi + n) * 2 > hlen or offset < hlen: raise ValueError('invalid VBF block range')
        lengths = struct.unpack_from(f'<{n}H', head, blocks + bi * 2)
        out.append((head[start:end].decode('utf-8'), size, offset, lengths))
    return out


def read(f, entry, *, allow_lz4=False):
    """A member of a Virtuos SRYK archive (an entry of vbf.entries): its 64 KB blocks, each stored as it is when its stored length is the block's length, else compressed. FINAL FANTASY X/X-2's
    compressed blocks are zlib streams, read exactly as vbf.read reads them (a stream that ends, nothing left unread, the block's length); FINAL FANTASY XII THE ZODIAC AGE's (FFXII_TZA.vbf,
    the same layout) are raw LZ4 blocks, on which vbf.read stopped with zlib's 'incorrect header check' and the archive's shaders were left out. A block zlib does not read whole is taken as
    LZ4 when it is one down to its last byte and exactly the block's length (lz4_block), and is invalid otherwise (ValueError). zlib is asked first, so every block vbf.read reads comes out
    as it did (FFX/X-2's tables stay as they are); only the blocks it refused are tried as LZ4"""
    name, size, offset, lengths = entry
    f.seek(offset); chunks = []
    for length in lengths:
        n = min(65536, size); length = length or 65536
        data = f.read(length)
        if len(data) != length: raise ValueError(f'{name}: truncated VBF block')
        if length != n:
            block = None
            try:
                dec = zlib.decompressobj(); block = dec.decompress(data, n + 1)
                if not dec.eof or dec.unconsumed_tail:
                    if not allow_lz4: raise ValueError(f'{name}: invalid VBF compressed block')
                    block = None
                elif allow_lz4 and len(block) != n: block = None
            except zlib.error:
                if not allow_lz4: raise
            if block is None: block = lz4_block(data, n)
            if block is None: raise ValueError(f'{name}: invalid VBF compressed block (neither a zlib stream nor an LZ4 block of {n} bytes)')
            data = block
        if len(data) != n: raise ValueError(f'{name}: VBF block size mismatch')
        chunks.append(data); size -= n
    return b''.join(chunks)
