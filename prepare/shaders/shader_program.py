"""NVN program layout, validation, keys and retained scan records."""
import collections, hashlib, itertools, re, shader_key, split_config, struct, zlib
from archive_fields import red
from decomp import zlib_block
from shader_key import CTL_MAGIC, compute_key, compute_layout, ctl_len, nvn2_ctl


# Code area: 0x30 header + (graphics) 0x50 SPH + instructions; header magic 0x12345678 for graphics, 0x12345679 for compute. The control section starts with 0x98761234, +0x704 = code area length,
#   +0x700 = start of the c1 constant segment within the code area; for compute +0x748 thread group xyz (u32 ×3), +0x754 shared memory bytes (checked one by one against PC reflection on D2R's 22 compute shaders).
# Stage: BNSH uses the stage slot; BAHS uses bits 10..13 of SPH word 0 (1 vertex 2 hull 3 domain 4 geometry 5 pixel), and a compute header means compute.
# Key = sha256(first 0x880 bytes of the control section (its own length when control +0x20 says it is shorter, see ctl_len) + code area)[:16], the same as the host's prog_get: in this game many shaders share a control section but differ in code
#   (SecredUber's 16600 stage shaders have only 3079 distinct control sections, with 6367 cases of same control, different code), so hashing the control alone picks the wrong library.

GFX_MAGIC, CS_MAGIC = bytes.fromhex('78563412'), bytes.fromhex('79563412')
STAGES = ['vs', 'hs', 'ds', 'gs', 'ps', 'cs']
# An NVN2 BNSH program has stage slots past those six: 7 holds the task shader and 8 the mesh shader (The Legend of Zelda: Ocarina of Time's Model and Foliage .bfsha,
# 1,699 task and 1,739 mesh shaders; read from the six slots alone, every mesh-shaded draw was missing from the map and dropped). Slot 6 holds Nintendo Switch 2 Welcome Tour's ray tracing shader, which is left out (bnsh_shaders)
NVN2_SLOTS = [None, None, None]
SPH_STAGE = {1: 'vs', 2: 'hs', 3: 'ds', 4: 'gs', 5: 'ps'}
def sph_stage(code):
    """A graphics code area's stage from its SPH word 0: shader type in bits 10..13. Catherine: Full Body's GLSLC (SDK 8.2.1, GPU code version 1.15) writes 0 there in every vertex shader
    (word 0 = 0x0061: SPH type 1 VTG, version 3), in its shaders_binary files and in what it compiles at run time, where every other game's vertex shaders have 1 (0x0461); the translator's ShaderHeader
    reads a graphics header's 0 as a vertex shader as well, so it is one here"""
    if len(code) < 0x34: return None   # shorter than the header and SPH word 0
    w = struct.unpack_from('<I', code, 0x30)[0]
    return 'vs' if (w >> 10) & 0xf == 0 and w & 0x1f == 1 else SPH_STAGE.get((w >> 10) & 0xf)
STAGE_NAME = {'vs': 'vertex', 'hs': 'hull', 'ds': 'domain', 'gs': 'geometry', 'ps': 'pixel', 'cs': 'compute', 'ts': 'task', 'ms': 'mesh'}   # shader_map.tsv column 3 (task / mesh: NVN2 only)

def key_ctl(ctl): return shader_key.key_ctl(ctl, split_config.KEY_SKIP)

def skey(ctl, code, layout=False): return shader_key.skey(ctl, code, layout, split_config.KEY_SKIP)


def matches_key(key, ctl, code):
    base = skey(ctl, code)
    return base == key or compute_key(base, ctl) == key

def comparison_ctl(ctl):
    """Keep the key's control bytes and check unknown data beyond them too. A Maxwell
    control can include a listing of the program (+0x14 offset, +0x18 byte count).
    The translator reads the separate code area, including c1, never that text."""
    if nvn2_ctl(ctl): return b'N' + key_ctl(ctl)
    n = struct.unpack_from('<I', ctl, 0x20)[0] if len(ctl) >= 0x24 else len(ctl)
    c = bytes(ctl[:n] if 0x760 <= n <= len(ctl) else ctl)
    tag = b'C'
    if 0x880 < n <= len(ctl):
        start, size = struct.unpack_from('<II', ctl, 0x14)
        end = start + size
        if 0x760 <= start and 0x880 < end <= n and re.fullmatch(rb'!!NV[\t\r\n -~]*', c[start:end]):
            # Ignore only the unkeyed part of the listing. Keep any bytes after it.
            tag, c = b'A', c[:max(start, 0x880)] + c[end:]
    o, ln = split_config.KEY_SKIP
    return tag + (c[:o] + c[o + ln:] if ln and o + ln <= len(c) else c)

def same_shader(a, b):
    (ca, ka), (cb, kb) = a, b
    return ka == kb and comparison_ctl(ca) == comparison_ctl(cb)

def shader_sig(ctl, code):
    """same_shader as a digest, so even a copy discarded by KEEP can still be compared."""
    c = comparison_ctl(ctl)
    h = hashlib.sha256(struct.pack('<QQ', len(code), len(c)))
    h.update(code); h.update(c)
    return h.digest()

def package_record(ctl, code, layout=False):
    """A shader's record in the package: 'BTCDBTCD', +0x28 control length, +0x2c code length, padded to 0x38, then the code area and the control section"""
    rec = bytearray(b'BTCDBTCD' + bytes(0x30)); struct.pack_into('<2I', rec, 0x28, len(ctl), len(code)); rec += code; rec += ctl
    if layout: rec[8:12] = b'CSL1'   # rederive the layout key even when the package is reordered
    return rec

EMPTY_RECORD = b'BTCDBTCD' + bytes(0x30)   # a shader whose code the package does not keep (DM_SPLIT_SELECTED): no code area, no control section; it keeps the map's numbering

def record_problem(ctl, code):
    """Why the shader's record would not read back as one record (dmsh_build.py cuts the package at each 'BTCDBTCD' and the record at the control magic), or None"""
    # No need to assemble a copy. Zero padding surrounds the two lengths. Neither marker can straddle
    # the start of a control section (its first four bytes are CTL_MAGIC, which has no self-overlap).
    sizes = struct.pack('<2I', len(ctl), len(code))
    if ctl[:4] != CTL_MAGIC or CTL_MAGIC in sizes or re.search(CTL_MAGIC, code): return 'the control magic appears in the code area, dmsh_build would split the record wrongly'
    if b'BTCDBTCD' in sizes or re.search(b'BTCDBTCD', code) or re.search(b'BTCDBTCD', ctl): return 'the record separator appears inside the record'
    return None

CODE_HEAD = 0x80   # the SPH input map stays directly readable, as in a selected split
COMPACT_MIN, COMPACT_MAX = 4096, 8 << 20

def entry_code(v):
    """Expand one retained program at a time. Old checkpoints and uncompressed entries have three metadata fields."""
    code, meta = v[3], v[4]
    if len(meta) == 3: return code
    size = meta[3]
    if len(meta) != 4 or type(size) is not int or not COMPACT_MIN <= size <= COMPACT_MAX: raise ValueError('invalid saved shader length')
    tail = zlib_block(code[CODE_HEAD:], size - CODE_HEAD)
    if len(tail) != size - CODE_HEAD: raise ValueError('short saved shader')
    return code[:CODE_HEAD] + tail

def entry(where, st, ctl, code, key, sig=None):
    """One key's value in a scan's results: (where, stage, control section, code area, (shader_sig, record_problem, kept[, size before compression])). A shader whose code the package does not keep
    (KEEP) keeps only what the tables need of it: the first 0x80 bytes of its code area (a pixel shader's SPH input map: ps_inputs, mesh_facts) and of its control section
    (0x760 of a compute shader's: its thread group and shared memory). Task and mesh programs are kept whole (mesh_facts reads their code)"""
    meta = (shader_sig(ctl, code) if sig is None else sig, record_problem(ctl, code))
    if split_config.KEEP is not None and key not in split_config.KEEP and st not in ('ts', 'ms') and not (
            split_config.GENERIC and st == 'cs' and compute_key(key, ctl) in split_config.KEEP):
        return (where, st, ctl[:0x760 if st == 'cs' else CODE_HEAD], code[:CODE_HEAD], meta + (False,))
    ctl, code = bytes(ctl), bytes(code)
    meta += (True,)
    # A generated profile needs all programs until packaging. Compress before interning so neither a scan
    # nor its checkpoint retains the original as well. Mesh analysis needs arbitrary offsets in the code.
    if split_config.PREPARE_SCAN and split_config.KEEP is None and st not in ('ts', 'ms') and COMPACT_MIN <= len(code) <= COMPACT_MAX:
        tail = zlib.compress(memoryview(code)[CODE_HEAD:], 1)
        if CODE_HEAD + len(tail) <= len(code) * 7 // 8:
            meta += (len(code),)
            code = code[:CODE_HEAD] + tail
    if split_config.PREPARE_SCAN is not None and not split_config.IN_WORKER: ctl, code = _BYTES.setdefault(ctl, ctl), _BYTES.setdefault(code, code)   # as share_bytes, but before the file's end: a pack that repeats others' shaders takes no room
    return (where, st, ctl, code, meta)


def compute_rank(where):
    """For equivalent layouts prefer a reader over a scan hit, then base over add-on content."""
    return '#FOUND@' in where, where.startswith('/aoc/'), where

def collect_compute(layouts, v):
    layout = compute_layout(v[2])
    old = layouts.get(layout)
    if old is None or compute_rank(v[0]) < compute_rank(old[0]): layouts[layout] = v

def resolve_compute(keys, compute, qualified, bad):
    """Each distinct structured layout needs a runtime key. Wait for all jobs before resolving raw
    alternatives: a structured reader in another file may identify the layout. Never break a layout tie by order:
    a key that stays open is left out and added to bad, so one such shader does not stop the split (the layer can build it from the game's own control section)."""
    variants = {}
    for key, layouts in compute.items():
        copies = sorted(layouts.values(), key=lambda v: v[0])
        structured = [v for v in copies if '#FOUND@' not in v[0]]
        if len(structured) > 1:
            # Both controls are referenced by real records. No legacy entry may shadow either one.
            for v in structured:
                k = compute_key(key, v[2])
                if not k: red(f'invalid NVN2 compute layout for key {key} ({v[0]})')
                if k in keys or k in compute: red(f'NVN2 compute layout key {k} already in use')
                keys[k] = v
                qualified.add(k)
            del keys[key]
            variants[key] = copies
            continue
        candidates = structured or copies
        if len(candidates) != 1:
            detail = []
            for v in candidates[:2]:
                local, shared, driver = compute_layout(v[2])
                detail.append(f'{v[0]} local={local} shared={shared} driver={driver.hex()}')
            bad.append(f'ambiguous NVN2 compute layouts for key {key} ({" / ".join(detail)})')
            del keys[key]
            continue
        if len(copies) > 1: variants[key] = copies
        keys[key] = candidates[0]
    return variants

class Shaders:
    """The shaders a scan finds, one entry per key as they come (entry): the readers append (where, stage, control, code) here as to a list, and a copy of a key already
    found is compared and dropped at once instead of kept until the file ends (Pokopia's .fdata: 203,120 outputs, 125,950 keys). len() counts what was appended,
    as a list's would. A key found twice with other bytes ends the split (as uniq_keys did). .uniq: {key: entry}; .seen: (where, stage, key) of every one, for var_pairs.
    NVN2 compute duplicates can share a signature but need different translations. Keep one entry per layout in an optional sixth field until all jobs report."""
    def __init__(self): self.uniq, self.seen = {}, []
    def append(self, item):
        _, _, ctl, code = item
        self.add_hashed(item, skey(ctl, code), shader_sig(ctl, code))
    def add_hashed(self, item, key, sig):
        """gen_add already calculated both digests of this item to check for conflicts."""
        where, st, ctl, code = item
        self.seen.append((where, st, key))
        old = self.uniq.get(key)
        if old is None: self.uniq[key] = entry(where, st, ctl, code, key, sig)
        elif old[4][0] != sig: red(f'key {key} is the same but the control section or code area differs ({where})')
        elif split_config.GENERIC and st == old[1] == 'cs' and nvn2_ctl(ctl):
            if old[2] == ctl and len(old) == 5:
                if compute_rank(where) < compute_rank(old[0]): self.uniq[key] = (where, *old[1:])
                return
            layouts = old[5] if len(old) > 5 else {compute_layout(old[2]): old}
            # Share only equally complete copies. A selected layout can follow an omitted sibling.
            v = entry(where, st, ctl, code, key, sig)
            collect_compute(layouts, (where, st, v[2], old[3] if old[4][2:] == v[4][2:] else v[3], v[4]))
            self.uniq[key] = next(iter(layouts.values())) if len(layouts) == 1 else old[:5] + (layouts,)
    def extend(self, items):
        for x in items: self.append(x)
    def __iadd__(self, items): self.extend(items); return self
    def __len__(self): return len(self.seen)

def check(where, st, ctl, code):
    """control section and code area consistent; returns the reason if not"""
    if ctl[:4] != CTL_MAGIC or len(ctl) < 0x24 or len(ctl) < ctl_len(ctl): return 'bad control section'
    if nvn2_ctl(ctl):   # NVN2: Ampere code, a 0x80-byte SPH and no code header; the control section names the code area's length at +0x44 (dmsh_ampere.py)
        return None if struct.unpack_from('<I', ctl, 0x44)[0] == len(code) else 'control +0x44 does not match the code area length'
    # a compute code area may have no header (SDK 10's Super Mario 3D World + Bowser's Fury and D2R: instructions start at +0; dmsh_build strips only a 0x12345679 header)
    if st == 'cs' and code[:4] in (CS_MAGIC, GFX_MAGIC) and code[:4] != CS_MAGIC or st != 'cs' and code[:4] != GFX_MAGIC: return 'code area header magic does not match the stage'
    if struct.unpack_from('<I', ctl, 0x704)[0] != len(code): return 'control +0x704 does not match the code area length'
    return None

NVN2_CTL_STAGE = {5: 'cs', 6: 'ts', 7: 'ms'}   # NVN2 control +0x56: 0 vertex, 1 pixel, 5 compute, 6 task, 7 mesh
def nvn2_stage(ctl, code):
    """An NVN2 shader's stage: compute, task and mesh by the control section's stage byte (+0x56), else the SPH at the code area's start (no code header). A task or mesh
    code area carries an SPH that says vertex or domain (Mario Kart World 1.8.0: 7 task programs as vertex, 19 mesh programs as vertex or domain), so the SPH alone files
    them under the wrong stage (docs/reference/shaders.md "NVN2 task and mesh programs filed under their SPH's stage")"""
    if len(ctl) > 0x56 and ctl[0x56] in NVN2_CTL_STAGE: return NVN2_CTL_STAGE[ctl[0x56]]
    return sph_stage(bytes(0x30) + code[:4]) if len(code) >= 4 else None

def nvn2_ray(ctl): return nvn2_ctl(ctl) and len(ctl) > 0x56 and ctl[0x56] == 8   # a ray tracing shader (Welcome Tour's gfxshaderrt, Sage's modules)

def glslc_stage(ctl, code):
    """A GLSLC output's stage, from its code area's header (graphics: the SPH's stage bits), or compute when the code has no header and the control's thread group (+0x748) is filled"""
    if nvn2_ctl(ctl): return nvn2_stage(ctl, code)
    headerless_cs = code[:4] not in (CS_MAGIC, GFX_MAGIC) and len(ctl) >= 0x754 and all(struct.unpack_from('<3I', ctl, 0x748))
    return 'cs' if code[:4] == CS_MAGIC or headerless_cs else sph_stage(code) if code[:4] == GFX_MAGIC and len(code) >= 0x34 else None

NV_STAGES = ['vs', 'ps', 'gs', 'hs', 'ds', 'cs']   # NVN stage order

def ps_inputs(code):
    """Generic attributes a pixel shader reads: SPH words 6–13 are the input map, 8 bits for each of the 32 attributes (the SPH's ImapTypes), non-zero = read; the translated MSL inputs are exactly user(locn<attribute>).
    The SPH follows NVN's 0x30-byte code header; NVN2 code has no header, so its SPH starts the code area (as mesh_facts reads its pixel shaders' input map from byte 0x18)"""
    sph = 0x30 if code[:4] == GFX_MAGIC else 0
    return {i for i in range(32) if struct.unpack_from('<I', code, sph + 4 * (6 + (i >> 2)))[0] >> ((i & 3) * 8) & 0xff}

def vs_outputs(code):
    """Generic attributes a vertex shader writes: the SPH's OmapGenericVector (byte 0x36), 4 bits for each of the 32 attributes, non-zero = written (header or not: ps_inputs)"""
    omap = (0x30 if code[:4] == GFX_MAGIC else 0) + 0x36
    return {i for i in range(32) if code[omap + (i >> 1)] >> ((i & 1) * 4) & 15}

def pixel_input_cover(shaders):
    """{pixel key: code} → a deterministic greedy cover of their generic inputs; ties take the smaller key."""
    ins = {k: ps_inputs(code) for k, code in shaders.items()}
    left, cover = set().union(*ins.values()) if ins else set(), []
    while left:
        k = min(ins, key=lambda k: (-len(ins[k] & left), k)); cover.append(k); left -= ins[k]
    return cover

def mesh_facts(key, st, ctl, code, keys, mesh_pairs, rejected=None):
    """The translator's layout of an NVN2 task / mesh program (dmsh_xlate job "mesh", StructuredIr/MeshShaderInfo.cs; after nx2_split.py, MIT):
    "local" the workgroup (control +0x58 threads), "mesh" [max vertices (+0x60), max primitives (+0x62), task memory bytes (+0x5a), the per-vertex planes, then -1 and the
    per-primitive values]. The planes come from the SPH's output map in attribute order (byte 0x35 bit 3 the point size, bits 4..7 position x y z w, from byte 0x36 the
    generic vectors, 4 bits each): code 132 the point size, 0..3 position, 4 + 4 g + c generic g component c. "mesh_topology" the vertices per output primitive
    (control +0x5f) when it is not 3 (triangles, the translator's default): 1 for points (Zelda: Ocarina of Time's five point meshes, one index byte per primitive;
    lines are not seen and refused). The per-primitive values are the output map of the program's second header, at control +0x64 in the code area (0: none;
    a geometry-type header, which NVK reads as a passthrough geometry stage's for per-primitive attributes; after pahorema/kartnative docs/reference/shaders-sm86.md, MIT).
    Each pixel shader can consume a subset of the per-primitive outputs. Those inputs must be flat (pixel SPH from byte 0x18, 2 bits per component, 1 = flat).
    Flat inputs may also come from per-vertex planes. A task program has [0, 0, task memory bytes].
    "pair": the mesh's pixel shaders / the task's mesh programs, for the library build"""
    def warn(reason, why):   # one program's layout not understood: a red line, and no layout (the translator then refuses it), not the end of the split
        if rejected is not None: rejected[key] = (st, reason)
        print(f'[RED] {st} program {key}: {why}', flush=True); return {'local': [max(threads, 1), 1, 1], 'shared': 0, 'pair': pairs}
    threads, payload = struct.unpack_from('<HH', ctl, 0x58); maxv, maxp = struct.unpack_from('<HH', ctl, 0x60)
    pairs = sorted(b for a, b, t in mesh_pairs if a == key)
    if not threads: return warn('threads', 'control +0x58 thread count is 0')
    if st == 'ts': return {'local': [threads, 1, 1], 'shared': 0, 'mesh': [0, 0, payload], 'pair': pairs}
    # the planes follow the output map in attribute order, one plane per output component: the point size (byte 0x35 bit 3, attribute 0x6c: Ocarina of Time's
    # point meshes store it in plane 0, before position), position and the generic vectors. Any other output-map bit (the other system values before position at
    # 0x30..0x35 bits 0..2, colours after the generics) would be a plane whose meaning is not known and shift every one after it: none in Mario
    # Kart World 1.8.0's 19 mesh programs or Ocarina of Time's 500. Clip distances (byte 0x48, attributes 0x2c0 on) are planes after the generics, below
    if any(code[0x30:0x35]) or code[0x35] & 0x7 or any(code[0x46:0x48]) or any(code[0x49:0x50]):
        return warn('vertex outputs', 'its SPH output map has outputs besides the point size, position, the generic vectors and clip distances, whose planes are not known: '
                    f'bytes 0x30..0x35 {code[0x30:0x36].hex()}, 0x46..0x4f {code[0x46:0x50].hex()}')
    topology = ctl[0x5f]
    if topology not in (1, 3): return warn('topology', f'control +0x5f output topology {topology} (vertices per primitive) is neither points (1) nor triangles (3)')
    planes = [132] * (code[0x35] >> 3 & 1) + [c for c in range(4) if code[0x35] >> (4 + c) & 1] + [4 + i for i in range(128) if code[0x36 + i // 8] >> (i % 8) & 1]
    second = struct.unpack_from('<I', ctl, 0x64)[0]
    if second and len(code) < second + 0x50: return warn('header offset', f'control +0x64 {second:#x} is past its code area ({len(code):#x} bytes)')
    h = code[second:second + 0x50] if second else bytes(0x50)
    if any(h[0x30:0x35]) or h[0x35] & 0xe or any(h[0x46:0x50]): return warn('primitive outputs', 'its per-primitive header has outputs besides primitive ID, position and the generic vectors')
    prim = tuple(c for c in range(4) if h[0x35] >> (4 + c) & 1) + tuple(4 + i for i in range(128) if h[0x36 + i // 8] >> (i % 8) & 1)
    reads = set()
    for ps in pairs:
        pcode = keys[ps][3] if ps in keys else b''
        if len(pcode) < 0x38: continue
        missing, interpolated = [], []
        for i in range(128):
            mode = (pcode[0x18 + i // 4] >> (i % 4 * 2)) & 3
            if not mode: continue
            reads.add(i // 4)
            if mode == 1 and 4 + i not in planes and 4 + i not in prim: missing.append(4 + i)
            if mode != 1 and 4 + i in prim: interpolated.append(4 + i)
        if missing: print(f'[RED] mesh program {key}: pixel shader {ps} reads unwritten flat components {missing}', flush=True)
        if interpolated: print(f'[RED] mesh program {key}: pixel shader {ps} interpolates per-primitive components {interpolated}', flush=True)
    # Clip distances: the program stores each to a plane of its own after the generics, so a layout without those planes is wrong and the program was refused (every
    # one of Yoshi and the Mysterious Book's 5,041). The translator has no such output, so they take a generic location that neither the mesh nor its pixel shaders use:
    # the program draws, and nothing is clipped. After 2dd9b4b15 (GPL-3.0-or-later). PrimitiveId takes a free location at run time (vka_memu_spv.c), left for it
    clip = [i for i in range(8) if code[0x48] >> i & 1]
    if clip:
        used = {(c - 4) // 4 for c in planes + list(prim) if 4 <= c < 132} | reads
        spare, slots = max(used, default=-1) + 1, (len(clip) + 3) // 4
        if spare + slots > 32 or len(used) + slots + (h[0x35] & 1) > 32: return warn('clip distance location', f'its {len(clip)} clip distances find no free generic location')
        planes += [4 + 4 * spare + i for i in range(len(clip))]
        print(f'mesh program {key}: clip distance {", ".join(map(str, clip))} not applied (what it cuts off stays visible)', flush=True)
    layout = [maxv, maxp, payload, *planes]
    # Attribute 0x60 is PrimitiveId. It occupies a plane before the generic values and has no generic location.
    if h[0x35] & 1: prim = (-4, *prim)
    if prim: layout += [-1, *prim]
    # -2: generic vectors the pixel shaders read that the mesh writes neither per vertex nor per primitive, given as (0, 0, 0, 1) like a vertex shader's padded outputs
    have = {(c - 4) // 4 for c in planes + list(prim) if 4 <= c < 132}
    pad = sorted(reads - have)
    if pad: layout += [-2, *pad]
    return {'local': [threads, 1, 1], 'shared': 0, 'mesh': layout, **({'mesh_topology': topology} if topology != 3 else {}), 'pair': pairs}

def var_pairs(found):
    """(vertex key, pixel key) within the same BNSH variation; (vertex key, pixel key, 'bahs') within the same BAHS program variation (bahs_variations).
    The tables stay separate; dmsh_build.py pads against both, as the pipeline prebuild uses both. found: a list of (where, stage, control, code), or a Shaders"""
    return stage_pairs(found.seen if isinstance(found, Shaders) else ((w, s, skey(c, k)) for w, s, c, k in found))

def stage_pairs(seen):
    """Pair stages by variation. Five keys (vertex, geometry, hull, domain, pixel) go only to stage-programs.tsv.
    Disputed ZIP stages carry (key, shader_sig) in place of the key alone."""
    var = collections.defaultdict(dict)
    for where, st, key in seen:
        g = where if '#var' in where else BAHS_VAR.get(where)
        if g: var[g][st] = key
    out = {(v['vs'], v['ps']) + (('bahs',) if '#BAHS#prog' in g else ()) for g, v in var.items() if 'vs' in v and 'ps' in v}
    out.update(tuple(v.get(s, '0') for s in ('vs', 'gs', 'hs', 'ds', 'ps')) for v in var.values()
               if 'vs' in v and ('gs' in v or 'ds' in v) and ('hs' not in v or 'ds' in v))
    out |= {(v['ms'], v['ps'], 'mesh') for v in var.values() if 'ms' in v and 'ps' in v}   # NVN2 mesh -> pixel, task -> mesh (kept out of the vertex tables: mesh_facts)
    return out | {(v['ts'], v['ms'], 'task') for v in var.values() if 'ts' in v and 'ms' in v}

def program_keys(p):
    return (k for k in (p if len(p) == 5 else p[:2]) if k != '0')

BAHS_VAR = {}   # BAHS entry label → the program variation it belongs to (bahs_variations; var_pairs pairs by it)

def uniq_keys(found):
    """{key: entry} of the first copy of each key (a Shaders, or a list of (where, stage, control, code))"""
    if isinstance(found, Shaders): return found.uniq
    s = Shaders(); s.extend(found); return s.uniq

def last_put(uniq, key, v):
    """Main, captured shaders and shared archives take the last record, within each compute layout."""
    old = uniq.get(key)
    if split_config.GENERIC and old and old[1] == v[1] == 'cs' and nvn2_ctl(v[2]) and old[4][0] == v[4][0]:
        layouts = old[5] if len(old) > 5 else {compute_layout(old[2]): old}
        layouts[compute_layout(v[2])] = v
        if len(layouts) > 1: v = v + (layouts,)
    uniq[key] = v

def last_entries(found):
    uniq = {}
    for w, s, c, code in found:
        key = skey(c, code)
        last_put(uniq, key, entry(w, s, c, code, key))
    return uniq

_BYTES = {}   # share_bytes' control sections and code areas, each once for the process (the phone's runner drops this module after each run)

def share_bytes(results):
    """results (scan_file's, in place) with each control section and code area an earlier result holds replaced by that same object: bytes found in many files are
    held once. Metroid Prime 4's packs repeat their material programs (2.0 GB held file by file over its 14 raw packs, 0.95 GB once), and the phone's split keeps
    every result in one process until the package is written (Android ended it at 3.3 and 4.1 GB)"""
    for r in results:
        uniq = r[1] if isinstance(r, tuple) and len(r) > 1 else None
        if isinstance(uniq, dict):
            for k, v in uniq.items():
                if len(v) > 3: uniq[k] = (v[0], v[1], _BYTES.setdefault(v[2], v[2]), _BYTES.setdefault(v[3], v[3]), *v[4:])
    return results

SINGLE_STAGE = ('#FOUND@', '#NNDX', '#GLSLC@', '#VIPER', '#UE', '#MTSPK@', '#MGFX@', '#NLG', '#PGSO', '#RAW@', '#TFXO@', '#NEEDLE@', '#SNOWDROP@', '#PHYRE@', '#SUMO@', '#NVNSH@')   # sources whose every shader is a program of one stage: GLSLC outputs, Unreal's shader records, MT Framework's shader package (BNSH variations, Unity programs, MSHD and SDF pair theirs);
# Unreal Engine 3's shader caches (ue3_shaders, '#UE3@'); MonoGame's effects, whose passes may name no vertex shader and keep the one bound (Celeste: 10 of its 13 effects draw through SpriteBatch's vertex shader, which is in main); Next Level Games'
# archives (Luigi's Mansion 3 makes 5,317 programs of one stage each at boot); PlatinumGames' shader objects (Bayonetta 3: one stage each, pg_shader); control sections loose in main
# (Advance Wars 1+2: Re-Boot Camp's Bink shaders, raw_shaders), which no file pairs; YEBIS's effect file (tfxo_shaders); and Sumo's Ninty_NX descriptors and NVNsh records, one stage
# each (Team Sonic Racing: 2,116 vertex and 2,399 pixel programs, sumo_shaders); the generic finder's lone control sections ('#FOUND@', gen_loose: a record of
# several stages is '#var'); and Level-5's NNDXDHSC objects, one stage each (nndx_shader)
def separable_pairs(keys):
    """Single-stage programs (13 Sentinels: each GLSLC output becomes a program with one stage, and BindProgram's stage bits combine vertex and pixel programs per draw; Unreal combines its shaders per draw
    from the pipeline state) have their real pairs only at draw time. vs_pad uses only the union of the locations the paired pixel shaders read, so every single-stage vertex shader is paired with
    a "cover": the fewest pixel shaders whose read locations together equal those of all pixel shaders (greedy, ties go to the smaller key); padded that way, a vertex shader links with any pixel shader.
    All pairs would be 376 × 375 rows; the cover needs a few rows × 376. No single-stage vertex shader, no cover"""
    single = [v for v in keys if keys[v][1] == 'vs' and any(s in keys[v][0] for s in SINGLE_STAGE) and '#var' not in keys[v][0]]   # '#var': a GLSLC output of several stages (glslc_program)
    if not single: return set(), []
    cover = pixel_input_cover({k: v[3] for k, v in keys.items() if v[1] == 'ps'})
    return {(v, p) for v in single for p in cover}, cover

FIT_PAIRS = 20000   # ponytail: a ceiling on guessed pairs (a part takes about 30 ms of the Thor's time); parts that do not depend on the other stage's bindings would need no pairs at all
def fitting_pairs(keys, limit=FIT_PAIRS):
    """Single-stage programs → {(vertex key, pixel key)} the game can draw with, for the shader parts made before play (source-programs.tsv; not the padding tables): the pixel shader reads
    only what the vertex shader writes. True of 2,733 of 2,740 pairs that Ocarina of Time's and Mario Kart World's files name (22 December 2026). Past the limit every shader gets its closest
    partner first (a part is stored per shader and binding layout, which most pairs of one shader share), then the pairs that leave the fewest outputs unread; what is left out is printed"""
    by = {'vs': collections.defaultdict(list), 'ps': collections.defaultdict(list)}
    for k in sorted(keys):
        where, st, _, code = keys[k][:4]
        if st in by and len(code) >= 0x80 and any(s in where for s in SINGLE_STAGE) and '#var' not in where:   # (0x80: both headers; a cut-off shader is no reason to stop)
            by[st][frozenset(vs_outputs(code) if st == 'vs' else ps_inputs(code))].append(k)
    fits = sorted(((len(o - i), vs, ps) for o, vs in by['vs'].items() for i, ps in by['ps'].items() if i <= o), key=lambda f: f[0])   # (stable: the keys' order decides ties)
    total = sum(len(vs) * len(ps) for _, vs, ps in fits)
    if total <= limit: return {(v, p) for _, vs, ps in fits for v in vs for p in ps}
    out = set(); seen = set()
    for _, vs, ps in fits:
        for i in range(max(len(vs), len(ps))):
            pair = vs[i % len(vs)], ps[i % len(ps)]
            if len(out) < limit and not seen.issuperset(pair): out.add(pair); seen.update(pair)
    for pair in (pair for _, vs, ps in fits for pair in itertools.product(vs, ps)):
        if len(out) >= limit: break
        out.add(pair)
    have = {k for _, vs, ps in fits for k in (*vs, *ps)}
    print(f'single-stage programs: {total:,} pairs fit, {total - len(out):,} past the limit of {limit:,} are not made before play; {len(have - seen):,} of {len(have):,} shaders are in none')
    return out
