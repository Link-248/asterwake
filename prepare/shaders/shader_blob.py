"""Nested containers and embedded program dispatch."""
import split_config, struct
from archive_fields import red
from bundle_members import NVNSH, PACX4, SUMO_MUX, SUMO_NX, pacx4_parts, pgdat_members, sumo_members
from decomp import NEST, yaz0
from game_archives import PGDAT
from sarc import sarc_members
from scan_windows import finditer, holds, search_windows
from shader_key import CTL_MAGIC
from shader_monolith import monolith_shaders, slct_shaders
from shader_nintendo import bahs_shaders, bnsh_shaders, ndsr_shaders, ndve_shaders, rouleau_shaders, sead_prim_shaders, shn_shaders
from shader_objects import (MGFX, NEEDLE, PG_STAGES, TFXO, mgfx_shaders, mshd_shaders, needle_shaders, nndx_shader, pg_shader, pg_sized_shader,
                            sumo_shaders, tfxo_shaders, viper_shader)


def scan_blob(d, label, out, depth=0, left=None):
    if depth > NEST: red(f'{label}: archives nested more than {NEST} deep')
    if d[:8] == b'NNDXDHSC': out.append(nndx_shader(d, label)); return   # a Level-5 single-stage object (nndx_shader)
    if d[:4] == b'SHN!': out.extend(shn_shaders(d, label)); return
    if d[:8] == SUMO_MUX:
        members = list(sumo_members(d, label))
        if left is None: left = [NEST * sum(len(member) for _, member in members)] * 2   # as with Yaz0, count decoded bytes, not compressed bytes
        for nm, member in members: scan_blob(member, label + nm, out, depth + 1, left)
        return
    if d[:4] in (b'HCPS', b'xbc1', b'DRSM') or d[:8] == b'cmp\0zlib':
        monolith_shaders(d, label, out)
        return
    if d[:8] == PACX4:   # LZ4 chunks: as with Yaz0, the budget counts decoded bytes
        parts = pacx4_parts(d, label)
        if left is None: left = [NEST * max(len(d), sum(len(p) for _, p in parts))] * 2
        for nm, p in parts: scan_blob(p, f'{label}/{nm}', out, depth + 1, left)
        return
    for m in finditer(b'SLCT\x03\x10\0\0', d): out.extend(slct_shaders(d, m.start(), label))
    stored = len(d)   # what the member takes up in its archive
    if d[:4] == b'Yaz0':
        if left is not None:   # charged by its header before it is decoded
            left[1] -= int.from_bytes(d[4:8], 'big')
            if left[1] < 0: red(f'{label}: the Yaz0 archive members expand to more than {NEST} times the file')
        d = yaz0(d, label, fail=red)
    if left is None: left = [NEST * len(d)] * 2   # the file itself: what its archives' members may add up to, and what their Yaz0 may expand to
    else:
        left[0] -= stored
        if left[0] < 0: red(f'{label}: the archive members add up to more than {NEST} times the file (members that overlap)')
    if d[:4] == b'SARC':
        for nm, m in sarc_members(d, label): scan_blob(m, f'{label}/{nm}', out, depth + 1, left)
        return
    if d[:4] == b'NARC':   # Camelot's containers (cra.py): each member packed by its first byte, so its size says nothing about the budget above
        import cra
        try: members = cra.narc_members(d, label)
        except cra.Error as e: red(str(e))   # a layout cra names: the declared rejection
        for i, m in enumerate(members):   # unpacked one at a time: a NARC's members unpacked together can be many times its size
            try: m = cra.undo(m)
            except cra.Error as e: red(f'{label}/{i}: {e}')
            scan_blob(m, f'{label}/{i}', out, depth + 1)
        return
    if d[:4] == b'BAHS': out.extend(bahs_shaders(d, label)); return
    if d[:4] == b'NDSR': out.extend(ndsr_shaders(d, label)); return
    if d[:4] == b'NDVE': out.extend(ndve_shaders(d, label)); return
    if d[:4] == b'ROUL': out.extend(rouleau_shaders(d, label)); return
    if shaders := sead_prim_shaders(d, label): out.extend(shaders); return
    if d[:len(TFXO)] == TFXO: out.extend(tfxo_shaders(d, label)); return
    if d[:4] == b'MSHD': out.extend(mshd_shaders(d, label)); return
    if d[:4] == PGDAT and len(d) >= 0x1c and (mem := pgdat_members(d, label)) is not None:   # PlatinumGames
        for nm, m in mem: scan_blob(m, f'{label}/{nm}', out, depth + 1, left)
        return
    if d[:4] in PG_STAGES and len(d) >= 0x18 and d[(o := struct.unpack_from('<I', d, 0xc)[0]):o + 4] == CTL_MAGIC: out.extend(pg_shader(d, label)); return
    if shaders := pg_sized_shader(d, label): out.extend(shaders); return
    if (shaders := viper_shader(d, label)) is not None: out.extend(shaders); return   # Star Fox's shader binaries
    if d[:4] == b'VIPR':   # Star Fox's resource containers: two of them wrap the engine's NDSR upscaler networks (ounce-nvn2-upper_left_ndsr.bin), 40 shaders each, as a file inside
        for m in finditer(b'NDSR', d):
            if m.start() + 0x20 <= len(d) and d[m.start() + 4:m.start() + 6] == b'\x00\x01': out.extend(ndsr_shaders(d[m.start():], f'{label}#NDSR@{m.start():#x}'))
        return
    for m in finditer(b'BNSH\0\0\0\0', d):
        if m.start() + 0x20 > len(d): continue   # too near the end for a BNSH header
        size = struct.unpack_from('<I', d, m.start() + 0x1c)[0]
        if m.start() + size <= len(d) and d[m.start() + 0x60:m.start() + 0x64] == b'grsc': out.extend(bnsh_shaders(d, m.start(), label))
    if holds(d, MGFX): out.extend(mgfx_shaders(d, label))
    if holds(d, NEEDLE): out.extend(needle_shaders(d, label))
    if holds(d, SUMO_NX) or holds(d, NVNSH): out.extend(sumo_shaders(d, label))

def may_hold_shaders(d):
    """Whether scan_blob can find a shader in a loose file's bytes, so that the others are not searched at all. Every shader has a control section, so the file holds its
    magic, unless it is a container whose members are packed (a SARC's Yaz0 members, a NARC's (cra.undo), PACX4's LZ4 chunks, MuxFDMR's zlib streams). The test was a
    list of the readers' own magics, which scan_blob's readers outgrew: sead's NVN2 primitive drawer, PlatinumGames' shader objects and DAT archives, a '.tfxo file'
    and Star Fox's VIPR containers were read inside an archive and left out as files of their own, with no line saying so. A file with one of those magics and no
    control section is still passed on, so that its reader says what is wrong with it (an XNB effect without NVN shaders, mgfx_shaders)"""
    if d[:4] in (b'NARC', b'MSHD', b'NDSR', b'NDVE', b'ROUL') or d[:8] in (PACX4, SUMO_MUX): return True
    markers = (CTL_MAGIC, b'BNSH\0\0\0\0', b'BAHS', b'\x91\x68\x86\x19', MGFX, NEEDLE, SUMO_NX, NVNSH)
    if d[:4] == b'SARC': markers += (b'Yaz0',)
    if len(d) < split_config.LARGE_FILE or not hasattr(getattr(d, 'mapping', d), 'madvise'): return any(m in d for m in markers)
    # Check all the markers before giving a window back. A file with none used to walk the mapping eight times.
    for a, b in search_windows(d):
        if any(d.find(m, a, min(b + len(m) - 1, len(d))) >= 0 for m in markers): return True
    return False
