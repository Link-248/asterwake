"""Game Freak archive members and Trinity FlatBuffer indices."""
import struct
from archive_fields import red, unreadable_why
from romfs import open


GFPAK = b'GFLXPACK'

def gfpak_members(d, label, oodle):
    """Game Freak's GFPAK archive (Pokémon Sword: 7,699 '.gfpak' files under bin/archive, 7.9 GB): 'GFLXPACK', u32 version 0x1000, u32 0, u32 file count, u32 folder count,
    u64 offset of the file table, u64 offset of the file hashes (FNV-1a 64 of each path; no names are stored), u64 offset of the folder table pointers. The file table holds
    0x18 bytes per file {u16 level, u16 compression, u32 length, u32 stored length, u32 0, u64 data offset}: compression 0 stored, 1 zlib, 2 LZ4 (one block), 3 Oodle Kraken (pkNX).
    Every entry of Sword's is LZ4; Pokémon Legends: Arceus's are Oodle Kraken, decoded with the game's own decoder as Trinity's packs are (oodle; profile_guess.py build_sources
    has the NSP script set DM_OODLE_HOST for them). Inside: BNTX textures, BNSH shader archives (the models' and effects'), the models and animations. → (#index, data) of each entry"""
    if d[8:12] != b'\0\x10\0\0': red(f'{label}: GFPAK version {d[8:12].hex()}, not 0x1000')
    n, _, files = struct.unpack_from('<IIQ', d, 0x10)
    for i in range(n):
        ct, usz, csz, off = struct.unpack_from('<2xHII4xQ', d, files + 0x18 * i)
        raw = d[off:off + csz]
        if ct == 2:
            import lz4.block
            data = lz4.block.decompress(raw, uncompressed_size=usz)
        elif ct == 1: data = __import__('zlib').decompress(raw)
        elif ct == 0: data = raw
        elif ct == 3: data = oodle(raw, usz)
        else: red(f'{label}: entry {i} has compression {ct}, which this reader does not decode')
        if len(data) != usz: red(f'{label}#{i}: {len(data):#x} bytes, the entry says {usz:#x}')
        yield f'#{i}', data

ONEPACK = b'ONEPACK\0'
def fb_field(d, t, i):
    """FlatBuffers: absolute offset of field i of the table at t, None when the field is absent"""
    vt = t - struct.unpack_from('<i', d, t)[0]
    if vt < 0: raise ValueError('vtable offset outside the table buffer')
    if 4 + 2 * i >= struct.unpack_from('<H', d, vt)[0]: return None
    off = struct.unpack_from('<H', d, vt + 4 + 2 * i)[0]
    return t + off if off else None

def fb_vec(d, t, i):
    """FlatBuffers: (start, count) of the vector in field i"""
    p = fb_field(d, t, i)
    if p is None: return 0, 0
    p += struct.unpack_from('<I', d, p)[0]
    return p + 4, struct.unpack_from('<I', d, p)[0]

def fb_refs(d, t, i):   # the tables / strings a vector of offsets points at
    st, n = fb_vec(d, t, i)
    return [st + 4 * k + struct.unpack_from('<I', d, st + 4 * k)[0] for k in range(n)]

def fb_root(d, at=0): return at + struct.unpack_from('<I', d, at)[0]

def trpfs_packs(p, r, jobs):
    """The packs whose tables name a file in the descriptor, as (offset, name, size). A pack that does not read (Pokémon Legends: Z-A's update copied with 72 MB
    of zeros over 106 French message packs) gets its own unreadable scan result in jobs, and the others are scanned"""
    from romfs import mmap
    with open(p[:-1] + 'd', 'rb') as f: fd = f.read()
    fr = fb_root(fd)
    hashes = struct.unpack_from(f'<{fb_vec(fd, fr, 0)[1]}Q', fd, fb_vec(fd, fr, 0)[0])
    names = [fd[s + 4:s + 4 + struct.unpack_from('<I', fd, s)[0]].decode() for s in fb_refs(fd, fr, 1)]
    pack_of = {h: struct.unpack_from('<Q', fd, fb_field(fd, t, 0))[0] if fb_field(fd, t, 0) is not None else 0 for h, t in zip(hashes, fb_refs(fd, fr, 2))}
    sizes = [struct.unpack_from('<Q', fd, fb_field(fd, t, 0) or len(fd))[0] for t in fb_refs(fd, fr, 3)]
    with open(p, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        index = struct.unpack_from('<Q', d, 8)[0]
        sr = fb_root(d, index); st, n = fb_vec(d, sr, 1)
        packs = []
        for off in sorted(struct.unpack_from(f'<{n}Q', d, st)):
            try:   # a pack is its offset and the descriptor's size, bounded by the file only, as before: the next pack's offset is no bound
                with memoryview(d)[off:] as pack:
                    pr = fb_root(pack); start, count = fb_vec(pack, pr, 0)
                    if not count or count * 8 > len(pack) - start: raise ValueError('missing file hashes')
                    i = pack_of.get(struct.unpack_from('<Q', pack, start)[0])
                    if i is None: raise ValueError('no file the descriptor lists')
                    size = sizes[i]
                    if size > len(pack) or start + count * 8 > size: raise ValueError('pack size or file hashes out of range')
                    packs.append((off, names[i], size))
            except (struct.error, IndexError, ValueError) as e:
                jobs.append((p, r, ('unreadable', unreadable_why(e, f'{r}: pack at {off:#x}'))))
    return packs

def trinity_entries(pack):
    """The file records of one pack, with offsets relative to its start."""
    pr = fb_root(pack); hs, count = fb_vec(pack, pr, 0)
    files = fb_refs(pack, pr, 1)
    if len(files) != count: raise ValueError('file hashes and records differ in count')
    entries = []
    for k, t in enumerate(files):
        c, ln = fb_field(pack, t, 1), fb_field(pack, t, 3)
        comp, n = (struct.unpack_from('<b', pack, c)[0] if c is not None else 0), (struct.unpack_from('<Q', pack, ln)[0] if ln is not None else 0)
        st, sz = fb_vec(pack, t, 4)
        if st + sz > len(pack): raise ValueError('file data outside the pack')
        entries.append((struct.unpack_from('<Q', pack, hs + 8 * k)[0], comp, n, st, sz))
    return entries
