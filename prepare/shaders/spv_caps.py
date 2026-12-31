"""Subgroup, precision and storage image requirements of a translated module."""
import collections
from spv_module import (CAPS, DEC_BUILTIN, OP_BITCAST, OP_CAPABILITY, OP_EXECUTION_MODE, OP_EXTENSION, OP_EXT_INST, OP_FUNCTION,
                        OP_IMAGE_READ, OP_IMAGE_TEXEL_POINTER, OP_IMAGE_WRITE, OP_LOAD, OP_MEMBER_DECORATE, OP_TYPE_FLOAT, OP_TYPE_IMAGE,
                        OP_TYPE_INT, OP_TYPE_POINTER, OP_TYPE_VECTOR, OP_VARIABLE, SC_UNIFORM_CONSTANT, glsl_imports, lit_string,
                        maybe_ids, string_at)


SUBGROUP_OPS = set(range(333, 367)) | {4421, 4422, 4428, 4429, 4430, 4432}   # OpGroupNonUniform*, the KHR ballot / vote instructions
SUBGROUP_BUILTINS = {36, 37, 40, 41, 4416, 4417, 4418, 4419, 4420}   # SubgroupSize, NumSubgroups, SubgroupId, SubgroupLocalInvocationId, the lane masks
CAP_SUBGROUP = {61, 62, 63, 64, 65, 66, 67, 68, 4423, 4431}
CAP_FLOAT64, CAP_INTERLOCK = 10, {5363, 5372, 5378}
OP_TYPE_FLOAT64_WIDTH = 64
INTERLOCK_OPS, INTERLOCK_MODES = {5364, 5365}, {5366, 5367, 5368, 5369, 5370, 5371}   # Begin / EndInvocationInterlockEXT; the interlock execution modes


def subgroup_used(m):
    if not SUBGROUP_OPS.isdisjoint({x[0] & 0xffff for x in m.ins}) or any(d.get(DEC_BUILTIN, [None])[0] in SUBGROUP_BUILTINS for d in m.decos.values()): return True
    return any(x[0] & 0xffff == OP_MEMBER_DECORATE and x[3] == DEC_BUILTIN and x[4] in SUBGROUP_BUILTINS for x in m.ins[:m.first_function()])


def wide_image_atomics(m):
    """Fold the translator's discarded Rg32ui reduction marker into a single R64ui atomic.
    The two unsigned operations encode low and high halves. Their bounds check stays in place.
    Only the marked variables change type, even when another image shares the original type."""
    images = {i for i, x in m.types.items() if x[0] & 0xffff == OP_TYPE_IMAGE and x[7:9] == [2, 35] and m.int_type(x[2]) == (32, 0)}
    if not images: return 0
    candidates = {v: m.pointee(p)[1] for v, (p, sc) in m.vars.items() if sc == SC_UNIFORM_CONSTANT and m.pointee(p)[1] in images}
    pairs = {}
    for i, x in enumerate(m.ins):
        if x[0] & 0xffff != OP_IMAGE_TEXEL_POINTER or x[3] not in candidates: continue
        a, b = m.ins[i+1:i+3]
        if (a[0] & 0xffff not in (237, 239) or len(a) != 7 or a[:2] != b[:2] or a[3:6] != b[3:6] or
                a[3] != x[2] or m.int_type(a[1]) != (32, 0)):
            raise ValueError('unpaired wide image atomic')
        pairs[x[2]] = (x, a, b)
    if not pairs: return 0
    targets = {x[3] for x, _, _ in pairs.values()}
    # Reject other uses of the image, pointer or either discarded result. A size query
    # through OpLoad is the translator's guard. Counting includes each result definition.
    refs = collections.Counter()
    body = False
    for x in m.ins:
        if x[0] & 0xffff == OP_FUNCTION: body = True
        if not body: continue
        refs.update(maybe_ids(x))
    queries = collections.Counter(x[3] for x in m.ins if x[0] & 0xffff == 104)  # OpImageQuerySize
    allowed = collections.Counter(x[3] for x, _, _ in pairs.values())
    for x in m.ins:
        if x[0] & 0xffff == OP_LOAD and x[3] in targets:
            if refs[x[2]] != 1 + queries[x[2]]: raise ValueError('mixed use of wide atomic image')
            allowed[x[3]] += 1
    if any(refs[v] != allowed[v] for v in targets): raise ValueError('indirect use of wide atomic image')
    if any(refs[x[2]] != 3 or refs[a[2]] != 1 or refs[b[2]] != 1 for x, a, b in pairs.values()):
        raise ValueError('wide reduction pointer or result reused')

    u64 = m.add_type(OP_TYPE_INT, 64, 0)
    ptr = m.add_type(OP_TYPE_POINTER, 11, u64)  # Image
    changed = {}
    for v in sorted(targets):
        image = m.types[candidates[v]]
        t = m.add_type(OP_TYPE_IMAGE, u64, *image[3:8], 40)  # R64ui
        changed[v] = (t, m.add_type(OP_TYPE_POINTER, SC_UNIFORM_CONSTANT, t))
    vec = m.add_type(OP_TYPE_VECTOR, m.find_type(OP_TYPE_INT, 32, 0), 2)
    # Move just the changed globals behind their new type declarations.
    out, globals_ = [], []
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_VARIABLE and x[2] in targets:
            x[1] = changed[x[2]][1]
            globals_.append(x)
            continue
        if op == OP_FUNCTION and globals_:
            out.extend(globals_)
            globals_.clear()
        if op == OP_LOAD and x[3] in targets: x[1] = changed[x[3]][0]
        if op == OP_IMAGE_TEXEL_POINTER and x[2] in pairs:
            _, a, b = pairs[x[2]]
            x[1] = ptr
            words, value = m.new_id(), m.new_id()
            out.extend([x, [5 << 16 | 80, vec, words, a[6], b[6]], [4 << 16 | OP_BITCAST, u64, value, words],
                        [a[0], u64, a[2], *a[3:6], value]])
        elif op not in (237, 239) or x[3] not in pairs: out.append(x)
    out[:0] = [[2 << 16 | OP_CAPABILITY, c] for c in (11, 12, 5016) if c not in m.caps]
    ext = 'SPV_EXT_shader_image_int64'
    if ext not in m.exts:
        words = lit_string(ext)
        out.insert(next(i for i, x in enumerate(out) if x[0] & 0xffff != OP_CAPABILITY), [(1 + len(words)) << 16 | OP_EXTENSION, *words])
    m.ins = out
    m.index()
    return len(pairs)


def strip_unused_caps(m):
    """Capabilities the translator declares in every module whatever it uses (its host answers say the device has them), dropped where nothing needs them, so a module asks the device
    only for what it uses: Float64 without a 64-bit float type (the phone has no shaderFloat64; a shader that used doubles was already lowered, Program.cs softfloat64), fragment shader
    interlock without an interlock instruction (with its extension and modes), the subgroup capabilities without a subgroup instruction or builtin. → names of those dropped"""
    drop = set()
    if not any(x[0] & 0xffff == OP_TYPE_FLOAT and x[2] == 64 for x in m.types.values()): drop.add(CAP_FLOAT64)
    if not m.had(*INTERLOCK_OPS): drop |= CAP_INTERLOCK
    if not (m.had(*SUBGROUP_OPS) or subgroup_used(m)): drop |= CAP_SUBGROUP
    drop &= set(m.caps)
    keep, f = [], m.first_function()
    for x in m.ins[:f]:
        op = x[0] & 0xffff
        if op == OP_CAPABILITY and x[1] in drop: continue
        if op == OP_EXTENSION and drop & CAP_INTERLOCK and string_at(x, 1)[0] == 'SPV_EXT_fragment_shader_interlock': continue
        if op == OP_EXECUTION_MODE and drop & CAP_INTERLOCK and x[2] in INTERLOCK_MODES: continue
        keep.append(x)
    m.ins[:f] = keep; m.index()
    return sorted(CAPS.get(c, str(c)) for c in drop)


GLSL_PRECISE = {37: 79, 40: 80, 43: 81}   # GLSL.std.450 FMin / FMax / FClamp → NMin / NMax / NClamp


def precise_minmax(m):
    """min, max and clamp with Maxwell's NaN results: FMNMX returns the other operand of a NaN and saturation gives 0, which GLSL.std.450's NMin / NMax / NClamp
    define and FMin / FMax / FClamp leave to the device (dmsh_build.py precise, the same rule for Metal's fast:: functions). → instructions rewritten"""
    if not m.had(OP_EXT_INST): return 0
    glsl = glsl_imports(m)
    n = 0
    for x in m.ins:
        if x[0] & 0xffff == OP_EXT_INST and x[4] in GLSL_PRECISE and x[3] in glsl and m.op(x[1]) != OP_TYPE_INT and m.op(m.scalar_of(x[1])) == OP_TYPE_FLOAT:
            x[4] = GLSL_PRECISE[x[4]]; n += 1
    return n


CAP_READ_WITHOUT_FORMAT, CAP_WRITE_WITHOUT_FORMAT = 55, 56


def formatless_storage_caps(m):
    """The capabilities a read or write of a storage image declared with format Unknown needs, which the translator leaves out (its images take the format of the answer
    table, and without an answer it declares none). → names of those added (the device features shaderStorageImageRead / WriteWithoutFormat)"""
    imgs = {i for i, x in m.types.items() if x[0] & 0xffff == OP_TYPE_IMAGE and x[7] == 2 and x[8] == 0}   # sampled 2 = storage, format 0 = Unknown
    if not imgs: return []
    typed = {}
    for x in m.ins:
        if x[0] & 0xffff == OP_LOAD and x[1] in imgs: typed[x[2]] = True
    need = set()
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_IMAGE_READ and x[3] in typed: need.add(CAP_READ_WITHOUT_FORMAT)
        elif op == OP_IMAGE_WRITE and x[1] in typed: need.add(CAP_WRITE_WITHOUT_FORMAT)
    need -= set(m.caps)
    if not need: return []
    at = max(k for k, y in enumerate(m.ins) if y[0] & 0xffff == OP_CAPABILITY) + 1
    for c in sorted(need): m.ins.insert(at, [2 << 16 | OP_CAPABILITY, c])
    m.index()
    return sorted(CAPS[c] for c in need)
