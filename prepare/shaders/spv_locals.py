"""Promote single-store function variables and eliminate identity scale calls."""
from spv_gmem import simplify_helpers
from spv_images import lower_image_offsets
from spv_module import (OP_ACCESS_CHAIN, OP_BRANCH, OP_BRANCH_CONDITIONAL, OP_COPY_OBJECT, OP_DECORATE, OP_EXT_INST, OP_FORD_EQUAL,
                        OP_FUNCTION_CALL, OP_FUNCTION_PARAMETER, OP_IN_BOUNDS_ACCESS_CHAIN, OP_LABEL, OP_LINES, OP_LOAD, OP_NAME,
                        OP_RETURN_VALUE, OP_STORE, OP_SWITCH, OP_TYPE_FLOAT, OP_VARIABLE, SC_FUNCTION, SC_UNIFORM, _OPERANDS, _dominance,
                        _remap_operands, _words, const_int, glsl_imports)


GLSL_FABS = 4
SUPPORT_RENDER_SCALE = 5   # Ryujinx's SupportBufferField.RenderScale: the support buffer struct's member of the render scales


def scale_identity(m):
    """Calls of the translator's render-scale helpers (Ryujinx HelperFunctionManager TexelFetchScale, TextureSizeUnscale; TexturePass inserts one a coordinate or size
    component of every texel fetch, image access and size query) replaced by their first argument. Each helper begins `if (render_scale[i] == 1.0) return input;`, and the
    support buffer's render scales are always 1.0 (dmsh_abi_vk.h DMSH_VK_KIND_SUPPORT; vka_bind.c vka_support_fill), so every call returns its input. The calls cost
    the driver's compiler, not the GPU: Pokopia's compute shader af8f64d9f5542ef2 walks a list with 2,612 dependent fetches, each scaled by two calls of a helper with a
    branch (5,224 calls, 1.6 MB of SPIR-V), and Qualcomm's compiler took 60-77 s on it, its memory maps past vm.max_map_count on System Driver v800.72 (the process aborted);
    without the calls, 3.7 s (docs/reference/memory.md "One driver compile can fill the process's memory maps alone"). A helper is recognised by its first block alone:
    a float loaded from the support buffer's render scales (or its absolute value) compared equal to 1.0, branching to a block that returns the first parameter, whose
    type is the function's result type. The helpers left without callers are removed. → calls replaced"""
    sup = {v for v, (ptr, sc) in m.vars.items() if m.names.get(v) == 'support_buffer' and sc == SC_UNIFORM}
    if not sup: return 0
    glsl = glsl_imports(m)
    ones = {c for c, (t, v) in m.consts.items() if m.op(t) == OP_TYPE_FLOAT and v == [0x3f800000]}
    helpers = set()
    for a, e in m.functions():
        x = m.ins[a]
        if x[2] == m.entry_function(): continue
        body = m.ins[a:e + 1]
        params = [y[2] for y in body if y[0] & 0xffff == OP_FUNCTION_PARAMETER]
        ptype = [y[1] for y in body if y[0] & 0xffff == OP_FUNCTION_PARAMETER]
        if not params or ptype[0] != x[1]: continue
        labels = [i for i, y in enumerate(body) if y[0] & 0xffff == OP_LABEL]
        if len(labels) < 2: continue
        first = body[labels[0] + 1:labels[1]]
        defs = {y[2]: y for y in first if len(y) > 2}
        term = first[-1] if first else None
        if not term or term[0] & 0xffff != OP_BRANCH_CONDITIONAL: continue
        cmp_ = defs.get(term[1])
        if not cmp_ or cmp_[0] & 0xffff != OP_FORD_EQUAL: continue
        def scale_load(v):
            y = defs.get(v)
            if y and y[0] & 0xffff == OP_EXT_INST and y[3] in glsl and y[4] == GLSL_FABS: y = defs.get(y[5])
            if not y or y[0] & 0xffff != OP_LOAD: return False
            ac = defs.get(y[3])
            return bool(ac) and ac[0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and ac[3] in sup and len(ac) > 4 and const_int(m, ac[4]) == SUPPORT_RENDER_SCALE
        if not ((cmp_[3] in ones and scale_load(cmp_[4])) or (cmp_[4] in ones and scale_load(cmp_[3]))): continue
        t = next((i for i in labels if body[i][1] == term[2]), None)
        if t is None or t + 1 >= len(body): continue
        ret = body[t + 1]
        if ret[0] & 0xffff != OP_RETURN_VALUE or ret[1] != params[0]: continue
        helpers.add(x[2])
    if not helpers: return 0
    n = 0
    for k, x in enumerate(m.ins):
        if x[0] & 0xffff == OP_FUNCTION_CALL and x[3] in helpers:
            m.ins[k] = [4 << 16 | OP_COPY_OBJECT, x[1], x[2], x[4]]; n += 1
    called = {x[3] for x in m.ins if x[0] & 0xffff == OP_FUNCTION_CALL}
    for f in helpers - called:
        a, e = m.function_range(f)
        del m.ins[a:e + 1]
        m.ins = [y for y in m.ins if not (y[0] & 0xffff == OP_NAME and y[1] == f)]
    m.index()
    return n


_RANGES = bytes(i for op in range(max(_OPERANDS) + 1) for i in _OPERANDS.get(op, (3, 0)))


def _crossing_loads(cfg, loads):
    blks = [x[1] for x in cfg if x[0] & 0xffff == OP_LABEL]
    preds = {b: set() for b in blks}
    blk = None
    for x in cfg:
        op = x[0] & 0xffff
        if op == OP_LABEL: blk = x[1]
        elif op == OP_BRANCH: preds[x[1]].add(blk)
        elif op == OP_BRANCH_CONDITIONAL: preds[x[2]].add(blk); preds[x[3]].add(blk)
        elif op == OP_SWITCH:
            preds[x[2]].add(blk)
            for t in x[4::2]: preds[t].add(blk)
    if not loads: return []
    dominates = _dominance(blks, preds)
    return [v for v, start, end in loads if not dominates(start, end)]


PROMOTE_OPS = frozenset((OP_LABEL, OP_BRANCH, OP_BRANCH_CONDITIONAL, OP_SWITCH, OP_VARIABLE, OP_STORE, OP_LOAD))


def _promote_function(m, body, gone):
    """promote_locals for one function's instructions → what is left of them; the variables taken away are added to gone"""
    fvars, inside = set(), False
    for x in body:   # the variables stand first in the first block
        op = x[0] & 0xffff
        if op == OP_VARIABLE:
            if len(x) == 4 and x[3] == SC_FUNCTION and x[2] not in m.decos: fvars.add(x[2])
        elif op == OP_LABEL: inside = True
        elif inside and op not in OP_LINES: break
    if not fvars: return body
    if _words is not None:
        promoted = _words.promote(body, fvars, gone, m.header[3], _RANGES, _crossing_loads)
        if promoted is not None: return promoted
    blks = [x[1] for x in body if x[0] == 2 << 16 | OP_LABEL]
    if not blks: return body
    preds = {b: set() for b in blks}
    bad, stores, loads = set(), {}, {}
    blk = None
    for idx, x in enumerate(body):
        op = x[0] & 0xffff
        if op not in PROMOTE_OPS:
            if not fvars.isdisjoint(x): bad.update(fvars.intersection(x[1:]))
            continue
        if op == OP_LABEL: blk = x[1]
        elif op == OP_BRANCH: preds[x[1]].add(blk)
        elif op == OP_BRANCH_CONDITIONAL: preds[x[2]].add(blk); preds[x[3]].add(blk)
        elif op == OP_SWITCH:
            preds[x[2]].add(blk)
            for t in x[4::2]: preds[t].add(blk)
        if op == OP_VARIABLE and x[2] in fvars: continue
        if op == OP_STORE and len(x) == 3 and x[1] in fvars and x[2] not in fvars:
            if x[1] in stores: bad.add(x[1])
            else: stores[x[1]] = (blk, idx, x[2])
            continue
        if op == OP_LOAD and len(x) == 4 and x[3] in fvars:
            loads.setdefault(x[3], []).append((blk, idx, x[2]))
            continue
        bad.update(fvars.intersection(x[1:]))
    dominates = None   # a store and its loads in the same block need only their instruction order
    good, remap = set(), {}
    for v in fvars - bad:
        ls = loads.get(v, [])
        if v not in stores:
            if not ls: good.add(v)
            continue
        sblk, sidx, val = stores[v]
        for lblk, lidx, _ in ls:
            if lblk == sblk:
                if lidx <= sidx: break
            else:
                if dominates is None: dominates = _dominance(blks, preds)
                if not dominates(sblk, lblk): break
        else:
            good.add(v)
            for _, _, lres in ls: remap[lres] = val
    if not good: return body
    gone |= good
    for k in list(remap):
        v = remap[k]
        while v in remap: v = remap[v]
        remap[k] = v
    out, moved = [], remap.keys()
    for x in body:
        op = x[0] & 0xffff
        if op not in PROMOTE_OPS:
            if not moved.isdisjoint(x): _remap_operands(x, remap)
            out.append(x)
            continue
        if op == OP_VARIABLE and x[2] in good: continue
        if op == OP_STORE and len(x) == 3 and x[1] in good: continue
        if op == OP_LOAD and len(x) == 4 and x[3] in good: continue
        if remap: _remap_operands(x, remap)
        out.append(x)
    return out


def promote_locals(m):
    """Single-store (or unused) Function variables whose store dominates every load of them replaced by the stored value, so the translator's per-expression temporaries
    and lowered helper arguments do not leave tens of thousands of Function variables for the driver's pre-SSA passes (nir_opt_copy_prop_vars)"""
    lower_image_offsets(m)
    simplify_helpers(m)
    # One pass a function: a variable's own instructions name no other candidate (one that does makes both bad), so taking some away changes no test of the rest, and a
    # second pass over the same function finds nothing.
    def _promote():
        head, out, gone = m.first_function(), [], set()
        at = head
        for _, end in list(m.functions()):
            out += _promote_function(m, m.ins[at:end + 1], gone); at = end + 1
        if gone: m.ins = [y for y in m.ins[:head] if not (y[0] & 0xffff in (OP_NAME, OP_DECORATE) and y[1] in gone)] + out + m.ins[at:]
        m.index()
    _promote()
    if simplify_helpers(m): _promote()
