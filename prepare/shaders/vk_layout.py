"""Vulkan stage ranges, resource classification, binding placement and reflection."""
import re
import dmsh_abi as abi, shader_job
from shader_library import VK
from spv_caps import subgroup_used
from spv_module import (CAPS, OP_ACCESS_CHAIN, OP_COPY_OBJECT, OP_IMAGE_TEXEL_POINTER, OP_IMAGE_WRITE, OP_IN_BOUNDS_ACCESS_CHAIN, OP_LOAD, SC_INPUT, SC_OUTPUT,
                        VK_COMBINED, VK_SAMPLED_IMAGE, VK_SAMPLER, VK_STORAGE_BUFFER, VK_STORAGE_IMAGE, VK_STORAGE_TEXEL,
                        VK_UNIFORM_BUFFER, VK_UNIFORM_TEXEL, block_rows, functions_named)


STAGE = {'vs': VK['STAGE_VS'], 'hs': VK['STAGE_TCS'], 'ds': VK['STAGE_TES'], 'gs': VK['STAGE_GS'], 'ps': VK['STAGE_FS'], 'cs': VK['STAGE_CS'], 'ts': VK['STAGE_TS'], 'ms': VK['STAGE_MS']}
BIND_RANGE = {**STAGE, 'cs': VK['STAGE_VS'], 'ts': VK['STAGE_TCS'], 'ms': VK['STAGE_VS']}   # the stage whose set-0 binding range a stage's bindings use (dmsh_abi_vk.h)
SSBO = {'vs': abi.C0_SSBO_VS, 'cs': abi.C0_SSBO_CS, 'gs': abi.C0_SSBO_GS, 'ps': abi.C0_SSBO_PS, 'ts': abi.C0_SSBO_TS, 'ms': abi.C0_SSBO_MS}


KIND = {abi.KIND_CBUF: 'CBUF', abi.KIND_C1: 'C1', abi.KIND_DRVCB: 'DRVCB', abi.KIND_SUPPORT: 'SUPPORT', abi.KIND_SBUF: 'SBUF', abi.KIND_SBUF_UBO: 'SBUF_UBO', abi.KIND_UBO_PTR: 'UBO_PTR',
        abi.KIND_TEX: 'TEX', abi.KIND_TBUF: 'TBUF', abi.KIND_IMG: 'IMG', abi.KIND_SAMP: 'SAMP', abi.KIND_SAMP_TEX: 'SAMP_TEX', abi.KIND_SAMP_ID: 'SAMP_ID', abi.KIND_TEX_UBO: 'TEX_UBO',
        abi.KIND_SAMP_UBO: 'SAMP_UBO', abi.KIND_TEX_C2A: 'TEX_C2A', abi.KIND_SAMP_C2A: 'SAMP_C2A', abi.KIND_TEX_POOL: 'TEX_POOL', abi.KIND_SAMP_POOL: 'SAMP_POOL',
        abi.KIND_GMEM_MAP: 'GMEM_MAP', abi.KIND_GMEM_LOG: 'GMEM_LOG', abi.KIND_SHARED_SPILL: 'SHARED_SPILL', abi.KIND_IMG_UBO: 'IMG_UBO', abi.KIND_UNKNOWN: 'UNKNOWN'}
KIND_NUM = {k: VK['KIND_' + v] for k, v in KIND.items()}
SLOT_KINDS = {abi.KIND_CBUF, abi.KIND_SAMP, abi.KIND_SAMP_TEX, abi.KIND_TEX, abi.KIND_IMG, abi.KIND_TBUF, abi.KIND_SBUF, abi.KIND_UBO_PTR, abi.KIND_SBUF_UBO, abi.KIND_TEX_UBO, abi.KIND_SAMP_UBO, abi.KIND_SAMP_ID,
              abi.KIND_IMG_UBO}
POOL_SUFFIX = '_cb0_40000000'   # a handle traced to no slot indexes the pools by its IDs (Program.cs QueryTextureArrayLengthFromPool)


def sampler_half(name, ut=None):
    """The sampler of a texture name, as dmsh_build.py reflect gives the MSL <name>Smplr member: (kind, reg, off)"""
    ut = ut or shader_job.decode_ubo_tex(name, push=True)
    if ut and ut[1][0] == 'c2': return abi.KIND_SAMP, ut[1][1], 0
    if ut: return (abi.KIND_SAMP_ID, ut[1][1], 0) if ut[1][0] == 'id' else (abi.KIND_SAMP_UBO, ut[1][0], ut[1][1])
    d = shader_job.decode_tex(name)
    if not d: return abi.KIND_UNKNOWN, None, 0
    t, s, ty = d
    if ty == 3: return abi.KIND_SAMP_ID, shader_job.const_sampler(name), 0
    return (abi.KIND_SAMP, s, 0) if ty else (abi.KIND_SAMP_TEX, t, 0)


def ubo_img(nm):
    """An image whose handle the game keeps in its own uniform buffer: <stage>_i<type>_cb<bank>_<handle> with bank 3..16 (c[3 + slot]), handle type 0 (one word,
    the low 20 bits the texture ID). Unreal Engine 5.6 on the Switch 2 keeps every image of its compute shaders there (Orbitals: cp_i_cb3_0_ … cp_i_cb3_E_, 2,820
    compute, 50 pixel and 1 vertex shader). → (uniform slot, byte offset), or None (dmsh_build.decode_tex reads bank 2's image slots)"""
    mm = re.match(r'[a-z]+_i\w*?_cb(\d+)_([0-9A-F]+)', nm)
    if not mm: return None
    bank, h = int(mm.group(1)), int(mm.group(2), 16)
    return (bank - 3, (h & 0x3fff) * 4) if (3 <= bank <= 16 or bank == abi.PUSH_BANK) and h >> 28 == 0 else None


def classify(stage, r, res, m):
    """A descriptor variable → its binding record (dict): the kind and slot from its name (dmsh_build.py reflect's rules, on the SPIR-V names the MSL members come from)"""
    nm, desc = r['name'], r['desc']
    e = {'name': nm, 'desc': desc, 'count': r['count'], 'reg': None, 'off': 0, 'skind': None, 'sreg': None, 'soff': None, 'flags': 0, 'dim': r['dim'], 'id': r['id'], 'tbind': r['binding']}
    texlike = desc in (VK_COMBINED, VK_SAMPLED_IMAGE, VK_UNIFORM_TEXEL, VK_STORAGE_IMAGE, VK_STORAGE_TEXEL, VK_SAMPLER)
    if nm == 'support_buffer': e['kind'] = abi.KIND_SUPPORT
    elif desc in (VK_UNIFORM_BUFFER,) and re.fullmatch(r'[a-z]+_c(\d+)', nm):
        n = int(re.fullmatch(r'[a-z]+_c(\d+)', nm).group(1))
        if 3 <= n <= 16: e.update(kind=abi.KIND_CBUF, reg=n - 3)
        else: e.update(kind=abi.KIND_C1 if n == 1 else abi.KIND_DRVCB, reg=n)
    elif desc == VK_STORAGE_BUFFER and re.fullmatch(r'[a-z]+_s(\d+)', nm):
        e.update(kind=abi.KIND_SBUF, index=int(re.fullmatch(r'[a-z]+_s(\d+)', nm).group(1)))
    elif texlike and nm.endswith(POOL_SUFFIX) and (r['count'] == 0 or r['count'] >= 33):
        e.update(kind=abi.KIND_SAMP_POOL if desc == VK_SAMPLER else abi.KIND_TEX_POOL)
        if desc not in (VK_SAMPLER, VK_SAMPLED_IMAGE): e['kind'] = abi.KIND_UNKNOWN   # a pool of combined or storage images: not in the ABI
    elif texlike and (ut := shader_job.decode_ubo_tex(nm, push=True, c2_sampler=desc in (VK_COMBINED, VK_SAMPLED_IMAGE, VK_SAMPLER, VK_UNIFORM_TEXEL))):
        if desc == VK_SAMPLER: e['kind'], e['reg'], e['off'] = sampler_half(nm, ut)
        else: e.update(kind=abi.KIND_TEX_UBO, reg=ut[0][0], off=ut[0][1])
    elif desc in (VK_STORAGE_IMAGE, VK_STORAGE_TEXEL) and (iu := ubo_img(nm)):
        e.update(kind=abi.KIND_IMG_UBO, reg=iu[0], off=iu[1])
    elif texlike and r['count'] > 1 and shader_job.c2_array(nm, 'array<'):
        off, soff = shader_job.c2_array(nm, 'array<')
        e.update(kind=abi.KIND_SAMP_C2A if desc == VK_SAMPLER else abi.KIND_TEX_C2A, off=off)
        if desc == VK_COMBINED: e.update(skind=abi.KIND_SAMP_C2A, soff=soff if soff is not None else 0xFFFF, off=off)
        elif soff is not None: e['soff'] = soff
    elif texlike:
        d = shader_job.decode_tex(nm)
        if not d: e['kind'] = abi.KIND_UNKNOWN
        elif desc == VK_SAMPLER:
            t, s, ty = d
            e.update(kind=abi.KIND_SAMP_ID, reg=shader_job.const_sampler(nm)) if ty == 3 else e.update(kind=abi.KIND_SAMP, reg=s) if ty else e.update(kind=abi.KIND_SAMP_TEX, reg=t)
        else:
            img = re.match(r'[a-z]+_i', nm)
            e.update(kind=abi.KIND_IMG if img else abi.KIND_TBUF if desc == VK_UNIFORM_TEXEL else abi.KIND_TEX, reg=d[0])
            if e['kind'] == abi.KIND_TEX and e['reg'] in res.get('fetch1d', ()): e['flags'] |= VK['BF_FETCH1D']
    else: e['kind'] = abi.KIND_UNKNOWN
    if desc == VK_COMBINED and e['kind'] in (abi.KIND_TEX, abi.KIND_TEX_UBO):
        e['skind'], e['sreg'], e['soff'] = sampler_half(nm)
    if desc in (VK_COMBINED, VK_SAMPLED_IMAGE, VK_SAMPLER) and e['kind'] in (abi.KIND_TEX, abi.KIND_SAMP):
        # A type-2 handle names its texture in c2 and its unshifted sampler ID in a game uniform.
        raw = re.fullmatch(r'[a-z]+_t\w*?_cb(\d+)_(2[0-9A-F]{7})(?:Smplr)?', nm)
        if raw:
            banks, handle = int(raw[1]), int(raw[2], 16)
            slot = (banks >> 16) - 4
            if banks & 0xffff == 2 and (0 <= slot < 14 or slot == abi.PUSH_BANK - 3):
                off = ((handle >> 14) & 0x3fff) * 4
                texture_off = (handle & 0x3fff) * 4
                if desc == VK_SAMPLER:
                    e.update(kind=abi.KIND_SAMP_UBO, reg=slot, off=off, soff=texture_off)
                else:
                    if r['count'] > 1: e.update(kind=abi.KIND_TEX_C2A, off=texture_off)
                    if desc == VK_COMBINED: e.update(skind=abi.KIND_SAMP_UBO, sreg=slot, soff=off)
                if desc != VK_SAMPLED_IMAGE: e['flags'] |= VK['BF_SAMP_RAW']
    return e


def storage_slots(stage, binds, res):
    """Storage buffers: the translator's binding → c0 offset → slot (dmsh_build.py reflect's second half)"""
    base = SSBO.get(stage)
    sb_sorted = sorted(res['sbufs'], key=lambda b: b['binding'])
    for e in binds:
        if e['kind'] != abi.KIND_SBUF: continue
        b = next((x for x in res['sbufs'] if x['binding'] == e['tbind']), None) or (sb_sorted[e['index']] if e['index'] < len(sb_sorted) else None)
        off = b['cb_offset'] * 4 if b and b['cb_slot'] == 0 else None
        if b and b['cb_slot'] == abi.GMEM_MAP_CB_SLOT and b['cb_offset'] == abi.SHARED_SPILL_CB_OFFSET:   # shared memory past ANSWERS shared_max (dmsh_abi_vk.h)
            e.update(kind=abi.KIND_SHARED_SPILL, flags=e['flags'] | VK['BF_RW']); continue
        if b and b['cb_slot'] == abi.GMEM_MAP_CB_SLOT:
            e['kind'] = abi.KIND_GMEM_LOG if b['cb_offset'] == abi.GMEM_LOG_CB_OFFSET else abi.KIND_GMEM_MAP
            if e['kind'] == abi.KIND_GMEM_LOG or any(re.search(r'operation "(Store|Atomic\w*)" traced to no storage buffer', n) for n in res.get('notes', ())): e['flags'] |= VK['BF_RW']
            continue
        if stage == 'cs' and off is not None and abi.C0_CS_UBO <= off < abi.C0_CS_UBO + abi.C0_ROW * abi.C0_CS_UBO_SLOTS and (off - abi.C0_CS_UBO) % abi.C0_ROW == 0:
            e.update(kind=abi.KIND_UBO_PTR, reg=(off - abi.C0_CS_UBO) // abi.C0_ROW)
        elif b and b['cb_slot'] >= 3: e.update(kind=abi.KIND_SBUF_UBO, reg=b['cb_slot'] - 3, off=b['cb_offset'] * 4)
        else: e['reg'] = (off - base) // abi.C0_ROW if off is not None and base is not None and 0 <= off - base < abi.C0_ROW * abi.C0_SSBO_SLOTS and (off - base) % abi.C0_ROW == 0 else None
        if b and b['flags'] & 1: e['flags'] |= VK['BF_RW']


def dim_byte(d):
    if not d: return 0
    v = d['dim'] & VK['DIM_MASK']
    if d['array']: v |= VK['DIM_ARRAY']
    if d['ms']: v |= VK['DIM_MS']
    if d['depth']: v |= VK['DIM_DEPTH']
    # Both numeric bits together are reserved for unsigned 64-bit storage images.
    if d['type'] and tuple(d['type']) == (64, 0): v |= VK['DIM_UINT'] | VK['DIM_SINT']
    elif d['type']: v |= VK['DIM_SINT'] if d['type'][1] else VK['DIM_UINT']
    return v


def _spill_order(e):
    # Only the first 64 bindings have bits in the saved integer-view masks. Keep float textures
    # and images there first, then those with a fixed type. A separate sampler has no image type.
    if e['desc'] in (VK_UNIFORM_BUFFER, VK_STORAGE_BUFFER): return 3
    if e['desc'] == VK_SAMPLER: return 2
    d = e.get('dim') or {}
    return int(bool(d.get('type') or d.get('depth')))


def place(stage, binds, m):
    """Set and binding of each record in the Vulkan ABI, written into the module"""
    width = VK['STAGE_BINDINGS']
    base = BIND_RANGE[stage] * width
    ordered = sorted(binds, key=lambda e: e['tbind'])
    pools = (abi.KIND_TEX_POOL, abi.KIND_SAMP_POOL)
    if len(ordered) > width and sum(e['kind'] not in pools for e in ordered) > width:
        ordered.sort(key=_spill_order)
    n = 0
    images = {}
    for e in ordered:
        if e['kind'] in pools:
            e['set'] = VK['SET_POOL']
            e['binding'] = VK['POOL_TEX_BINDING'] if e['kind'] == abi.KIND_TEX_POOL else VK['POOL_SAMP_BINDING']
            e['count'] = VK['POOL_TEX_COUNT'] if e['kind'] == abi.KIND_TEX_POOL else VK['POOL_SAMP_COUNT']
        else:
            if n == VK['MAX_DESCRIPTORS']: raise ValueError(f'more than {n} set-0 bindings in one stage')
            e['set'] = VK['SET_DRAW']
            e['binding'] = base + n if n < width else VK['OVERFLOW_BASE'] + BIND_RANGE[stage] + (n - width) * VK['OVERFLOW_STEP']
            n += 1
        m.set_binding(e['id'], e['set'], e['binding'])
        if e['kind'] in SLOT_KINDS and e.get('reg') is None: e['flags'] |= VK['BF_NOSLOT']
        if e['kind'] in (abi.KIND_IMG, abi.KIND_IMG_UBO): images[e['id']] = e
    if images: m_writes(m, images)


def m_writes(m, images):
    """Track each image's pointers and loaded values through descriptor array indexing."""
    for ins in m.ins:
        op = ins[0] & 0xffff
        if op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COPY_OBJECT, OP_LOAD):
            if ins[3] in images: images[ins[2]] = images[ins[3]]
        elif op == OP_IMAGE_WRITE and ins[1] in images:
            images[ins[1]]['flags'] |= VK['BF_RW']
        elif op == OP_IMAGE_TEXEL_POINTER and ins[3] in images:
            images[ins[3]]['flags'] |= VK['BF_RW'] | VK['BF_ATOMIC']


CAP_FLAGS = {'Float64': None, 'GeometryShaderPassthroughNV': 'F_NV_PASSTHROUGH', 'ShaderViewportMaskNV': 'F_NV_VIEWPORT', 'FragmentShaderPixelInterlockEXT': 'F_INTERLOCK',
             'FragmentShaderSampleInterlockEXT': 'F_INTERLOCK', 'FragmentShaderShadingRateInterlockEXT': 'F_INTERLOCK'}


def facts_of(key, stage, m, job, res, iout):
    caps = sorted(CAPS.get(c, str(c)) for c in set(m.caps))
    f = 0
    if job.get('early_fragment_tests'): f |= VK['F_EARLY_Z']
    if any('FP64 lowered' in n for n in res['notes']): f |= VK['F_SOFTFLOAT64']
    if subgroup_used(m): f |= VK['F_SUBGROUP']
    if job.get('tf'): f |= VK['F_TF']
    for c in caps:
        if CAP_FLAGS.get(c): f |= VK[CAP_FLAGS[c]]
    fn = functions_named(m)
    if 'dmsh_hmma16816_f16' in fn: f |= VK['F_HMMA']
    if job.get('no_facts'): f |= VK['F_NO_FACTS']
    vin = {}
    if stage == 'vs':
        for loc, (_, t) in m.io(SC_INPUT).items():
            # Indexed vertex attributes are declared as one array at a base location.
            # Vulkan binds each element as a separate vertex attribute.
            element, count = m.strip_arrays(t)
            vin.update((loc + i, element) for i in range(count))
    fout = {loc: t for loc, (_, t) in m.io(SC_OUTPUT).items()} if stage == 'ps' else {}
    def ty(t):
        it = m.int_type(m.scalar_of(t))
        return VK['TYPE_FLOAT'] if not it else VK['TYPE_SINT'] if it[1] else VK['TYPE_UINT']
    if iout - {l for l, t in fout.items() if ty(t) != VK['TYPE_FLOAT']}: f |= VK['F_INT_OUT']
    return {'flags': f, 'caps': caps, 'exts': sorted(set(m.exts)), 'vin': {l: ty(t) for l, t in vin.items()}, 'fout': {l: ty(t) for l, t in fout.items()},
            'hmma_fns': sorted(n for n in fn if 'mma' in n.lower())}


def drv_reads(binds, m):
    """Reads of the driver segments c0 / c2 and the push block: {bank: {'offsets': byte offsets read at constant indices (a row's component), 'dynamic': computed index}}"""
    out = {}
    for e in binds:
        if e['kind'] == abi.KIND_DRVCB:
            rows, dyn = block_rows(m, e['id'])
            out[str(e['reg'])] = {'offsets': rows, 'dynamic': dyn}
    return out
