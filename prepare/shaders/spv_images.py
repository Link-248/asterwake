"""Image offsets and texture size queries."""
from spv_module import (OP_CAPABILITY, OP_COMPOSITE_CONSTRUCT, OP_COMPOSITE_EXTRACT, OP_CONSTANT_NULL, OP_COPY_OBJECT, OP_EXT_INST,
                        OP_FADD, OP_IADD, OP_TYPE_FLOAT, OP_TYPE_INT, OP_TYPE_VECTOR, ensure_glsl)


def lower_image_offsets(m):
    """Lower dynamic Offset operands on OpImageFetch instructions to explicit coordinate addition (OpIAdd),
    satisfying Vulkan 1.3 SPIR-V VUID-RuntimeSpirv-Offset-10213."""
    if not m.had(95) or not any(x[0] & 0xffff == 95 and len(x) >= 6 and x[5] & 0x10 for x in m.ins): return lower_sample_offsets(m)
    type_of = {}
    for x in m.ins:
        if len(x) >= 3 and x[1] in m.types:
            type_of[x[2]] = x[1]

    out = []
    changed = False

    for x in m.ins:
        op = x[0] & 0xffff
        if op == 95 and len(x) >= 6:   # 95: OpImageFetch
            mask = x[5]
            if mask & 0x10:   # Offset operand
                off_idx = 6
                if mask & 0x01: off_idx += 1
                if mask & 0x02: off_idx += 1
                if mask & 0x04: off_idx += 2
                if mask & 0x08: off_idx += 1

                offset_id = x[off_idx]
                coord_id = x[4]
                coord_type = type_of.get(coord_id) or type_of.get(offset_id)
                # An array's offset has no component for the layer
                ot = type_of.get(offset_id)
                if m.op(coord_type) == OP_TYPE_VECTOR:
                    elem, n = m.types[coord_type][2:4]
                    if (n == 2 and ot == elem) or (m.op(ot) == OP_TYPE_VECTOR and m.types[ot][2:4] == [elem, n - 1]):
                        zero, padded = m.new_id(), m.new_id()
                        out.insert(m.first_function(), [3 << 16 | OP_CONSTANT_NULL, elem, zero])
                        out.append([5 << 16 | OP_COMPOSITE_CONSTRUCT, coord_type, padded, offset_id, zero])
                        offset_id = padded
                new_coord = m.new_id()
                out.append([5 << 16 | OP_IADD, coord_type, new_coord, coord_id, offset_id])

                new_mask = mask & ~0x10
                new_x = x[:4] + [new_coord]
                if new_mask:
                    new_x.append(new_mask)
                    cur = 6
                    for bit, cnt in [(0x01, 1), (0x02, 1), (0x04, 2), (0x08, 1), (0x10, 1), (0x20, 1), (0x40, 1), (0x80, 1)]:
                        if mask & bit:
                            if bit != 0x10: new_x.extend(x[cur:cur + cnt])
                            cur += cnt
                new_x[0] = (len(new_x) << 16) | op
                out.append(new_x)
                changed = True
                continue
        out.append(x)
    if changed:
        m.ins = out
        m.index()
    return lower_sample_offsets(m) or changed


def txq_extra_components(m):
    """A size query's component past the image's dimensions (TXQ's z of a 2D texture: the translator's GenerateTextureQuerySize extracts texOp.Index from a vector of
    `dimensions` components, which spirv-val refuses: "Vector access is out of bounds") taken as 1, the depth the hardware reports for an image without one (NVN's texture
    header holds depth - 1 = 0 for 2D). Splatoon Raiders: 175 effect vertex shaders (TXQ of their 2D textures with mask 0x7). The translator is where this belongs (open: a
    DMSH_CHAIN change); here so the Vulkan library has these shaders now. → the number of components replaced"""
    if not m.had(103, 104): return 0
    sizes = {x[2]: x[1] for x in m.ins if x[0] & 0xffff in (103, 104) and len(x) >= 4}   # OpImageQuerySizeLod, OpImageQuerySize: result → its type
    if not sizes: return 0
    i32 = m.find_type(OP_TYPE_INT, 32, 1)
    def past(x):
        if x[0] & 0xffff != OP_COMPOSITE_EXTRACT or len(x) != 5 or x[3] not in sizes or x[1] != i32: return False
        t = sizes[x[3]]
        return x[4] >= (m.types[t][3] if m.op(t) == OP_TYPE_VECTOR else 1)
    bad = [x for x in m.ins if past(x)]
    if not bad: return 0
    one = m.add_const(i32, 1)
    for x in bad: x[:] = [4 << 16 | OP_COPY_OBJECT, x[1], x[2], one]
    n = len(bad)
    return n


IMAGE_OPERAND_WORDS = [(0x01, 1), (0x02, 1), (0x04, 2), (0x08, 1), (0x10, 1), (0x20, 1), (0x40, 1), (0x80, 1)]   # Bias, Lod, Grad, ConstOffset, Offset, ConstOffsets, Sample, MinLod


def lower_sample_offsets(m):
    """A non-constant Offset image operand on OpImageSample{,Dref}{Implicit,Explicit}Lod (Maxwell's TEX .AOFFI with the offsets in a register) moved into the coordinates:
    coord.xy += vec(offset) / the size of the level sampled (Vulkan allows Offset only on gathers without maintenance8, VUID-RuntimeSpirv-Offset-10213; Qualcomm's driver of the
    Adreno 840 has no maintenance8). The level: Lod's value; with Grad, level 0; else OpImageQueryLod's level plus Bias; rounded and clamped to the image's levels. Exact for a
    sample of one level (nearest or bilinear, the level an integer); between two levels the hardware shifts each level by the offset in its own texels, this by the rounded
    level's. Splatoon Raiders' Hoian_UBER pixel shaders (2063291119471f6a, 5e83c6d05463b8b5, ba504f7a86f86d0c): an offset the translator keeps in a Function variable that holds
    a constant on the only path that samples. → whether a sample was changed"""
    OPS = {87: 5, 88: 5, 89: 6, 90: 6}   # opcode → the index of its image operands mask
    def todo_list(): return [k for k, x in enumerate(m.ins) if (x[0] & 0xffff) in OPS and len(x) > OPS[x[0] & 0xffff] and x[OPS[x[0] & 0xffff]] & 0x10]
    if not m.had(*OPS) or not todo_list(): return False
    glsl = ensure_glsl(m)   # every declaration first: they move the instructions below them
    if 50 not in m.caps:   # ImageQuery
        at = max(k for k, x in enumerate(m.ins) if x[0] & 0xffff == OP_CAPABILITY)
        m.ins.insert(at + 1, [2 << 16 | OP_CAPABILITY, 50]); m.caps.append(50)
    f32 = m.add_type(OP_TYPE_FLOAT, 32); i32 = m.add_type(OP_TYPE_INT, 32, 1); v2f = m.add_type(OP_TYPE_VECTOR, f32, 2)
    ivec = {1: i32, **{q: m.add_type(OP_TYPE_VECTOR, i32, q) for q in (2, 3, 4)}}
    c0, c1 = m.add_const(i32, 0), m.add_const(i32, 1)
    type_of = {}
    for x in m.ins:
        if len(x) >= 3 and x[1] in m.types: type_of[x[2]] = x[1]
    todo = todo_list()
    lowered = {}
    for k in todo:
        x = m.ins[k]; op = x[0] & 0xffff; mi = OPS[op]; mask = x[mi]
        si, coord = x[3], x[4]
        img_t = m.types[type_of[si]][2]; it = m.types[img_t]
        dim, arrayed = it[3], it[5]
        n = {0: 1, 1: 2, 2: 3}.get(dim)
        if n is None: continue   # Offset is not allowed on cube images, nor on other dimensions
        pos, cur = {}, mi + 1
        for bit, cnt in IMAGE_OPERAND_WORDS:
            if mask & bit: pos[bit] = cur; cur += cnt
        pre = []
        def em(o, ty, *ops):
            r = m.new_id(); pre.append([(3 + len(ops)) << 16 | o, ty, r, *ops]); return r
        img = em(100, img_t, si)   # OpImage
        if 0x02 in pos: lv = x[pos[0x02]]
        elif 0x04 in pos: lv = None
        else:
            lv = em(OP_COMPOSITE_EXTRACT, f32, em(105, v2f, si, coord), 0)   # OpImageQueryLod: the level accessed
            if 0x01 in pos: lv = em(OP_FADD, f32, lv, x[pos[0x01]])
            if 0x80 in pos: lv = em(OP_EXT_INST, f32, glsl, 40, lv, x[pos[0x80]])   # FMax with MinLod: the least level sampled
        if lv is None: level = c0
        else:
            top = em(130, i32, em(106, i32, img), c1)   # OpISub(OpImageQueryLevels, 1)
            level = em(OP_EXT_INST, i32, glsl, 45, em(110, i32, em(OP_EXT_INST, f32, glsl, 1, lv)), c0, top)   # SClamp(ConvertFToS(Round(lv)), 0, levels - 1)
        nq = n + arrayed
        size = em(103, ivec[nq], img, level)   # OpImageQuerySizeLod
        off = x[pos[0x10]]
        ct = type_of[coord]; nc = m.types[ct][3] if m.op(ct) == OP_TYPE_VECTOR else 1
        comps = [em(OP_COMPOSITE_EXTRACT, f32, coord, c) for c in range(nc)] if nc > 1 else [coord]
        for c in range(n):
            sc = size if nq == 1 else em(OP_COMPOSITE_EXTRACT, i32, size, c)
            oc = off if n == 1 else em(OP_COMPOSITE_EXTRACT, i32, off, c)
            comps[c] = em(OP_FADD, f32, comps[c], em(136, f32, em(111, f32, oc), em(111, f32, sc)))   # + float(offset) / float(size)
        nco = comps[0] if nc == 1 else em(OP_COMPOSITE_CONSTRUCT, ct, *comps)
        nm = mask & ~0x10
        y = x[:4] + [nco] + x[5:mi]
        if nm:
            y.append(nm)
            for bit, cnt in IMAGE_OPERAND_WORDS:
                if mask & bit and bit != 0x10: y.extend(x[pos[bit]:pos[bit] + cnt])
        y[0] = len(y) << 16 | op
        lowered[k] = pre + [y]
    if not lowered: return False
    out = []
    for k, x in enumerate(m.ins): out.extend(lowered.get(k, [x]))
    m.ins = out; m.index()
    return True
