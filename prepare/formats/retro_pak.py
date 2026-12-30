"""Retro Studios form headers and material chunks."""
import struct, zlib
from decomp import ZSTD_MAGIC, zstd_mod


RFRM, SNVN = b'RFRM', b'SNVN'
def rfrm_order(d, o):   # the byte order of the RFRM form or chunk at o, from its u64 length at +4: big-endian in Tropical Freeze (the Wii U engine), little-endian in Metroid Prime
    # Remastered; the reading that is a length is the small one (the other has the length's low bytes at the top)
    return '<' if struct.unpack_from('<Q', d, o + 4)[0] < struct.unpack_from('>Q', d, o + 4)[0] else '>'

def rfrm_chunk(d, o):   # a Retro Studios RFRM chunk at o: fourcc, u64 data length, u32 version, u32 version; its data follows at +0x18. → (fourcc, data start, data end, byte order)
    e = rfrm_order(d, o)
    return d[o:o + 4], o + 0x18, o + 0x18 + struct.unpack_from(e + 'Q', d, o + 4)[0], e

def mtrl_form(r):
    """What snvn_shaders reads of a pack's MTRL resource r. A zlib stream after the 0x20-byte header: what it inflates to, as before (Metroid Prime Remastered's starts with
    its EXPT chunk; the SNVN chunk is found by a search). A zstd frame (Metroid Prime 4: Beyond): the MTRL form after its EXPT chunk, so that its NVN2 chunk is walked too;
    read as it was stored, the frame's literal bytes 'SNVN' were taken for a chunk. Anything else: r as it is"""
    body = r[0x20:]
    if body[:1] == b'\x78': return zlib.decompress(body)
    if body[:4] != ZSTD_MAGIC: return r
    body = zstd_mod().decompress(body)
    return body[rfrm_chunk(body, 0)[2]:] if body[:4] == b'EXPT' else body
