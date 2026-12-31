"""NintendoWare and engine program containers and neural networks."""
import collections, re, split_config, struct, unmarked
from shader_networks import networks
from archive_fields import field, red, span
from shader_key import CTL_MAGIC, NVN2_KEY_CTL, ctl_len, nvn2_ctl
from shader_program import BAHS_VAR, CS_MAGIC, GFX_MAGIC, NVN2_CTL_STAGE, NVN2_SLOTS, STAGES, check, nvn2_stage, sph_stage


#   · BNSH ('BNSH\0\0\0\0', carried by bfsha / particle effect esetb / UI layout blarc / embedded in main):
#       +0x60 grsc block; +0x7c variation count u32; +0x80 variation table pointer (pointers are relative to the BNSH start). A variation is 0x40 bytes; the binary program is at +0x10;
#       the binary program has 6 stage pointers from +0x08: vertex, hull, domain, geometry, pixel, compute; the stage code descriptor has +0x08 control pointer, +0x10 code area pointer, +0x18 code area length, +0x1c control length.
#   · BAHS (agl's sharcb: the agl / gsys resource packs, GameAglShader in the Secred pack): file header +0x1c code region start, +0x18 code region length;
#       each binary entry in the table area is 16 bytes {code offset (relative to the code region, 0x100-aligned), 0, control length 0x880 / 0x88c (3D World 0x848), signed offset of the control relative to this entry's address}.
#       Control sections are shared between programs, so pairing goes by entry, never by finding code from a control; entries are recognized by a triple check of "control magic + code magic + consistent lengths".

def bnsh_shaders(d, base, label):
    where = f'{label} BNSH @{base:#x}'
    if d[base + 0x60:base + 0x64] != b'grsc': red(f'{where} has no grsc block')
    nvar, pvar = field(d, '<IQ', base + 0x7c, f'{where} grsc')
    out = []
    for v in range(nvar):
        prog = field(d, '<Q', base + pvar + 0x40 * v + 0x10, f'{where} variation {v}')[0]
        if not prog: continue
        for si in range(len(STAGES) + len(NVN2_SLOTS)):
            st = STAGES[si] if si < len(STAGES) else NVN2_SLOTS[si - len(STAGES)]
            sc = field(d, '<Q', base + prog + 8 + 8 * si, f'{where} variation {v} program')[0]
            if not sc: continue
            if st is not None:
                pctl, pcode, ncode, nctl = field(d, '<QQII', base + sc + 8, f'{where} variation {v} {st}')
            else:   # past the six NVN stages: a slot only an NVN2 program has, taken when it holds an NVN2 control section (an NVN program's words there are not stage records)
                if base + sc + 0x20 > len(d): continue
                pctl, pcode, ncode, nctl = struct.unpack_from('<QQII', d, base + sc + 8)
                if not (0x48 <= nctl < 0x10000 and base + pctl + nctl <= len(d) and base + pcode + ncode <= len(d)) or not nvn2_ctl(d[base + pctl:base + pctl + nctl]): continue
                st = nvn2_stage(d[base + pctl:base + pctl + nctl], d[base + pcode:base + pcode + ncode])
                # Another kind of NVN2 shader in these slots (Nintendo Switch 2 Welcome Tour: slot 6 of libexgfx_resident.ounce.bea's gfxshaderrt/multi_bounce_opaque.bnsh,
                # a ray tracing shader by its folder; the host has no ray tracing, nvnProgramBuilderSetRayTracingModules is unimplemented) is left out with this shader alone.
                # red() here stopped the whole file: the archive's other 1,006 shaders were left out of the split with it, as upstream's split, which reads only the task and mesh slots, never did
                if st not in ('ts', 'ms'):
                    ctl6 = d[base + pctl:base + pctl + nctl]
                    print(f'[RED] {where} variation {v}: NVN2 stage slot {si} holds a shader of stage byte {ctl6[0x56] if len(ctl6) > 0x56 else None} ({st}), not a task or mesh shader; left out', flush=True)
                    continue
            ctl, code = span(d, base + pctl, nctl, f'{where} variation {v} {st} control section'), span(d, base + pcode, ncode, f'{where} variation {v} {st} code area')
            why = check(label, st, ctl, code)
            if why: red(f'{label} BNSH @{base:#x} variation {v} {st}: {why}')
            if nvn2_ctl(ctl) and len(ctl) > 0x56 and NVN2_CTL_STAGE.get(ctl[0x56]) in ('ts', 'ms'): st = NVN2_CTL_STAGE[ctl[0x56]]   # filed in a graphics slot
            out.append((f'{label}#BNSH@{base:#x}#var{v}', st, ctl, code))
    return out

def shn_shaders(d, label):
    """Shin'en's SHN! resources: three {offset, stored length, length} triples at +4, +0x18 and +0x24 name metadata, relocations and GPU data, raw or LZ4 blocks when lengths differ.
    SHDROUNC objects in the metadata (loose shaders and SCENOUNC models) have a variant count at +0xc and an absolute metadata offset at +0x30 to nine 0x50-byte stage records per
    variant: {u64 GPU offset, u64 control offset}, then code/control lengths at +0x40. Relocations are for the game's CPU pointers; these offsets are read before relocation.
    Verified against Fast Fusion's loose shaders, embedded scene programs and the control keys and GPU bytes captured at startup (see the game's note).
    Decode GPU data only after finding shader objects: texture resources use the same wrapper but their large pixel payloads hold no shaders."""
    import lz4.block
    span(d, 0, 0x44, f'{label} SHN! header')
    def block(at):
        off, stored, size = field(d, '<III', at, f'{label} SHN! block')
        if stored and off < 0x44: red(f'{label} SHN! block at {at:#x}: data overlaps the header')
        raw = span(d, off, stored, f'{label} SHN! block at {at:#x}')
        if stored == size: return raw
        # LZ4's match-length extensions add at most 255 decoded bytes per stored byte. Reject a damaged length before the decoder allocates it.
        if not stored or size > 255 * stored: red(f'{label} SHN! block at {at:#x}: impossible LZ4 length {size:#x} for {stored:#x} bytes')
        try: raw = lz4.block.decompress(raw, uncompressed_size=size)
        except lz4.block.LZ4BlockError as e: red(f'{label} SHN! block at {at:#x}: invalid LZ4 data: {e}')
        if len(raw) != size: red(f'{label} SHN! block at {at:#x}: decoded {len(raw):#x} bytes, expected {size:#x}')
        return raw
    meta = block(4)
    objects = [m.start() for m in re.finditer(b'SHDROUNC', meta)]
    if not objects: return []
    data, out = block(0x24), []
    for h in objects:
        count = field(meta, '<I', h + 0xc, f'{label} SHDROUNC header')[0]
        table = field(meta, '<Q', h + 0x30, f'{label} SHDROUNC header')[0]
        span(meta, table, count * 9 * 0x50, f'{label} SHDROUNC stage table')
        for v in range(count):
            for slot in range(9):
                r = table + (v * 9 + slot) * 0x50
                k, c = struct.unpack_from('<QQ', meta, r)
                if not c: continue
                nk, nc = struct.unpack_from('<II', meta, r + 0x40)
                ctl = span(meta, c, nc, f'{label} SHDROUNC control section')
                code = span(data, k, nk, f'{label} SHDROUNC code area')
                if not nvn2_ctl(ctl): red(f'{label} SHDROUNC: invalid NVN2 control section at {c:#x}')
                st = nvn2_stage(ctl, code)
                why = check(label, st, ctl, code) if st else 'unknown shader stage'
                if why: red(f'{label} SHDROUNC variant {v} slot {slot}: {why}')
                out.append((f'{label}#SHN@{h:#x}#var{v}', st, ctl, code))
    return out

def bahs_shaders(d, label):
    rsz, region = field(d, '<II', 0x18, f'{label} BAHS header')
    if region + rsz > len(d): red(f'{label} BAHS code region out of bounds')
    found = []
    for a in range(0, region - 15, 4):   # up to the last 16 bytes before the code region (region - 16 stopped one entry short of it)
        off, z, csz, rel = struct.unpack_from('<IIIi', d, a)
        nvn2 = 0x48 <= csz < 0x10000 and 0 <= a + rel and a + rel + csz <= region and nvn2_ctl(d[a + rel:a + rel + csz])
        # control length: Mario 0x880 / 0x88c, 3D World's BAHS version 9 0x848; NVN2 (Donkey Kong Bananza's agl resources) 0xd8
        if z or not (nvn2 or csz in (0x880, 0x88c) or 0x760 <= csz < 0x880) or off % 0x100: continue
        c = a + rel
        if c < 0 or c + csz > region or d[c:c + 4] != CTL_MAGIC: continue
        n = struct.unpack_from('<I', d, c + (0x44 if nvn2 else 0x704))[0]
        if off + n > rsz: continue
        code, ctl = d[region + off:region + off + n], d[c:c + csz]
        st = nvn2_stage(ctl, code) if nvn2 else 'cs' if code[:4] == CS_MAGIC else sph_stage(code) if code[:4] == GFX_MAGIC else None
        if not st or check(label, st, ctl, code): continue
        found.append((a, c, (f'{label}#BAHS@{a:#x}', st, ctl, code)))
    # A program entry never lies inside a control section. An NVN2 section's +0x38..+0x47 (instruction length, c1 start and end, code length: 0x1100, 0, 0x1100, 0x1100) reads as
    # an entry whose offset, control length and control distance are all that length: Ocarina of Time's agl_common.sharcb@0x357f0 paired compute shader 30's control with a vertex
    # shader's code, a shader the game never loads, and its SPH came to the translator as an instruction ("Ampere instruction 481 at 0x0"). Each section counts with its own
    # length (ctl_len), not the length an entry gives it, which for such a false entry covers real entries after it (from upstream seedds/nxnative 04df08d4)
    spans = {(c, c + ctl_len(s[2])) for _, c, s in found}
    out = {a: s for a, _, s in found if not any(lo <= a < hi for lo, hi in spans)}
    # An NVN2 section gives the length of its fixed part at +0xc4 (0xd0, 0xd8 or 0xe0, by the SDK). A compute entry shorter than that is a row of another table whose distance
    # lands on a section (Tears of the Kingdom's Switch 2 Edition, AglShader.sharcb@0x46bc: 0xa0), and shader_job.py job_for, which reads the section up to +0xbb, stops at it.
    # A graphics entry stays: job_for reads none of that for it, and a profile's shader_map.tsv may list one (Donkey Kong Bananza's agl_common.sharcb@0x33a04).
    # Left out after the test above, as the section it points at is a real one: no entry inside that section comes back
    out = {a: s for a, s in out.items() if s[1] != 'cs' or not nvn2_ctl(s[2]) or len(s[2]) >= 0xc8 and len(s[2]) >= struct.unpack_from('<I', s[2], 0xc4)[0]}
    stray = bahs_variations(d, label, out, region)
    if split_config.GENERIC and stray:   # curated maps may still require the scan's old keys
        for a in stray:
            if nvn2_ctl(out[a][2]): del out[a]
    return list(out.values())

def sead_prim_shaders(d, label):
    """sead's primitive drawer for NVN2 (Lib/sead/primitive_renderer/primitive_drawer_nvn2_shader.bin, Donkey Kong Bananza): four u32 offsets (vertex control section,
    pixel control section, vertex code area, pixel code area); each control section names its own length (+0x30) and its code area's (+0x44)"""
    if len(d) < 0x10: return []
    offs = struct.unpack_from('<4I', d)
    out = []
    for st, c, k in (('vs', offs[0], offs[2]), ('ps', offs[1], offs[3])):
        if not (0x10 <= c and c + 0x48 <= len(d) and nvn2_ctl(d[c:c + 0x48])): return []
        own = struct.unpack_from('<I', d, c + 0x30)[0]
        ctl = d[c:c + max(own, 0x48)]
        n = struct.unpack_from('<I', ctl, 0x44)[0]
        code = d[k:k + n]
        if len(code) != n or nvn2_stage(ctl, code) != st or check(label, st, ctl, code): return []
        out.append((f'{label}#SEADPRIM@{c:#x}', st, ctl, code))
    return out

def ndsr_shaders(d, label):
    """agl's NDSR pack (Lib/agl/agl_resource.*.sarc.zs agl_ndsr.pck, Donkey Kong Bananza: the dynamic super-resolution upscaler that writes the frame's output): 'NDSR', then from +0x10
    8-byte entries up to a zero one: u32 offset, u32 (length << 4 | type). A shader is an entry that points at an NVN2 control section (types 0 / 3 graphics, 6 compute; a vertex
    shader is followed by its pixel shader) followed by its code area's entry (code length / 16 << 8 | type); the others (types 9-0xe) hold constant data. Data entries come
    alone as well as in pairs: Ocarina of Time's agl_ndsr_vr*.pck have one between two compute shaders, so a walk in 16-byte records lost the shader after it (d17eefaff4f0bc23).
    The control section's stage byte (+0x56) and its code length (+0x44) decide the stage and the code area, as for BNSH.
    The records start at +0x14 in Splatoon Raiders' pack, whose header has another word and other values (+4 0x40100, against 0x300 in Bananza's), so the start is the one whose first
    records point at control sections. Read from +0x10 the same pack gave no shader, the upscaler's draws were skipped and every 3D frame reached the window black"""
    if d[:4] != b'NDSR' or len(d) < 0x20: return []
    def records_from(o):   # how many of the first records point at an NVN2 control section
        count = min(16, (len(d) - o) // 16)   # complete records only: the two starts leave different remainders in a short pack (from upstream seedds/nxnative ff33639c)
        return sum(1 for c, _, _, _ in struct.iter_unpack('<4I', d[o:o + 16 * count]) if c + 0x48 <= len(d) and nvn2_ctl(d[c:c + 0x48]))
    out = []; o = max((0x10, 0x14), key=records_from); prog = None
    while o + 8 <= len(d):
        c, cl = struct.unpack_from('<2I', d, o)
        if not c and not cl: break
        o += 8
        if not (c + 0x48 <= len(d) and nvn2_ctl(d[c:c + 0x48])) or o + 8 > len(d): continue
        k = struct.unpack_from('<I', d, o)[0]; o += 8   # the code area's entry
        ctl = d[c:c + max(cl >> 4, 0x48)]
        code = d[k:k + struct.unpack_from('<I', ctl, 0x44)[0]]
        st = nvn2_stage(ctl, code)
        if st is None or check(label, st, ctl, code): continue
        where = f'{label}#NDSR@{c:#x}'
        out.append((where, st, ctl, code))
        if st == 'vs': prog = where
        elif st == 'ps' and prog: BAHS_VAR[prog] = BAHS_VAR[where] = f'{label}#NDSR#{prog.rsplit("@", 1)[1]}'; prog = None
    return out

def ndve_shaders(d, label):
    """The movie library's video engine pack (Movie/Ndve/Ndve-Nvn2-vid_seq5.dat.zs, The Legend of Zelda: Ocarina of Time, SDK 22: 'NDVE'): NVN2 programs laid out raw, each a 0x48-byte
    control section (version 0x14 at +8; the key takes its first 0x48 bytes) whose code area lies at the section plus +0x30 and is +0x44 bytes long; sections with 0x11 at +8 have no
    code area of their own (+0x30 0). The section runs up to its code area and has the NVN2 layout: stage byte +0x56 (5: compute), thread group +0x58, shared memory +0x64. All 20 are
    compute shaders, the decoder's colour conversion among them (the title movie's dispatch found no shader, and the title screen stood on black behind its logo).
    The sections are found by their magic and checked like any NVN2 section. Two more programs (0x11 at +8, compute, one dispatched at the title) are named only by the 'NDSR' record
    table in the header (at +0x28): records as in agl's pack (ndsr_shaders: control offset, control length << 4 | type, code offset, code length / 16 << 8 | type; offsets from the 'NDSR'),
    but among other records of other sizes, so the table is read word by word for records that point at an NVN2 control section and whose code length matches the section's +0x44"""
    if d[:4] != b'NDVE': return []
    if len(d) >= 0x18:
        # Two packs (Mario Kart 8 Deluxe's Switch 2 Edition, UI/cmn/rouleau/Ndve-Nvn2-Legacy-vid_seq4.dat, version 0x0ff00005): the lengths of the Switch's NDSR pack, the Switch 2's
        # and the networks, then the count of the 8-byte entries before the first pack. Read as one, only the first pack's shaders were found and the menu's movie previews stayed
        # black. Only the networks get the NDVE label, which leaves a shader out on Android (film-networks.tsv): the previews need one of the packs' shaders. After BananaNative dff7c0c5af22 (MIT) through d3e1f6348 (GPL-3.0-or-later)
        version, nx_size, sw2_size, net_size, count = struct.unpack_from('<5I', d, 4)
        nx = 0x18 + 8 * count; sw2 = nx + nx_size; nets = sw2 + sw2_size; end = nets + net_size
        if (version == 0x0ff00005 and nx_size == 0 and 0x20 <= sw2_size <= unmarked.FILE_RECORD_BYTES and end <= len(d)
                and d[sw2:sw2 + 4] == b'NDSR'):
            return ndsr_shaders(d[sw2:nets], label + '#SW2') + networks(d, nets, end, label, 'NDVE')
        if version == 0x0ff00005 and min(nx_size, sw2_size) >= 0x20 and end <= len(d) and d[nx:nx + 4] == d[sw2:sw2 + 4] == b'NDSR':
            return ndsr_shaders(d[nx:sw2], label + '#NX') + ndsr_shaders(d[sw2:nets], label + '#SW2') + movie_networks(d[nets:end], 0, label, 'NDVE', None)
    out = []
    t = d.find(b'NDSR', 0, 0x100)
    for o in range(t + 4 if t >= 0 else len(d), min(len(d) - 16, t + 0x1000) if t >= 0 else 0, 4):
        c, cl, k, kl = struct.unpack_from('<4I', d, o)
        if cl & 0xf not in (0, 3, 6) or kl & 0xff != 7 or not 0x48 <= cl >> 4 < 0x10000: continue
        c, k, n = t + c, t + k, (kl >> 8) * 16
        if c + (cl >> 4) > len(d) or k + n > len(d) or not nvn2_ctl(d[c:c + NVN2_KEY_CTL]) or struct.unpack_from('<I', d, c + 0x44)[0] != n: continue
        ctl, code = d[c:c + (cl >> 4)], d[k:k + n]
        st = nvn2_stage(ctl, code)
        if st is None or check(label, st, ctl, code): continue
        out.append((f'{label}#NDVE#NDSR@{c:#x}', st, ctl, code))
    return out + movie_networks(d, 0, label, 'NDVE')

def rouleau_shaders(d, label):
    """ROUL v1 contains a length-delimited NDSR table followed by the same raw compute programs as NDVE."""
    if len(d) < 16 or d[:6] != b'ROUL\x01\x00' or d[12:16] != b'NDSR': return []
    end = 12 + struct.unpack_from('<I', d, 8)[0]
    if not 12 + 0x20 <= end <= len(d): return []
    pack = ndsr_shaders(d[12:end], label + '#ROUL')
    if d[6:8] == b'\xf0\x0f': return pack + networks(d, end, len(d), label, 'ROUL')
    return pack + movie_networks(d, end, label, 'ROUL')

def movie_networks(d, start, label, tag, version=0x14):   # version None: any (the networks after two packs)
    out = []
    for m in re.compile(re.escape(CTL_MAGIC)).finditer(d, start):
        c = m.start()
        if c + NVN2_KEY_CTL > len(d) or not nvn2_ctl(d[c:c + NVN2_KEY_CTL]) or version is not None and struct.unpack_from('<I', d, c + 8)[0] != version: continue
        rel, n = struct.unpack_from('<Q', d, c + 0x30)[0], struct.unpack_from('<I', d, c + 0x44)[0]
        if not rel or c + rel + n > len(d) or not n: continue
        if rel < 0x68: continue   # the section must reach its thread group and shared memory
        ctl, code = d[c:c + rel], d[c + rel:c + rel + n]
        st = nvn2_stage(ctl, code)
        if st is None or check(label, st, ctl, code): continue
        out.append((f'{label}#{tag}@{c:#x}', st, ctl, code))
    return out

def bahs_variations(d, label, taken, region):
    """The variations of an agl BAHS file's programs, for var_pairs. The table area holds a binary array (u32 byte size, u32 count, then per binary a record: u32 record size, u32 kind
    (0 vertex, 1 fragment, 3 compute), two u32, the 16-byte entry bahs_shaders reads) and right after it a program array (u32 byte size, u32 count, then per program: u32 record size,
    u32 name length, u32 stage mask, u32 index of its first binary, its name, its macros). A program's binaries run from its first index to the next program's; the n-th vertex binary
    and the n-th fragment binary in that range are one variation. Breath of the Wild: 109 of the 543 pairs drawn on a cold start in Zora's Domain came from these files, and none was in
    shader_pairs.tsv, which paired only BNSH variations. When both arrays read back and every binary was found, also return stray scan hits inside the binary array"""
    if not taken: return
    arr = min(taken) - 0x18
    if arr < 0x20: return
    asz, acnt = struct.unpack_from('<II', d, arr)
    if arr + asz + 8 > len(d) or acnt < len(taken) - max(1, len(taken) // 100): return
    o, recs = arr + 8, []
    for _ in range(acnt):
        if o + 0x20 > arr + asz: return
        rs, kind = struct.unpack_from('<II', d, o)
        if rs < 0x20: return
        recs.append((o + 0x10, kind)); o += rs
    # every entry bahs_shaders took is a record's, but for a stray match of its scan (Donkey Kong Bananza's agl_common: 1,556 taken, 1,555 records): up to 1 % may lie
    # outside the array; only the records' entries are paired
    stray = taken.keys() - {a for a, _ in recs}
    if o != arr + asz or len(stray) > max(1, len(taken) // 100): return
    psz, pcnt = struct.unpack_from('<II', d, o)
    if o + psz > len(d) or not pcnt: return
    q, bases = o + 8, []
    for _ in range(pcnt):
        if q + 16 > o + psz: return
        rs, _nl, _mask, base = struct.unpack_from('<IIII', d, q)
        if rs < 16 or base > acnt or (bases and base < bases[-1]): return
        bases.append(base); q += rs
    if q != o + psz: return
    bases.append(acnt)
    # NVN2 kinds 4 (task) and 5 (mesh) pair the same way: Mario Kart World 1.8.0's DrivePassShaderDefault.sharcb holds its programs as (fragment, task, mesh) or
    # (fragment, mesh) per variation, which var_pairs turns into task -> mesh and mesh -> fragment pairs (the mesh's per-primitive outputs, mesh_facts)
    for p in range(pcnt):
        seen = collections.Counter()
        for i in range(bases[p], bases[p + 1]):
            a, k = recs[i]
            if a in taken and (k in (0, 1, 4, 5) or taken[a][1] in ('gs', 'hs', 'ds')):
                BAHS_VAR[f'{label}#BAHS@{a:#x}'] = f'{label}#BAHS#prog{p}#var{seen[k]}'
            seen[k] += 1
    # A record has one entry, at +0x10. Later words can pass the same checks, even outside any control header. Only trust complete tables before the code region.
    if stray and len(taken) - len(stray) == acnt and bases[0] == 0 and q <= region:
        return {a for a in stray if a + 16 <= arr + asz}
