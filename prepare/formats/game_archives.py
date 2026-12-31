"""Member indices and reads on open files and seekable archives."""
import struct, zlib
from archive_fields import red
from decomp import zstd_mod
from romfs import open, os


#   · VFS3 (Level-5, Ni no Kuni II): GLSLC outputs in the zstd members (.vfxo / .pfxo / .gfxo / .cfxo) of its archives, see vfs3_members; NNDXDHSC (Level-5, Inazuma Eleven: Victory Road): one
#       stage per object, in its CPK members under data/nx/shader/, see nndx_shader

#   · bnd2 (Criterion's Bundle 2, Need for Speed: Hot Pursuit Remastered): whole GLSLC outputs in the zlib resources of SHADERS.BNDL, see bnd2_resources and bnd2_shaders

#   · Heaps (Dead Cells): whole GLSLC outputs in base64 after the GLSL of the engine's shader cache (shaders.cache.nx), inside its PAK archive, see heaps_pak_files and heaps_shaders

#   · igArchive (Vicarious Visions' Alchemy, Crash Team Racing Nitro-Fueled): whole GLSLC outputs in the shader .igz files of its .pak archives (LZMA in 0x8000-byte blocks), see iga_entries and iga_shaders

VFS3 = b'VFS3\x10\0\0\0\x01\0\0\0'   # Level-5's VFS3 archive, version 16, generation 1 (Ni no Kuni II's data/preload_zstd.vfs)
VFS3_STAGES = {'.vfxo': 'vs', '.pfxo': 'ps', '.gfxo': 'gs', '.cfxo': 'cs'}   # its shader members, one GLSLC output each, the stage by the extension

def vfs3_members(f, label):
    """(name, bytes) of each shader member (VFS3_STAGES) of a Level-5 VFS3 archive, using the file ID to look up each name. The index holds the
    12-byte header, u32 folder count and 28 bytes per folder, u32 file count and 40 bytes per file {u64 payload offset, u64 stored length, u64 length, u32, u32 file ID, u32 parent folder,
    i16 codec (3 = zstd), i16 dictionary (-1 none)}, then three u64 offsets: the chunk lists, the zstd dictionaries and the names. Payload offsets are relative to the end of the index aligned
    to 16. A compressed member is stored as zstd blocks without their frame (its chunk list: one i32 per block, the stored length, negative for a raw block), so its frame is rebuilt here around
    them, with the archive's dictionary when it names one. Every range, count and length is checked: a damaged archive is red, never a short read"""
    import io
    def take(stream, n):
        if n > 16 << 20: red(f'{label}: oversized VFS3 table or shader')
        b = stream.read(n)
        if len(b) != n: red(f'{label}: truncated VFS3 table or shader')
        return b
    def u32(stream): return int.from_bytes(take(stream, 4), 'little')
    def strings(stream, count):
        if u32(stream) != count: red(f'{label}: VFS3 string count mismatch')
        for _ in range(count): yield take(stream, u32(stream)).decode('utf-8')

    size = f.seek(0, 2); f.seek(0)
    if take(f, 12) != VFS3: red(f'{label}: unsupported VFS3 header')
    nd = u32(f); f.seek(16 + 28 * nd)
    nf = u32(f); records = take(f, 40 * nf)
    chunks, dictionaries, names = struct.unpack('<3Q', take(f, 24))
    base = (f.tell() + 15) & ~15
    if not base <= chunks <= dictionaries <= names <= size: red(f'{label}: invalid VFS3 index ranges')
    f.seek(names); strings_io = io.BytesIO(take(f, size - names))
    files = list(strings(strings_io, nf))
    for _ in strings(strings_io, nd): pass
    if strings_io.tell() != size - names: red(f'{label}: trailing VFS3 names')

    f.seek(chunks); table = io.BytesIO(take(f, dictionaries - chunks))
    if u32(table) != dictionaries - chunks - 4: red(f'{label}: invalid VFS3 chunk table size')
    blocks = []
    for _ in range(nf):
        n = u32(table)
        if n % 4: red(f'{label}: invalid VFS3 chunk list length')
        blocks.append(take(table, n))
    if table.tell() != dictionaries - chunks: red(f'{label}: trailing VFS3 chunk lists')
    table = io.BytesIO(take(f, names - dictionaries))
    count, n = struct.unpack('<II', take(table, 8))
    if n != names - dictionaries - 8: red(f'{label}: invalid VFS3 dictionary table size')
    z = zstd_mod()
    dicts = [z.ZstdDict(take(table, u32(table))) for _ in range(count)]
    if table.tell() != names - dictionaries: red(f'{label}: trailing VFS3 dictionaries')

    seen = set()
    for off, stored, raw, _, fid, parent, codec, did in struct.iter_unpack('<QQQIIIhh', records):
        if fid >= nf or fid in seen or parent >= nd or codec != 3 or not -1 <= did < count: red(f'{label}: invalid VFS3 member metadata')
        seen.add(fid)
        if base + off + stored > chunks: red(f'{label}: invalid VFS3 member range')
        name = files[fid]
        if os.path.splitext(name)[1].lower() not in VFS3_STAGES: continue
        if raw > 16 << 20: red(f'{label}/{name}: oversized VFS3 shader')
        f.seek(base + off); data = take(f, stored)
        if stored != raw:
            frame = bytearray(b'\x28\xb5\x2f\xfd\x00\x88'); pos = 0   # a zstd frame header: no content size, no checksum, a 128 MB window
            for (block,) in struct.iter_unpack('<i', blocks[fid]):
                n = abs(block)
                if not 0 < n <= 131072 or pos + n > stored: red(f'{label}/{name}: invalid VFS3 block range')
                frame.extend(((n << 3) | (4 if block > 0 else 0)).to_bytes(3, 'little')); frame.extend(data[pos:pos + n]); pos += n   # a block header: its length, compressed (2) or raw (0)
            if pos != stored: red(f'{label}/{name}: VFS3 block sizes do not cover member')
            frame.extend(b'\x01\0\0')   # the last block: raw, empty
            dec = z.ZstdDecompressor(zstd_dict=dicts[did] if did >= 0 else None)
            data = dec.decompress(frame, raw + 1)
            if not dec.eof or len(data) != raw: red(f'{label}/{name}: VFS3 decompressed size mismatch')
        yield name, data

PKZL, PGDAT = b'pkzl', b'DAT\0'

def pkz_entries(path):
    """A PlatinumGames PKZ archive (Bayonetta 3: 72 in the RomFS root, 14 GB): 'pkzl', u32 version 0x20000, u64 archive length, u32 file count, u32 entry table offset (0x20), u32 name table length,
    u32 alignment (0x1000); then one 0x20-byte entry per file {u32 name offset, u32 compression name offset (both into the name table right after the entries), u64 length, u64 offset,
    u64 stored length}. ASTRAL CHAIN's version 0x10000 uses the same layout (82 archives, 8,556 ZStandard entries); its last header word is zero instead of the v2 alignment.
    The compression is named per entry: 'OodleKraken' (main+0xcbdf80 maps it to 0xc9 and reads it through Oodle's streaming decoder), 'ZStandard' (0x65) or 'None'.
    → [(name, compression, offset, stored length, length)], or None when path is no PKZ"""
    with open(path, 'rb') as f:
        h = f.read(0x20)
        if h[:4] != PKZL: return None
        ver, _, n, eo, nl = struct.unpack_from('<IQIII', h, 4)
        if ver not in (0x10000, 0x20000): red(f'{path}: PKZ version {ver:#x}: only 0x10000 and 0x20000 are known')
        f.seek(eo); t = f.read(0x20 * n + nl)
    nm = lambda o: t[0x20 * n + o:t.index(b'\0', 0x20 * n + o)].decode()
    return [(nm(a), nm(c), off, csz, usz) for a, c, usz, off, csz in struct.iter_unpack('<IIQQQ', t[:0x20 * n])]

ZIP = b'PK\x03\x04'
VZIP = b'VZIP'   # Star Fox's data.zip: a zip archive behind the engine's own 18 MB index (its "vfs.zip.c"), which zipfile reads through its central directory as any other

VIPER_CHUNK = 0x10000

def viper_zip_member(z, info):
    """A member of Star Fox's data.zip (its engine's vfs.zip.c): the central directory calls it stored, but a member whose size on disk differs from its file size is a chain of 64 KB chunks,
    each a u32 length and an LZ4 block of that length, compressed against the previous chunk's output as its dictionary (a chunk whose length equals what is left is stored raw).
    The CRC the directory keeps is the decoded data's, so zipfile's own read stops on it; 114,154 members, 33 GB, all check"""
    import lz4.block
    z.fp.seek(info.header_offset); h = z.fp.read(30)
    if h[:4] != ZIP: red(f'{z.filename or "zip"}/{info.filename}: no local header at {info.header_offset:#x}')
    nlen, xlen = struct.unpack_from('<HH', h, 26)
    z.fp.seek(info.header_offset + 30 + nlen + xlen); d = z.fp.read(info.compress_size); u = info.file_size
    out, off = bytearray(), 0
    while off + 4 <= len(d) and len(out) < u:
        n = struct.unpack_from('<I', d, off)[0]; off += 4; want = min(VIPER_CHUNK, u - len(out))
        if not 0 < n <= len(d) - off: red(f'{info.filename}: LZ4 chunk of {n} bytes at {off - 4:#x} runs past the member ({len(d)} bytes)')
        if n == want: out += d[off:off + n]
        else:
            try: out += lz4.block.decompress(d[off:off + n], uncompressed_size=want, dict=bytes(out[-VIPER_CHUNK:])) if out else lz4.block.decompress(d[off:off + n], uncompressed_size=want)
            except lz4.block.LZ4BlockError as e: red(f'{info.filename}: LZ4 chunk at {off - 4:#x}: {e} (the member begins {d[:12].hex()})')
        off += n
    if off != len(d) or len(out) != u: red(f'{info.filename}: the LZ4 chunks make {len(out)} of {u} bytes from {off} of {len(d)}')
    if zlib.crc32(out) & 0xFFFFFFFF != info.CRC: red(f'{info.filename}: CRC mismatch after the LZ4 chunks')
    return bytes(out)

def zip_member(z, name):
    """A zip member's data: zipfile's, or viper_zip_member's for a member the directory calls stored at another size than its file size (Star Fox)"""
    info = z.getinfo(name)
    if info.compress_type == 0 and info.compress_size != info.file_size: return viper_zip_member(z, info)
    return z.read(name)

BHD5, DCX, BND3 = b'BHD5', b'DCX\0', b'BND3'
def bhd5_entries(path):
    """FromSoftware's dvdbnd archive (Dark Souls Remastered: dvdbnd0.bdt and dvdbnd1.bdt, 3.6 GB, starting 'BDF3'), indexed by the .bhd5 file beside it: 'BHD5', 0xff (little-endian), u32 1, u32 file size,
    u32 bucket count, u32 0, u64 bucket table offset; each 16-byte bucket {u32 count, u32, u64 offset} points at count 16-byte entries {u32 path hash, u32 size, u64 offset in the .bdt}.
    The index holds only path hashes, no names. → [(hash, offset, size)], or None when there is no index beside the file"""
    idx = path[:-4] + '.bhd5'
    if not path.endswith('.bdt') or not os.path.exists(idx): return None
    with open(idx, 'rb') as f: d = f.read()
    if d[:5] != BHD5 + b'\xff': red(f'{idx}: not a little-endian BHD5 index')
    nb, tab = struct.unpack_from('<I4xQ', d, 0x10)
    out = []
    for i in range(nb):
        n, _, at = struct.unpack_from('<IIQ', d, tab + 16 * i)
        out += [(h, off, size) for h, size, off in struct.iter_unpack('<IIQ', d[at:at + 16 * n])]
    return out

def heaps_pak_files(f):
    """The files of a Heaps PAK archive, open at +0 → [(path, offset in the archive, size)], or None when it is not one (other engines' .pak files share the magic's first bytes).
    'PAK', a version byte, i32 header size (it counts these bytes, and the file data starts there), i32 data size; version 1 then holds a 64-character hash. The root entry follows, then 'DATA'.
    An entry: u8 name length, name, u8 flags; a folder (bit 0) has i32 child count and its children, a file has its position in the data (f64 with bit 1, else i32), i32 size, i32 checksum"""
    head = f.read(12)
    if len(head) < 12 or head[:3] != b'PAK' or head[3] > 1: return None
    size, dsize = struct.unpack_from('<ii', head, 4)
    if not 12 < size <= 1 << 28 or dsize < 0: return None
    h = f.read(size - 12); out = []
    def entry(p, path):
        n = h[p]; name = h[p + 1:p + 1 + n].decode('utf-8'); fl = h[p + 1 + n]; p += n + 2
        path = f'{path}/{name}' if name else path
        if fl & 1:
            cnt, = struct.unpack_from('<i', h, p); p += 4
            for _ in range(cnt): p = entry(p, path)
            return p
        pos = struct.unpack_from('<d', h, p)[0] if fl & 2 else struct.unpack_from('<i', h, p)[0]; p += 8 if fl & 2 else 4
        n, _ = struct.unpack_from('<iI', h, p)
        out.append((path, size + int(pos), n))
        return p + 8
    try: end = entry(64 if head[3] else 0, '')
    except (IndexError, struct.error, UnicodeDecodeError, RecursionError): return None
    return out if h[end:end + 4] == b'DATA' else None

IGA = b'IGA\x1a'
IGA_BLOCK = 0x8000

def iga_entries(f):
    """The files of an Alchemy igArchive version 13 (Vicarious Visions, Crash Team Racing Nitro-Fueled: 401 .pak files, 9.6 GB), open at +0 → (sector size, [(name, offset, length, blocks)]).
    Header: 'IGA\x1a', u32 version, u32 table size, u32 file count, u32 sector size (0x800), two hash search words, u32 counts of the large, medium and small block tables,
    u64 name table offset, u32 name table size, u32 flags. Then a u32 hash per file, a 16-byte record per file {u32 offset, u32 ordinal, u32 length, u32 mode}, the large (u32),
    medium (u16) and small (u8) block tables, and at the name table offset a u32 offset per file to its two names (the build path, then the path in the archive).
    mode 0xFFFFFFFF: the file is stored as it is (blocks None). Else its top 4 bits name the compression (2 = LZMA, the only one this game has) and the rest is the index of the
    file's first entry in a block table: the small one for a file of at most 0x7F sectors, the medium one up to 0x7FFF sectors, else the large one (none in this game: read by the
    same rule, not checked on a file). A file has one entry per 0x8000 bytes: the top bit says the block is compressed, the other bits are its sector from the file's offset.
    Checked on all 74,311 files of the game's 401 archives: every block decodes to its length"""
    h = f.read(0x38)
    if len(h) < 0x38 or h[:4] != IGA: return None
    ver, _, nf, sector, _, _, nl, nm, ns = struct.unpack_from('<9I', h, 4)
    noff, nsz = struct.unpack_from('<QI', h, 0x28)
    if ver != 13: red(f'igArchive version {ver}: only 13 is known')
    if not sector or nf > 1 << 24 or max(nl, nm, ns) > 1 << 26 or nsz > 1 << 28: red('igArchive: a header count out of range')
    base = 0x38 + 4 * nf; tl = base + 16 * nf; tm = tl + 4 * nl; ts = tm + 2 * nm
    f.seek(0); t = f.read(ts + ns); f.seek(noff); names = f.read(nsz)
    if len(t) < ts + ns or len(names) < 4 * nf: red('igArchive: its tables end past the file')
    tabs = ((ts, 1, ns), (tm, 2, nm), (tl, 4, nl)); out = []
    for i in range(nf):
        off, _, length, mode = struct.unpack_from('<4I', t, base + 16 * i)
        a = struct.unpack_from('<I', names, 4 * i)[0]; a = names.find(b'\0', a) + 1; b = names.find(b'\0', a)
        if a <= 0 or b < 0: red(f'igArchive: file {i} has no name')
        name = names[a:b].decode('utf-8', 'replace')
        if mode == 0xFFFFFFFF: out.append((name, off, length, None)); continue
        if mode >> 28 != 2: red(f'igArchive: {name}: compression {mode >> 28} is not known (2, LZMA, is)')
        n = -(-length // IGA_BLOCK); at, w, cnt = tabs[0 if length <= 0x7f * sector else 1 if length <= 0x7fff * sector else 2]
        first = mode & 0xfffffff
        if first + n > cnt: red(f'igArchive: {name}: its blocks end past the block table')
        vals = struct.unpack_from('<' + ' BH I'[w] * n, t, at + w * first); top = 1 << 8 * w - 1
        out.append((name, off, length, tuple((v & top - 1, bool(v & top)) for v in vals)))
    return sector, out

def iga_member(f, sector, off, length, blocks):
    """A file of an igArchive (iga_entries), decoded. A compressed block: u32 stored length, the 5 LZMA property bytes, then the raw LZMA stream of at most 0x8000 bytes"""
    if blocks is None: f.seek(off); return f.read(length)
    import lzma
    out = bytearray()
    for sec, packed in blocks:
        want = min(IGA_BLOCK, length - len(out)); f.seek(off + sec * sector)
        if not packed: out += f.read(want); continue
        h = f.read(9)
        if len(h) < 9: red('igArchive: a block ends past the file')
        n, = struct.unpack_from('<I', h); pr = h[4]
        if pr >= 9 * 5 * 5: red('igArchive: a block with LZMA properties out of range')
        flt = dict(id=lzma.FILTER_LZMA1, dict_size=max(struct.unpack_from('<I', h, 5)[0], 4096), lc=pr % 9, lp=pr // 9 % 5, pb=pr // 45)
        try: d = lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=[flt]).decompress(f.read(n), max_length=want)
        except lzma.LZMAError as e: red(f'igArchive: a block does not decode ({e})')
        if len(d) != want: red(f'igArchive: a block decodes to {len(d)} bytes, not {want}')
        out += d
    if len(out) != length: red(f'igArchive: {len(out)} bytes read of a file of {length}')
    return bytes(out)
