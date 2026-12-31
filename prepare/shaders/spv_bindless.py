"""Recover dynamic texture handles and decorate nonuniform descriptor accesses."""
import collections, re
from spv_module import (DEC_BINDING, DEC_BLOCK, DEC_NON_UNIFORM, DEC_SET, DIM_BUFFER, OP_ACCESS_CHAIN, OP_BITCAST, OP_BITWISE_AND,
                        OP_BITWISE_OR, OP_BRANCH_CONDITIONAL, OP_CAPABILITY, OP_COMPOSITE_EXTRACT, OP_CONSTANT, OP_COPY_OBJECT,
                        OP_DECORATE, OP_ENTRY_POINT, OP_EXECUTION_MODE, OP_EXTENSION, OP_EXT_INST, OP_EXT_INST_IMPORT, OP_FUNCTION,
                        OP_IADD, OP_IMAGE, OP_IMAGE_TEXEL_POINTER, OP_IN_BOUNDS_ACCESS_CHAIN, OP_LOAD, OP_MEMBER_DECORATE, OP_NAME,
                        OP_PHI, OP_PTR_ACCESS_CHAIN, OP_SAMPLED_IMAGE, OP_SELECT, OP_SHL_LOGICAL, OP_SHR_LOGICAL, OP_SWITCH,
                        OP_TYPE_ARRAY, OP_TYPE_FLOAT, OP_TYPE_IMAGE, OP_TYPE_INT, OP_TYPE_POINTER, OP_TYPE_RUNTIME_ARRAY,
                        OP_TYPE_SAMPLED_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_STRUCT, OP_TYPE_VECTOR, OP_TYPE_VOID, OP_VARIABLE,
                        SC_PUSH_CONSTANT, SC_UNIFORM, SC_UNIFORM_CONSTANT, VK_COMBINED, VK_SAMPLED_IMAGE, VK_SAMPLER, VK_STORAGE_BUFFER,
                        VK_STORAGE_IMAGE, VK_STORAGE_TEXEL, VK_UNIFORM_BUFFER, VK_UNIFORM_TEXEL, glsl_imports, lit_string, string_at)


def pool_ubo_textures(m, push_bank=None):
    """BindlessToArray lowers a dynamic guest UBO handle to min(2 * vec + (lane >> 1), 31). That table
    covers only 256 bytes. Recover the original vec4 and lane from that expression and read the handle
    at its actual address, even when it is in the high word. Leave every other descriptor form alone."""
    GLSL_UMIN = 38
    tables = {}
    for r in m.resources():
        match = re.fullmatch(r'([a-z]+)_t\w*?_cb(\d+)_([0-9A-F]+)', r['name'])
        if not match or r['desc'] != VK_COMBINED or r['count'] != 32 or r['dim']['dim'] == DIM_BUFFER:
            continue
        stage, slots, handle = match[1], int(match[2]), int(match[3], 16)
        bank, sampler_bank = slots & 0xffff, (slots >> 16) - 1
        if (not 3 <= bank <= 16 and bank != push_bank) or handle & 0x3fff:
            continue
        split = handle >> 28 == 1 and (sampler_bank in (2, push_bank) or 3 <= sampler_bank <= 16)
        if not (split or (handle == 0 and slots == bank)):
            continue
        tables[r['id']] = (stage, bank, sampler_bank if split else None, (handle >> 14) & 0x3fff)
    if not tables:
        return 0

    # Match the two operands of the original LDC, not just its clamped quotient. A constant-base
    # optimization and other index expressions need their own proof before they can be rewritten.
    ops = {x[2]: x for x in m.ins if (x[0] & 0xffff) in (OP_BITCAST, OP_EXT_INST, OP_IADD, OP_SHR_LOGICAL, OP_SHL_LOGICAL)}
    glsl = {x[1] for x in m.ins if (x[0] & 0xffff) == OP_EXT_INST_IMPORT and string_at(x, 2)[0] == 'GLSL.std.450'}
    def uncast(i):
        while i in ops and (ops[i][0] & 0xffff) == OP_BITCAST:
            i = ops[i][3]
        return i
    def ldc(index):
        clamp = ops.get(uncast(index), ())
        if len(clamp) != 7 or clamp[0] & 0xffff != OP_EXT_INST or clamp[3] not in glsl or clamp[4] != GLSL_UMIN or m.consts.get(clamp[6], (0, []))[1] != [31]:
            return None
        add = ops.get(uncast(clamp[5]), ())
        if len(add) != 5 or add[0] & 0xffff != OP_IADD:
            return None
        left, right = (ops.get(uncast(v), ()) for v in add[3:])
        if len(left) == len(right) == 5 and left[0] & 0xffff == OP_SHL_LOGICAL and right[0] & 0xffff == OP_SHR_LOGICAL and all(m.consts.get(x[4], (0, []))[1] == [1] for x in (left, right)):
            return left[3], right[3]
    uses = m.uses()
    def literal_reference(x, ident):
        op = x[0] & 0xffff
        # Type declarations cannot consume a descriptor pointer value. In particular,
        # the Workgroup storage class in OpTypePointer can look like a use of ID 4.
        return (OP_TYPE_VOID <= op <= OP_TYPE_POINTER
                or op in (OP_CONSTANT, OP_CAPABILITY, OP_EXTENSION, OP_NAME, OP_MEMBER_DECORATE, OP_EXECUTION_MODE)
                or (op == OP_EXT_INST and ident not in x[5:])
                or (op == OP_COMPOSITE_EXTRACT and x[3] != ident))
    loads = {}
    for var in tables:
        accesses = []
        for k in uses[var]:
            x = m.ins[k]
            op = x[0] & 0xffff
            if op in (OP_DECORATE, OP_VARIABLE, OP_ENTRY_POINT) or literal_reference(x, var):
                continue
            if op not in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) or len(x) != 5 or x[3] != var:
                break
            addr = ldc(x[4])
            readers = [m.ins[j] for j in uses[x[2]] if m.ins[j] is not x and (m.ins[j][0] & 0xffff) != OP_DECORATE and not literal_reference(m.ins[j], x[2])]
            if not addr or not readers or any(len(y) != 4 or y[0] & 0xffff != OP_LOAD or y[3] != x[2] for y in readers):
                break
            accesses.append((x, readers, addr))
        else:
            if accesses:
                loads[var] = accesses
    if not loads:
        return 0

    def ins(op, *args):
        return [(1 + len(args)) << 16 | op, *args]
    names, decs = [], []
    pools, cb = {}, {}
    uint = m.add_type(OP_TYPE_INT, 32, 0)
    f32 = m.add_type(OP_TYPE_FLOAT, 32)
    uptr = m.add_type(OP_TYPE_POINTER, SC_UNIFORM, f32)
    names_to_id = {r['name']: r['id'] for r in m.resources() if r['desc'] == VK_UNIFORM_BUFFER}
    next_binding = max(r['binding'] for r in m.resources()) + 1
    def declare(name, ptr, sc):
        nonlocal next_binding
        v = m.new_id()
        m._insert_decl(ins(OP_VARIABLE, ptr, v, sc))
        names.append(ins(OP_NAME, v, *lit_string(name)))
        decs.extend([ins(OP_DECORATE, v, DEC_SET, 0), ins(OP_DECORATE, v, DEC_BINDING, next_binding)])
        next_binding += 1
        if m.header[1] >= 0x10400:
            m.entry.append(v)
            m.entry[0] += 1 << 16
        return v
    block_ptr = None
    def buffer(stage, bank):
        nonlocal block_ptr
        name = f'{stage}_c{bank}'
        if name in names_to_id:
            return names_to_id[name]
        if name not in cb:
            # The original LDC may have been the only use of this bank. Declare the translator's standard
            # 64 KiB vec4 bank. Its descriptor reads the game's registered range.
            if block_ptr is None:
                vec = m.add_type(OP_TYPE_VECTOR, f32, 4)
                arr, block = m.new_id(), m.new_id()
                m._insert_decl(ins(OP_TYPE_ARRAY, arr, vec, m.add_const(uint, 4096)))
                m._insert_decl(ins(OP_TYPE_STRUCT, block, arr))
                decs.extend([ins(OP_DECORATE, arr, 6, 16), ins(OP_DECORATE, block, DEC_BLOCK), ins(OP_MEMBER_DECORATE, block, 0, 35, 0)])
                block_ptr = m.add_type(OP_TYPE_POINTER, SC_UNIFORM, block)
            cb[name] = declare(name, block_ptr, SC_UNIFORM)
        return cb[name]
    def pool(stage, ty):
        if ty not in pools:
            ptr = m.add_type(OP_TYPE_POINTER, SC_UNIFORM_CONSTANT, m.add_type(OP_TYPE_RUNTIME_ARRAY, ty))
            kind = 's' if m.op(ty) == OP_TYPE_SAMPLER else 't'
            pools[ty] = declare(f'{stage}_{kind}{ty}_cb0_40000000', ptr, SC_UNIFORM_CONSTANT)
        return pools[ty]
    zero, mask, shift = (m.add_const(uint, x) for x in (0, 0xfffff, 20))
    sampler = m.add_type(OP_TYPE_SAMPLER)
    removed, replace = set(loads), {}
    for var, accesses in loads.items():
        stage, bank, sbank, word = tables[var]
        combined, _ = m.strip_arrays(m.pointee(m.vars[var][0])[1])
        image = m.types[combined][2]
        for ac, readers, (vec, lane) in accesses:
            removed.add(ac[2])
            for reader in readers:
                block = []
                def emit(op, ty, *args):
                    ident = m.new_id()
                    block.append(ins(op, ty, ident, *args))
                    return ident
                def read(ubo, row, component):
                    ptr = emit(OP_ACCESS_CHAIN, uptr, ubo, zero, row, component)
                    return emit(OP_BITCAST, uint, emit(OP_LOAD, f32, ptr))
                h = read(buffer(stage, bank), vec, lane)
                if sbank is not None:
                    sh = read(buffer(stage, sbank), m.add_const(uint, word // 4), m.add_const(uint, word % 4))
                    h = emit(OP_BITWISE_OR, uint, h, sh)  # guest texture and sampler words are ORed before splitting
                def fetch(ty, index):
                    ptr = emit(OP_ACCESS_CHAIN, m.add_type(OP_TYPE_POINTER, SC_UNIFORM_CONSTANT, ty), pool(stage, ty), index)
                    return emit(OP_LOAD, ty, ptr)
                tex = fetch(image, emit(OP_BITWISE_AND, uint, h, mask))
                smp = fetch(sampler, emit(OP_SHR_LOGICAL, uint, h, shift))
                block.append(ins(OP_SAMPLED_IMAGE, combined, reader[2], tex, smp))
                replace[id(reader)] = block
    def keep(x):
        op = x[0] & 0xffff
        return not ((op in (OP_NAME, OP_DECORATE) and x[1] in removed) or
                    (op in (OP_VARIABLE, OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and x[2] in removed))
    if m.header[1] >= 0x10400:
        _, pos = string_at(m.entry, 3)
        m.entry[pos:] = [v for v in m.entry[pos:] if v not in removed]
        m.entry[0] = len(m.entry) << 16 | OP_ENTRY_POINT
    m.ins = [y for x in m.ins if keep(x) for y in replace.get(id(x), (x,))]
    i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff in (OP_DECORATE, OP_MEMBER_DECORATE) or 19 <= x[0] & 0xffff <= 39)
    m.ins[i:i] = names
    i = next(i for i, x in enumerate(m.ins) if 19 <= x[0] & 0xffff <= 39)
    m.ins[i:i] = decs
    i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff != OP_CAPABILITY)
    if 5302 not in m.caps: m.ins.insert(i, ins(OP_CAPABILITY, 5302))  # RuntimeDescriptorArray
    if 'SPV_EXT_descriptor_indexing' not in m.exts:
        i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff not in (OP_CAPABILITY, OP_EXTENSION))
        m.ins.insert(i, ins(OP_EXTENSION, *lit_string('SPV_EXT_descriptor_indexing')))
    m.index()
    return len(replace)


def nonuniform_arrays(m, readonly_buffers=()):
    """Mark a computed descriptor selection through to the pointer or image the consuming instruction uses."""
    cap_for = {VK_SAMPLER: 5307, VK_COMBINED: 5307, VK_SAMPLED_IMAGE: 5307, VK_STORAGE_IMAGE: 5309,
               VK_UNIFORM_TEXEL: 5311, VK_STORAGE_TEXEL: 5312, VK_UNIFORM_BUFFER: 5306, VK_STORAGE_BUFFER: 5308}
    array_caps, origins = {}, {}
    stable = set(readonly_buffers)
    for r in m.resources():
        sc, ty = m.pointee(m.vars[r['id']][0])
        if r['desc'] == VK_UNIFORM_BUFFER:  # storage buffers require the builder's alias check
            stable.add(r['id'])
        cap = cap_for[r['desc']]
        if r['dim'] and r['dim']['dim'] == 6: cap = 5310  # InputAttachmentArrayNonUniformIndexing
        elif r['desc'] == VK_COMBINED and r['dim']['dim'] == DIM_BUFFER: cap = 5311
        origins[r['id']] = (cap, r['id'])
        while m.op(ty) in (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY):
            array_caps[sc, ty] = cap
            ty = m.types[ty][2]
    if not array_caps and not any(x[0] & 0xffff in (OP_SELECT, OP_PHI) and m.op(x[1]) == OP_TYPE_POINTER for x in m.ins): return 0

    # A stable pointer includes its address: a varying subscript into a read-only buffer still varies.
    stable.update(v for v, (_, sc) in m.vars.items() if sc == SC_PUSH_CONSTANT)
    glsl = glsl_imports(m)
    uniform = set()
    chain_ops = (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_PTR_ACCESS_CHAIN, 70)  # OpInBoundsPtrAccessChain
    resources = (OP_TYPE_SAMPLER, OP_TYPE_IMAGE, OP_TYPE_SAMPLED_IMAGE)
    ptr_types = {v: ptr for v, (ptr, _) in m.vars.items()}
    # Phi inputs can be defined later in the module. Collect edges, then propagate to a fixed point.
    users = collections.defaultdict(list)
    parents, merges, varying_flow = {}, [], set()
    function = None
    indices, derived, caps = set(), set(), set()
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_FUNCTION: function = x[2]
        elif op in (OP_BRANCH_CONDITIONAL, OP_SWITCH):
            if x[1] not in uniform: varying_flow.add(function)
        elif op in chain_ops:
            if x[3] in stable and all(i in uniform for i in x[4:]): stable.add(x[2])
            ptr_types[x[2]] = x[1]
            users[x[3]].append(x[2])
            parents[x[2]] = (x[3],)
            ptr = ptr_types.get(x[3])
            if ptr is None: continue
            sc, ty = m.pointee(ptr)
            subscripts = []
            for i in x[5:] if op in (OP_PTR_ACCESS_CHAIN, 70) else x[4:]:
                if (sc, ty) not in array_caps: break  # remaining indices address data inside one buffer
                subscripts.append(i)
                origins[x[2]] = (array_caps[sc, ty], x[3], *subscripts)
                if i not in uniform:
                    indices.add(i)
                    derived.add(x[2])
                    caps.add(array_caps[sc, ty])
                ty = m.types[ty][2]
        elif op in (OP_SELECT, OP_COPY_OBJECT, OP_PHI) and m.op(x[1]) == OP_TYPE_POINTER:
            ptr_types[x[2]] = x[1]
            parents[x[2]] = x[4:] if op == OP_SELECT else x[3::2] if op == OP_PHI else x[3:]
            if (op == OP_PHI or (op == OP_SELECT and x[3] not in uniform)) and len(set(parents[x[2]])) > 1:
                merges.append((x[2], function if op == OP_PHI else None))
            for v in parents[x[2]]:
                users[v].append(x[2])
            if op == OP_COPY_OBJECT and x[3] in stable: stable.add(x[2])
        elif op == OP_LOAD:
            if m.op(x[1]) in resources: users[x[3]].append(x[2])
            elif x[3] in stable and len(x) == 4: uniform.add(x[2])
        elif op in (OP_IMAGE, OP_IMAGE_TEXEL_POINTER, OP_SAMPLED_IMAGE) or (op == OP_COPY_OBJECT and m.op(x[1]) in resources):
            users[x[3]].append(x[2])
            if op == OP_SAMPLED_IMAGE: users[x[4]].append(x[2])
        elif 41 <= op <= 46 or 48 <= op <= 52:  # ordinary and specialization constants
            uniform.add(x[2])
        elif op == OP_COMPOSITE_EXTRACT:
            if x[3] in uniform: uniform.add(x[2])  # remaining operands are literal component indices
        elif op == OP_EXT_INST and x[3] in glsl and 37 <= x[4] <= 45:  # min, max, clamp
            if all(i in uniform for i in x[5:]): uniform.add(x[2])
        elif op in (77, 80, OP_COPY_OBJECT, OP_BITCAST) or 109 <= op <= 116 or 126 <= op <= 152 or 154 <= op <= 191 or 194 <= op <= 205:
            # Vector extraction/construction, conversions, arithmetic, comparisons, select and bit operations.
            if all(i in uniform for i in x[3:]): uniform.add(x[2])
    # Trace the descriptor selected by each incoming pointer, ignoring offsets within a buffer.
    # A phi can take a back edge. Stop at already visited pointers or a descriptor subscript.
    for merge, phi_function in merges:
        if phi_function is not None and phi_function not in varying_flow: continue
        choices, seen, pending = set(), set(), list(parents[merge])
        while pending:
            v = pending.pop()
            if v in seen: continue
            seen.add(v)
            if v in origins: choices.add(origins[v])
            else: pending.extend(parents.get(v, ()))
        if len(choices) > 1:
            derived.add(merge)
            caps.update(choice[0] for choice in choices)
    if not caps: return 0
    todo = list(derived)
    while todo:
        for v in users.get(todo.pop(), ()):
            if v not in derived:
                derived.add(v)
                todo.append(v)
    marked = sorted(v for v in indices | derived if DEC_NON_UNIFORM not in m.decos.get(v, {}))
    caps = sorted((caps | {5301}) - set(m.caps))
    i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff != OP_CAPABILITY)
    m.ins[i:i] = [[2 << 16 | OP_CAPABILITY, c] for c in caps]
    if m.header[1] < 0x10500 and 'SPV_EXT_descriptor_indexing' not in m.exts:
        ext = lit_string('SPV_EXT_descriptor_indexing')
        m.ins.insert(i + len(caps), [(1 + len(ext)) << 16 | OP_EXTENSION, *ext])
    i = next(i for i, x in enumerate(m.ins) if 19 <= x[0] & 0xffff <= 39)
    m.ins[i:i] = [[3 << 16 | OP_DECORATE, v, DEC_NON_UNIFORM] for v in marked]
    m.index()
    return len(marked)
