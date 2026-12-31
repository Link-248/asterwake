"""Koei Tecmo RDB entries and LINKDATA indices."""
import contextlib, struct
from archive_fields import read_window, red
from romfs import mapped_bytes, os, uncache


IDRK, PDRK = b'IDRK0000', b'PDRK0000'
def idrk_entries(d, start=0):
    """Koei Tecmo RDB data files (Hyrule Warriors: Age of Calamity: asset/*.rdb.bin*, asset/data/*.file) are a run of IDRK entries: 'IDRK0000', u64 entry length, u64 stored length, u64 length,
    u32 0, u32 file KTID, u32 type KTID, u32 flags, a few parameter words, and the stored data at the end of the entry. Entries follow each other directly, some after padding (to 64 KB).
    ROMANCE OF THE THREE KINGDOMS 8 REMAKE's RDB (0002/root.rdb and system.rdb, indexed by .rdx) keeps the entries in .fdata files named by KTID, each starting with 'PDRK0000' and u64 0x10
    (its length), and in data/*.file as before; its entries have u32 1 or 0 where Age of Calamity's have 0, and pad to 16 bytes.
    → (start of the stored data, its end, flags, its inflated length) for each entry"""
    o = start
    while o + 0x30 <= len(d):
        if d[o:o + 8] != IDRK:
            o = d.find(IDRK, o)
            if o < 0: return
        esz, csz = struct.unpack_from('<QQ', d, o + 8)
        # the entry holds its 0x30-byte header and its stored data: a shorter length is a damaged file, and one of 0 would be read again without end
        if esz < 0x30 or csz > esz - 0x30: red(f'IDRK entry at {o:#x}: an entry of {esz:#x} bytes with {csz:#x} stored')
        yield o + esz - csz, o + esz, struct.unpack_from('<I', d, o + 0x2c)[0], struct.unpack_from('<Q', d, o + 0x18)[0]
        o += esz

def idrk_windows(f):
    """Keep the archive's offsets, but release its resident pages after a window of complete entries.
    The next header can follow padding and the last entry can extend beyond the window."""
    start, window = 0, read_window()
    while True:
        with mapped_bytes(f) as d:
            size = len(d)
            for a, b, flags, n in idrk_entries(d, start):
                yield d, a, b, flags, n
                if b - start >= window: break
            else: b = size
        if size < window: return
        with contextlib.suppress(OSError): uncache(d, start, min(b, size))
        if b >= size: return
        start = b

def idrk_data(d, a, b, flags, head=None, sink=None):
    """An entry's data. Flag 0x100000 alone = zlib in chunks (Age of Calamity): u32 stored length + a zlib stream each, a zero length ends; the chunks inflate to at most 16 KB.
    Flag 0x400000 = chunks of another form (ROMANCE OF THE THREE KINGDOMS 8 REMAKE): u16 stored length, 8 bytes that the reader does not need, the stream; a zero length ends, and each chunk
    inflates to at most 16 KB (0x4000, which LZ4 is given as the most). The streams are LZ4 blocks when 0x100000 is set too, zlib otherwise: of that game's 51,655 entries, 49,620 have flags
    0x500000, 2,026 have 0x400000 and 9 are stored (0); all of them inflate to the length in their header. Anything else is stored. head: only the first bytes.
    sink: a compressed entry's chunks are written to it (a file) as they inflate, and nothing is returned"""
    import zlib
    new, lz4b = flags & 0x400000, flags & 0x500000 == 0x500000
    if not flags & 0x500000: return d[a:min(b, a + head) if head else b]
    out = []
    while a + 4 <= b:
        if new: cs = struct.unpack_from('<H', d, a)[0]; a += 10
        else: cs = struct.unpack_from('<I', d, a)[0]; a += 4
        if not cs: break
        if lz4b:
            import lz4.block
            r = lz4.block.decompress(d[a:a + cs], uncompressed_size=0x4000)
            if head: return r[:head]
        elif head: return zlib.decompressobj().decompress(d[a:a + min(cs, 1024)], head)
        else: r = zlib.decompress(d[a:a + cs])
        if sink is not None: sink.write(r)
        else: out.append(r)
        a += cs
    return None if sink is not None else b''.join(out)

G2S, SPKG = b'_S2G3000', b'SPKG'

def linkdata_index(path):
    """The index beside a LINKDATA archive, or None: Three Houses' DATA0.bin beside DATA1.bin, Pokemon Pokopia's LI_C0_R.IDX beside LD_C0_R.BIN (247 MB, 12,298 records, 700 GLSLC outputs: the same records and chunks)"""
    name = os.path.basename(path)
    idx = 'DATA0.bin' if name == 'DATA1.bin' else 'LI_' + name[3:-4] + '.IDX' if name.startswith('LD_') and name.endswith('.BIN') else None
    idx = idx and os.path.join(os.path.dirname(path), idx)
    return idx if idx and os.path.exists(idx) else None
