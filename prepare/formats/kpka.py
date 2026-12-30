"""RE Engine PAK indices, entry blocks and bounded prefix reads."""
import functools, struct
from archive_fields import red
from decomp import zstd_mod
from romfs import open, os


KPKA = b'KPKA'
KPKA_BLOCKS = 0x20         # header feature: a block table follows the entries
KPKA_ENCRYPTED = 8         # header feature: the entry table is encrypted, with a 128-byte key after it
KPKA_IN_BLOCKS = 0x1000000   # entry attribute: the entry's data is in the block table's blocks

def kpka_head(f, path):
    """A PAK's header → (entry count, the block table's place or None), or None when it is no PAK. Header features add tables after the entry table, in this order: 0x10 a u32, 4 nine bytes,
    0x40 (Resident Evil Requiem on the Switch 2, features 0x60) {u32 count, u32, count 16-byte records}, 8 the entry table's key, KPKA_BLOCKS the block table (kpka_blocks). The entries say
    where each file is without the first three, whose meaning is not known (their sizes: Ekey's REE.PAK.Tool and eigeen's ree-pak-rs, which read the PC releases)"""
    h = f.read(16)
    if h[:4] != KPKA: return None
    ver, feat, n = h[4], struct.unpack_from('<H', h, 6)[0], struct.unpack_from('<I', h, 8)[0]
    if ver == 4 and feat & KPKA_ENCRYPTED: red(f'{path}: its PAK entry table is encrypted (features {feat:#x})')
    if ver != 4 or feat & ~(0x54 | KPKA_BLOCKS): red(f'{path}: PAK version {ver}, features {feat:#x}: only version 4 with features 4, 0x10, 0x20 and 0x40 is known')
    at = 16 + 0x30 * n
    if at > os.stat(path).st_size: red(f'{path}: truncated PAK index')
    if not feat & KPKA_BLOCKS: return n, None
    at += 4 * bool(feat & 0x10) + 9 * bool(feat & 4)
    if feat & 0x40: f.seek(at); at += 8 + 16 * struct.unpack('<I', f.read(4))[0]
    return n, at

def kpka_entries(path):
    """Capcom's RE Engine PAK (Monster Hunter Rise: re_chunk_000.pak plus 16 .patch_NNN.pak, 19.6 GB): 'KPKA', u8 version 4, u8 minor version, u16 features, u32 count, u32 fingerprint,
    then count 0x30-byte entries {u64 path hash, u64 offset, u64 stored length, u64 length, u64 attributes, u64 checksum}. Monster Hunter Rise's PAKs are minor version 0 with no feature
    (its path hash is two u32 murmur hashes, lower- then upper-case path); PRAGMATA's (Switch 2) are minor version 2 with feature KPKA_BLOCKS (kpka_blocks).
    Attribute bits 0-3: 0 stored, 1 raw deflate, 2 zstd. → [(path hash, offset, stored length, length, attributes)]"""
    with open(path, 'rb') as f:
        head = kpka_head(f, path)
        if head is None: return None
        f.seek(16); t = f.read(0x30 * head[0])
    return [e[:5] for e in struct.iter_unpack('<Qqqqqq', t)]

@functools.lru_cache(maxsize=8)
def kpka_blocks(path):
    """The block table of a PAK with feature KPKA_BLOCKS (PRAGMATA's re_chunk_000.pak: 51,006 blocks, 3,288 of its 88,582 entries, the Wwise packs and movies), after the entries (kpka_head):
    u32 block length (0x80000), u32 block count, then one u64 per block, its stored length in bits 42-63 and its offset in the file in bits 0-41. A block whose stored length is the block length
    is stored, any other is one zstd frame of a whole block (the last block of an entry is padded). An entry with attribute KPKA_IN_BLOCKS starts at the block its offset field names, and its
    stored length is the sum of its blocks' stored lengths. → (block length, [(offset, stored length)]), or None"""
    with open(path, 'rb') as f:
        head = kpka_head(f, path)
        if head is None or head[1] is None: return None
        f.seek(head[1])
        bl, nb = struct.unpack('<II', f.read(8))
        if not bl or nb * 8 > os.stat(path).st_size - f.tell(): red(f'{path}: invalid PAK blocks')
        return bl, [(b & (1 << 42) - 1, b >> 42) for b in struct.unpack(f'<{nb}Q', f.read(8 * nb))]

def kpka_block_data(d, e, blocks, head=None):
    """An entry with attribute KPKA_IN_BLOCKS: its (still compressed, attribute bits 0-3) bytes, joined from its blocks"""
    bl, bs = blocks; out = bytearray(); want = min(head or e[3], e[3]); i = e[1]
    while len(out) < want:
        if i >= len(bs): red(f'PAK entry {e[0]:016x}: block {i} is past the block table ({len(bs)} blocks)'); return bytes(out)
        off, n = bs[i]
        if not n or off + n > len(d): red(f'PAK block {i} outside file')
        out += kpka_range(d, off, n, 0 if n == bl else 2, want - len(out) if head or n == bl else None)
        i += 1
    return bytes(out[:want])

def kpka_data(d, e, head=None, blocks=None):
    """An entry's data (head: only its first bytes); blocks: kpka_blocks of its PAK, for an entry with attribute KPKA_IN_BLOCKS"""
    _, off, csz, usz, attr = e
    if min(off, csz, usz) < 0: red(f'PAK entry {e[0]:016x}: invalid range')
    if attr & KPKA_IN_BLOCKS:
        if not blocks: return red(f'PAK entry {e[0]:016x}: its data is in blocks, but its PAK has no block table')
        if attr & 0xf: return red(f'PAK entry {e[0]:016x}: compression {attr & 0xf} inside blocks is not known')
        return kpka_block_data(d, e, blocks, head)
    if off + csz > len(d): red(f'PAK entry {e[0]:016x} outside file')
    codec = attr & 0xf
    if codec not in (0, 1, 2): red(f'PAK entry {e[0]:016x}: compression {codec} is not known')
    return kpka_range(d, off, csz, codec, head)

def kpka_range(d, off, csz, codec, head):
    import zlib
    if codec == 0: return d[off:off + (min(csz, head) if head else csz)]
    if head:
        # Texture and audio entries can span many MiB. Stop as soon as we have their signature.
        decoder = zlib.decompressobj(-15) if codec == 1 else zstd_mod().ZstdDecompressor()
        prefix = b''
        for start in range(off, off + csz, 4096):
            chunk = d[start:min(start + 4096, off + csz)]
            while chunk:
                prefix += decoder.decompress(chunk, max_length=head - len(prefix))
                if len(prefix) == head: return prefix
                if not decoder.eof: break
                if codec == 1: return prefix
                # A Zstandard entry can span frames. Match the full read even when the first frame is empty.
                chunk = decoder.unused_data
                decoder = zstd_mod().ZstdDecompressor()
        return prefix
    raw = d[off:off + csz]
    if codec == 1: return zlib.decompressobj(-15).decompress(raw)
    return zstd_mod().decompress(raw)
