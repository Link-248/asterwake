"""Apply the Vulkan passes, validate variants and reflect one shader."""
import json, os, struct
import dmsh_abi as abi
from shader_library import VK
from spv_bindless import nonuniform_arrays, pool_ubo_textures
from spv_caps import formatless_storage_caps, precise_minmax, strip_unused_caps, wide_image_atomics
from spv_direct import direct_raw_loads
from spv_gmem import loop_pool_search
from spv_images import txq_extra_components
from spv_io import (alpha_test, const_written_outputs, dual_source, gl_depth, init_outputs, int_outputs, integer_only_inputs,
                    per_primitive_inputs, private_viewport_mask, retype_outputs)
from spv_lds import HMMA_NAME, hmma_lds, shuffle_lds
from spv_loads import buffer_loads, cache_raw_loads
from spv_locals import promote_locals, scale_identity
from spv_module import (DEC_FLAT, DEC_LOCATION, DEC_SPEC_ID, Module, OP_ACCESS_CHAIN, OP_COPY_OBJECT, OP_EXECUTION_MODE,
                        OP_GROUP_NON_UNIFORM_SHUFFLE, OP_IN_BOUNDS_ACCESS_CHAIN, OP_LOAD, OP_TYPE_FLOAT, OP_TYPE_INT, SC_INPUT,
                        SC_OUTPUT, VK_STORAGE_BUFFER)
from spv_reduce import warp_reduces
from vk_layout import classify, drv_reads, facts_of, place, storage_slots
from vk_results import pack_module
from vk_tools import translate, validate, validation_failure


def bind_finish(read_record):
    global DUAL_WANT, MESH_PRIM, MESH_SHARED, PAIRS, PS_INPUTS, loc, pc_of
    from vk_state import DUAL_WANT, MESH_PRIM, MESH_SHARED, PAIRS, PS_INPUTS, loc, pc_of
    global _rec
    _rec = read_record


def readonly_storage(binds, res):
    """A write through another storage binding can alias a handle table."""
    if any(e['desc'] == VK_STORAGE_BUFFER and e['flags'] & VK['BF_RW'] for e in binds): return set()
    readonly = {b['binding'] for b in res['sbufs'] if not (b['flags'] & 1)}
    return {e['id'] for e in binds if e['desc'] == VK_STORAGE_BUFFER and e['tbind'] in readonly}


def set_domain_modes(m, rec):
    """Maxwell domain control v1 stores GL primitive, spacing and winding enums. NVN2 has a different layout."""
    ctl_size, code_size = struct.unpack_from('<2I', rec, 0x28)
    ctl = rec[0x38 + code_size:0x38 + code_size + ctl_size]
    if len(ctl) < 0x748 or struct.unpack_from('<II', ctl) != (0x98761234, 1): return
    prim, spacing, order = struct.unpack_from('<2I4xI', ctl, 0x738)
    groups = [({22, 24, 25}, {0x0004: 22, 0x0007: 24, 0x8e7a: 25}.get(prim)),
              ({1, 2, 3}, {0x0202: 1, 0x8e7c: 2, 0x8e7b: 3}.get(spacing)),
              ({4, 5}, {0x0900: 4, 0x0901: 5}.get(order))]
    for x in m.ins:
        if x[0] == (3 << 16 | OP_EXECUTION_MODE) and x[1] == m.entry[2]:
            for group, mode in groups:
                if x[2] in group and mode is not None: x[2] = mode
    m.index()


def shared_mesh_inputs(key, m):
    """One native mesh copy can serve all partners only when they agree on every consumed location."""
    ins = m.io(SC_INPUT)
    # io() keeps one variable per location. Never decorate just one of several component inputs.
    variables = [v for v in m.interface() if m.vars.get(v, (None, None))[1] == SC_INPUT and DEC_LOCATION in m.decos.get(v, {})]
    if len(variables) != len(ins):
        print(f'[RED] pixel shader {key}: multiple input variables share a location', flush=True)
        return []
    # Track whole and component loads. The interface may also list unused variables.
    roots = {v: loc for loc, (v, _) in ins.items()}
    reads = set()
    for x in m.ins:
        op = x[0] & 0xffff
        if op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COPY_OBJECT) and x[3] in roots:
            roots[x[2]] = roots[x[3]]
        elif op == OP_LOAD and x[3] in roots: reads.add(roots[x[3]])
    layouts = {frozenset(locs & reads) for locs in MESH_SHARED[key].values()}
    if len(layouts) != 1:
        print(f'[RED] pixel shader {key}: its mesh programs disagree on consumed per-primitive inputs', flush=True)
        return []
    locs = sorted(layouts.pop())
    for loc in locs:
        v, t = ins[loc]
        if DEC_FLAT not in m.decos[v] or m.op(m.scalar_of(t)) not in (OP_TYPE_FLOAT, OP_TYPE_INT):
            print(f'[RED] pixel shader {key}: per-primitive input {loc} needs a flat scalar or vector', flush=True)
            return []
    return locs


def integer_input_failure(message):
    reason = message.strip()
    if reason: return 'translation failed', ('integer-input retranslation: ' + reason)[:160], None
    return None   # no result to save, check storage just as for the first translation


def finish(key, w, job, c1):
    stage = job['stage']; sp = os.path.join(w, key + '.spv')
    with open(os.path.join(w, key + '.res.json')) as f: res = json.load(f)
    with open(sp, 'rb') as f: m = Module(f.read())
    if stage == 'ds' and job.get('arch') != 'sm86': set_domain_modes(m, _rec(*loc[key]))
    if stage == 'vs':   # inputs used only as integer bits: translated again with uint inputs, as the vertex input format's class must match
        extra = {l: t for l, t in integer_only_inputs(m).items() if l not in job['attr']}
        if extra:
            job = dict(job, attr={**job['attr'], **extra})
            rx = translate([job], w, 'int_' + key)
            if rx.returncode or not os.path.exists(sp): return integer_input_failure(rx.stderr)
            res = json.load(open(os.path.join(w, key + '.res.json'))); m = Module(open(sp, 'rb').read())
    vcull = stage == 'gs' and private_viewport_mask(m)   # before strip_unused_caps: the capability goes with the output
    try: wide_image_atomics(m)
    except ValueError as e: return 'wide image atomic failed', str(e)[:160], None
    dropped = strip_unused_caps(m)
    added = formatless_storage_caps(m)
    n_precise = precise_minmax(m)
    txq_extra_components(m)   # a size query's component past the image's dimensions (spv_images.py txq_extra_components)
    hmma = stage == 'cs' and hmma_lds(m)   # the HMMA helper's calls lowered at their sites, gathers shared (spv_lds.py hmma_lds)
    if not hmma: promote_locals(m)   # simplify GlobalToStorage helpers (binary search, CAS, branchless inPool) and promote single-store locals
    # the render-scale helpers' calls (the scales are always 1.0) replaced by their input (spv_locals.py scale_identity). After promote_locals: before it a helper
    # returns a load of the Function variable its parameter was stored to, not the parameter, and the pass matched none (Pokopia's af8f64d9f5542ef2: 0 calls replaced, 5,224 after)
    scale_identity(m)
    if not hmma: warp_reduces(m)   # a warp's reduction over 32 shuffles as the device's own (spv_reduce.py warp_reduces)
    if not hmma: loop_pool_search(m)   # the raw helpers' pool table search one loop of one step (spv_gmem.py loop_pool_search)
    pool_ubo_textures(m, abi.PUSH_BANK)   # preserve the dynamic UBO handle before the descriptor layout is assigned
    binds = [classify(stage, r, res, m) for r in m.resources()]
    storage_slots(stage, binds, res)
    try: place(stage, binds, m)
    except ValueError as e: return 'reflection failed', str(e)[:160], None
    tables, runs = {e['id'] for e in binds if e['kind'] == abi.KIND_GMEM_MAP}, {}
    if stage != 'vs' and not hmma: buffer_loads(m, tables)   # words read through a constant buffer's handle: the buffer looked up once (spv_loads.py buffer_loads)
    if not hmma: cache_raw_loads(m, tables, runs)   # the raw load helpers' runs read at once from the pool entry kept last (spv_loads.py cache_raw_loads)
    if stage == 'vs' and not hmma: direct_raw_loads(m, tables, runs)   # a straight main's loads read direct through entries found once a draw (spv_direct.py direct_raw_loads)
    pad = []
    if stage == 'vs':
        want_in = set().union(*[PS_INPUTS.get(p, set()) for p in PAIRS.get(key, ())]) if PAIRS.get(key) else set()
        pad = init_outputs(m, want_in)
    elif stage == 'ps': PS_INPUTS[key] = set(m.io(SC_INPUT))
    prim = per_primitive_inputs(m, MESH_PRIM[key]) if stage == 'ps' and key in MESH_PRIM else []
    gl = stage in ('vs', 'ds', 'gs') and gl_depth(m, VK['SPEC_GL_DEPTH'])
    if stage == 'ms':   # the translator adds the constant itself (job gl_depth_spec: a mesh program may not read its outputs back)
        gl = any(d.get(DEC_SPEC_ID) == [VK['SPEC_GL_DEPTH']] for d in m.decos.values())
    alpha = stage == 'ps' and alpha_test(m, VK['SPEC_ALPHA_FUNC'])
    nonuniform_arrays(m, readonly_storage(binds, res))
    mods = [(VK['MOD_BASE'], m.data())]
    iout = int_outputs(m) if stage == 'ps' else set()   # the same base module supplies both its variants and its flags
    uint_mask = 0; mesh_prim = []
    if stage == 'ps':   # the variants of the same module (dmsh_abi_vk.h DMSH_VK_MOD_*)
        mods_, uint_mask = ps_variants(key, m, iout)
        mods += mods_
        if key in MESH_SHARED:
            mesh_prim = shared_mesh_inputs(key, m)
            if mesh_prim:
                for variant, data in mods.copy():
                    copy = Module(data)
                    if per_primitive_inputs(copy, mesh_prim) != mesh_prim:
                        return 'reflection failed', f'mesh inputs differ in variant {variant}', None
                    mods.append((variant | VK['MOD_MESH'], copy.data()))
    if stage == 'cs' and m.had(OP_GROUP_NON_UNIFORM_SHUFFLE):   # no earlier pass adds shuffles: only copy a candidate for shuffle_lds
        for variant, keep in ((VK['MOD_SHUFFLE_LDS'], False), (VK['MOD_SHUFFLE_ROWS'], True))[:1 + (os.environ.get('DMSH_VK_ROWS') != '0')]:   # (0, the phone: not the modules only DM_VK_SHUFFLE_LDS=2 takes)
            x = m.copy()
            if shuffle_lds(x, VK['SHARED_MAX'], keep): mods.append((variant, x.data()))
    for variant, data in mods:
        err = validate(data, w, f'{key}_{variant}')
        if err: return validation_failure(err, variant, sp)
    fa = facts_of(key, stage, m, job, res, iout)
    if hmma: fa['flags'] |= VK['F_HMMA']; fa['hmma_fns'] = [HMMA_NAME]   # (lowered: the helper function is gone)
    if gl: fa['flags'] |= VK['F_GL_DEPTH']
    if alpha: fa['flags'] |= VK['F_ALPHA_TEST']
    if vcull: fa['flags'] |= VK['F_VIEWPORT_CULL']
    if prim or (stage == 'ms' and (res.get('mesh') or {}).get('primitive_locations')): fa['flags'] |= VK['F_MESH_PRIM']
    if mesh_prim:
        fa['flags'] |= VK['F_MESH_SHARED']
        fa['ps_mesh_prim'] = mesh_prim
    fa['uint_mask'] = uint_mask; fa['variants'] = [v for v, _ in mods]
    name, k = loc[key]
    shared = job.get('shared') or 0
    sp = res.get('shared_spill')   # shared memory moved to a storage buffer (Program.cs): the slice the shader addresses, and what stays in workgroup memory (the HMMA scratch)
    for e in binds:
        if e['kind'] == abi.KIND_SHARED_SPILL:
            if not sp: e['kind'] = abi.KIND_UNKNOWN; continue   # (the replay then refuses the shader)
            e['bytes'] = sp['bytes']; shared = sp['workgroup']
    refl = {'key': key, 'stage': stage, 'source': f'{name}#{k}', 'pc_paired': pc_of[key], 'c1': c1.hex(), 'local': job.get('local') or [1, 1, 1], 'shared': shared,
            'notes': res['notes'], 'vs_pad': pad, 'mesh': res.get('mesh'), 'ps_prim': prim, 'caps_dropped': dropped, 'caps_added': added, 'precise': n_precise, 'hmma_lds': hmma, 'drv_reads': drv_reads(binds, m), 'tf': job.get('tf'), **fa,
            'bindings': [{kk: v for kk, v in e.items() if kk not in ('id', 'tbind', 'index')} for e in binds]}
    loose = os.environ.get('DMSH_VK_LOOSE') == '1'
    return 'ok', '', (refl, [(variant, len(data), *pack_module(data), data if loose else None) for variant, data in mods])   # compressed here, in parallel


def ps_variants(key, m, iout):
    """A pixel shader's extra modules (dmsh_build.py fs_uint / fs_dual on SPIR-V): MOD_UINT when it writes an output from integer bits or only constants (a clear into an
    integer target), MOD_UINT_MIXED when it also writes float outputs (uint_mask: the integer ones), MOD_DUAL for the profile's dual_want.tsv shaders writing exactly
    colours 0 and 1. → ([(variant, SPIR-V)], uint_mask)"""
    out, mask = [], 0
    fl = {l for l, (_, t) in m.io(SC_OUTPUT).items() if not m.int_type(m.scalar_of(t))}
    from_int = iout & fl
    if from_int or const_written_outputs(m):
        u = m.copy()
        if retype_outputs(u, fl): out.append((VK['MOD_UINT'], u.data()))
        if from_int and fl - from_int:
            u = m.copy(); done = retype_outputs(u, from_int)
            if done: out.append((VK['MOD_UINT_MIXED'], u.data())); mask = sum(1 << l for l in done if l < 8)
    if key in DUAL_WANT:
        d = m.copy()
        if dual_source(d): out.append((VK['MOD_DUAL'], d.data()))
    return out, mask


def fin(key, bd, job, c1, xerr):
    """Only a missing module with no diagnostic is absent. A second vertex translation has its own diagnostic."""
    if key in xerr: return key, 'translation failed', xerr[key], None
    if not os.path.exists(os.path.join(bd, key + '.spv')): return None
    try:
        result = finish(key, bd, job, c1)
        return (key,) + result if result else None
    except (ValueError, KeyError, IndexError, StopIteration) as e: return key, 'reflection failed', f'{type(e).__name__}: {e}'[:160], None
