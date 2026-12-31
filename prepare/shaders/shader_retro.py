"""Retro Studios material programs in packs and executables."""
import split_config, struct
from archive_fields import red
from decomp import retro_lzss8
from retro_pak import RFRM, SNVN, mtrl_form, rfrm_chunk, rfrm_order
from scan_windows import finditer
from shader_generic import generic_part
from shader_key import CTL_MAGIC
from shader_program import check, glslc_stage
from romfs import open


#   · SNVN (Retro Studios, Donkey Kong Country: Tropical Freeze, Metroid Prime Remastered): zlib program records in the SNVN chunks of MaterialArchive.arc, of the MTRL resources in its
#       .pak archives and of the startup material archive LZSS-compressed in main, see rfrm_shaders and retro_main_forms

def snvn_records(d, a, b, label, e='>'):
    """The program records of an SNVN chunk's data d[a:b]: each a u32 code length, u32 control length, a byte (0), u32 stream length (in the chunk's byte order e), then a zlib stream that inflates to
    exactly the two lengths: every stage's code area back to back, then their control sections in the same order (0x840 bytes each on SDK 4, 0x880 on SDK 12; control +0x704 = its code length).
    The tables before the records differ between files (MaterialArchive.arc's SNVN has one of 1,374 (offset, length) pairs, a material's has none), so the records are found by their
    own lengths: a zlib header whose preceding 13 bytes give a stream that ends at exactly that length and inflates to exactly code + control bytes. → [(offset, [(ctl, code), …])]"""
    import zlib
    out, i = [], a + 12
    while (i := d.find(b'\x78', i + 1, b)) >= 0:
        ncode, nctl, _, nz = struct.unpack_from(e + 'IIBI', d, i - 13)
        if not (nctl and not nctl % 0x40 and nctl < 1 << 20 and ncode < 1 << 24 and 0 < nz <= b - i): continue
        z = zlib.decompressobj()
        try: y = z.decompress(d[i:i + nz])
        except zlib.error: continue
        if not z.eof or z.unused_data or len(y) != ncode + nctl: continue
        stages, k, c = [], 0, ncode
        while c < len(y):
            if y[c:c + 4] != CTL_MAGIC: red(f'{label} SNVN record @{i:#x}: no control section at {c:#x}')
            n, nk = struct.unpack_from('<I', y, c + 0x20)[0], struct.unpack_from('<I', y, c + 0x704)[0]
            if n < 0x708: red(f'{label} SNVN record @{i:#x}: the control section at {c:#x} says it is {n:#x} bytes')   # shorter than its own +0x704; 0 would never reach the next one
            x, xn = struct.unpack_from('<II', y, c + 0x7e8)   # data GLSLC put after the section, not in its own length: 4 vertex stages of Metroid Prime Remastered's
            if xn and x >= n: n = x + xn                       # MaterialArchive.arc have 16 12-byte entries at +0x880 (+0x7e8 0x880, +0x7ec 0xc0, +0x7f0 16)
            stages.append((y[c:c + n], y[k:k + nk])); k += nk; c += n
        if k != ncode: red(f'{label} SNVN record @{i:#x}: the code areas end at {k:#x}, the control sections start at {ncode:#x}')
        out.append((i, stages)); i += nz - 1
    return out

def snvn_shaders(d, label):
    """Retro Studios' engine (Donkey Kong Country: Tropical Freeze): NVN programs in SNVN chunks, beside the D3D bytecode (DXBC) of the same materials in an SDX chunk.
    MaterialArchive.arc is one RFRM 'MTRL' form holding both (3,468 stages in 1,374 programs); the .pak archives hold more in their MTRL resources (rfrm_shaders). Each record is one
    program, so its stages pair with each other (var_pairs)"""
    out, p = [], d.find(SNVN)
    while p >= 0:
        _, a, b, e = rfrm_chunk(d, p)
        recs = snvn_records(d, a, b, label, e)
        for i, stages in recs:
            for ctl, code in stages:
                st = glslc_stage(ctl, code)
                why = check(label, st, ctl, code) if st else 'no stage in the code area'
                if why: red(f'{label} SNVN record @{i:#x}: {why}')
                out.append((f'{label}#SNVN@{i:#x}#var', st, ctl, code))
        if not recs and split_config.GENERIC: out += generic_part(d[a:b], f'{label}#SNVN@{p:#x}')   # no zlib record: Metroid Prime 4: Beyond's are zstd frames (the generic finder on a provisional profile)
        p = d.find(SNVN, b)
    if split_config.GENERIC and d[:4] == RFRM:   # the form's other chunks of programs: Metroid Prime 4: Beyond's NVN2 chunk, its Switch 2 programs in the same zstd records
        o = 0x20
        while o + 0x18 <= len(d) and (c := rfrm_chunk(d, o))[2] <= len(d):
            if c[0] == b'NVN2': out += generic_part(d[c[1]:c[2]], f'{label}#NVN2@{o:#x}')
            o = c[2]
    return out

def retro_main_forms(d, label):
    """RFRM forms compressed into main with CBufferedCompression: a type byte and three zero bytes, then the data. Tropical Freeze's startup material archive
    (NMaterialStartup::get_startup_archive_compressed_buffer, main+0x1510cf8, 5,870 bytes; ImportStartupArchive inflates it at boot) is type 1, LZSS on 8-bit units (retro_lzss8),
    an RFRM 'MTRL' form like MaterialArchive.arc: four programs, among them the CGraphicsUtilCache quads that draw the title logo. Its SNVN copies of shared code areas carry
    other control sections (+0x7d0 differs) than MaterialArchive.arc's, so they are keys of their own. Found by the stream's first literals 'RFRM'; the form's own length (+4) gives the size"""
    out = []
    for m in finditer(b'RFRM', d):
        p = m.start()
        if p < 5 or d[p - 5] != 1 or d[p - 4:p - 1] != b'\0\0\0': continue
        head = retro_lzss8(d[p - 1:], 0x20)
        if not head or head[:4] != RFRM or head[0x14:0x18] != b'MTRL': continue
        x = retro_lzss8(d[p - 1:], 0x20 + struct.unpack_from(rfrm_order(head, 0) + 'Q', head, 4)[0])
        if x: out += snvn_shaders(x, f'{label}@{p - 5:#x}')
    return out

def rfrm_shaders(d, label, sink=None):
    """A Retro Studios RFRM file: a 'PACK' archive (the .pak files) or a single form (MaterialArchive.arc, an 'MTRL' form). A pack's 'ADIR' chunk lists its resources: u32 count, then
    the entries, in the chunk's byte order. Tropical Freeze's (big-endian, the chunk right in the pack) are 36 bytes {fourcc type, 16-byte GUID, u64 offset, u64 length}; Metroid Prime
    Remastered's (little-endian, the chunk in a 'TOCC' form, the pack's first) are 52 bytes {fourcc type, 16-byte GUID, u32 version, u32 version, u64 offset, u64 length, u64 stored length},
    the stored length shorter for a compressed resource (none of its 778 MTRL resources is). Metroid Prime 4: Beyond's (little-endian, in a 'TOCC' form too) are 60 bytes: the same 52 and
    then a u64 that is 0 in 4 of 5 entries and a small number (2, 4, 5, 8, 9, 367) in the rest, which this reader does not use; its compressed resources (stored length shorter) start with a type word
    (1 = LZSS8, as retro_lzss8; 12, 13 and 14 are other streams, not decoded). Only 'MTRL' resources hold shaders (795 in Tropical Freeze's packs): an RFRM form whose data
    after its 0x20-byte header is a zlib stream (a zstd frame in Metroid Prime 4: Beyond), holding an RFRM 'MTRL' form with an SNVN chunk (in Metroid Prime Remastered and
    Metroid Prime 4 after an 'EXPT' chunk): mtrl_form.
    sink: append to it (a Shaders, which keeps one copy of a shader the pack repeats) instead of a new list, which is returned"""
    out = [] if sink is None else sink
    if d[0x14:0x18] != b'PACK': out += snvn_shaders(d, label); return out
    a = d.find(b'ADIR', 0x20)
    if a < 0: red(f'{label}: RFRM PACK without an ADIR chunk')
    _, _, end, o = rfrm_chunk(d, a)
    n = struct.unpack_from(o + 'I', d, a + 0x18)[0]
    size = (end - a - 0x1c) // n if n else 36
    if size not in (36, 52, 60) or a + 0x1c + n * size != end: red(f'{label}: ADIR of {n} entries in {end - a - 0x1c:#x} bytes, none of 36, 52 or 60 bytes each')
    for i in range(n):
        e = a + 0x1c + size * i
        if d[e:e + 4] != b'MTRL': continue
        off, ln = struct.unpack_from(o + 'QQ', d, e + (28 if size > 36 else 20))
        stored = struct.unpack_from(o + 'Q', d, e + 44)[0] if size > 36 else ln
        if stored != ln: red(f'{label}: MTRL resource {d[e + 4:e + 20].hex()} is stored compressed ({stored:#x} of {ln:#x} bytes), which this reader does not decode')
        r = d[off:off + ln]
        if r[:4] != RFRM: red(f'{label}: MTRL resource {d[e + 4:e + 20].hex()} is not an RFRM form')
        out += snvn_shaders(mtrl_form(r), f'{label}/{d[e + 4:e + 20].hex()}')
    return out


def retro_file(path, rel, found):   # a Retro Studios form or pack (rfrm_shaders)
    from romfs import mmap   # mapped, not read: Metroid Prime 4's packs reach 3.9 GB and only their MTRL resources are looked at
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d: rfrm_shaders(d, '/' + rel, found)
