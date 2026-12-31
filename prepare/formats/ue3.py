"""Unreal Engine 3 package chunks."""
import struct, zlib
from archive_fields import red, span


UE3_TAG = bytes.fromhex('c1832a9e')   # an Unreal package's tag; Unreal Engine 3 has a positive file version after it (u16, Batman: Arkham Knight 0x360), Unreal Engine 4 a negative legacy version (i32)
def ue3_package(head): return head[:4] == UE3_TAG and len(head) >= 6 and 0 < struct.unpack_from('<H', head, 4)[0] < 0x8000

def ue3_body(d, label, oodle):
    """An Unreal Engine 3 package with its compressed chunks decoded: the summary, then chunks, each {tag, u32 block size, u32 compressed and raw size of the chunk, then per block a u32
    compressed and raw size} and the blocks (Batman: Arkham Knight: blocks of 0x20000 bytes, Oodle Mermaid, 8C 0A; a block stored whole has its two sizes equal). Zlib blocks are inflated here,
    the others go to the game's own decoder (oodle). A package without chunks is returned as it is"""
    i = d.find(UE3_TAG, 4)
    if i < 0: return d
    out = [d[:i]]
    while i < len(d):
        if d[i:i + 4] != UE3_TAG or i + 16 > len(d): red(f'{label}: no compressed chunk at {i:#x} (the chunks do not run to the end of the package)')
        bs, cs, us = struct.unpack_from('<III', d, i + 4)
        if not bs: red(f'{label}: chunk at {i:#x} has block size 0')
        nb = (us + bs - 1) // bs; o = i + 16 + 8 * nb
        for k in range(nb):
            c, u = struct.unpack_from('<II', d, i + 16 + 8 * k)
            blk = span(d, o, c, f'{label} chunk at {i:#x} block {k}')
            out.append(blk if c == u else zlib.decompress(blk) if blk[:1] == b'\x78' else oodle(blk, u)); o += c
        i = o
    return b''.join(out)
