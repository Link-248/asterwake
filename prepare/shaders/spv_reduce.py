"""Replace shuffle reductions with subgroup operations."""
import collections, itertools
from spv_module import (BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID, NO_RESULT_OPS, OP_BITCAST, OP_BITWISE_AND, OP_BITWISE_OR, OP_BITWISE_XOR,
                        OP_CAPABILITY, OP_COMPOSITE_EXTRACT, OP_COPY_OBJECT, OP_DECORATE, OP_EXT_INST, OP_GROUP_NON_UNIFORM_SHUFFLE,
                        OP_IADD, OP_INOT_EQUAL, OP_LABEL, OP_LOAD, OP_NAME, OP_SELECT, OP_SHR_LOGICAL, OP_TYPE_BOOL, OP_TYPE_INT,
                        SCOPE_SUBGROUP, SC_INPUT, _words, glsl_imports)


CAP_GROUP_NON_UNIFORM_ARITHMETIC, OP_GROUP_NON_UNIFORM_BALLOT = 63, 339
BALLOT = 5 << 16 | OP_GROUP_NON_UNIFORM_BALLOT
_REDUCE_WORDS = set(range(1, 32)) | {0xffffffe0}   # the shift for each lane after the first, and the mask in shuffled()
# a reduction step's (opcode, GLSL.std.450 instruction or None) → (the group operation, the value that changes nothing)
_REDUCE_OPS = {(OP_IADD, None): (349, 0), (OP_BITWISE_AND, None): (359, 0xffffffff), (OP_BITWISE_OR, None): (360, 0), (OP_BITWISE_XOR, None): (361, 0),
               (OP_EXT_INST, 39): (353, 0x7fffffff), (OP_EXT_INST, 38): (354, 0xffffffff), (OP_EXT_INST, 42): (356, 0x80000000), (OP_EXT_INST, 41): (357, 0)}   # SMin, UMin, SMax, UMax


def warp_reduces(m):
    """The translator's REDUX (InstEmitAmpereTensor.cs ARedux) through the device's own reductions. It reduces a value over the active lanes of a 32-lane warp as 32 subgroup
    shuffles, lane n's combined when bit n of the warp's half of the ballot is set; Turnip has no shuffle instruction and makes each a loop of rotates, so one REDUX is 32
    loops (the plant and prepass task and mesh shaders of Ocarina of Time). A 64-lane subgroup holds two warps, so the value goes through two whole-subgroup reductions, one
    for each half with the operation's neutral value from the other half's lanes, and a lane takes its half's. (One clustered reduction would do, but Qualcomm's driver has
    none.) The whole chain has to match, in one block, the ballot with it: the active lanes are then the same for all of it. → the reductions replaced"""
    # No earlier pass adds a shuffle or ballot. Check the necessary constants before indexing every instruction in a shader with other subgroup operations.
    if not m.had(OP_GROUP_NON_UNIFORM_SHUFFLE) or not m.had(OP_GROUP_NON_UNIFORM_BALLOT): return 0
    if not _REDUCE_WORDS.issubset(w[0] for _, w in m.consts.values() if len(w) == 1): return 0
    glsl = glsl_imports(m)
    lane_var = m.builtin_var(SC_INPUT, BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID)[0]
    if lane_var is None or not any(x[0] == BALLOT for x in m.ins): return 0
    defs, block, blk = {}, {}, None
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_LABEL: blk = x[1]
        if op not in NO_RESULT_OPS and len(x) > 2: defs[x[2]] = x; block[x[2]] = blk
    def bare(i):
        while i in defs and defs[i][0] & 0xffff in (OP_BITCAST, OP_COPY_OBJECT): i = defs[i][3]
        return i
    def args(i, op):   # an instruction's two operands, when the value is that instruction's
        x = defs.get(bare(i)); return (bare(x[3]), bare(x[4])) if x and x[0] & 0xffff == op else None
    def cval(i):
        i = bare(i); return m.consts[i][1][0] if i in m.consts and len(m.consts[i][1]) == 1 else None
    def masked(i, op, c):   # the other operand of `i op c`
        a = args(i, op)
        return next((p for p, q in (a, a[::-1]) if cval(q) == c), None) if a else None
    def is_lane(i): x = defs.get(bare(i)); return bool(x) and x[0] & 0xffff == OP_LOAD and x[3] == lane_var
    def shuffled(i, lane):   # value, when i is the shuffle of it from the warp's lane
        x = defs.get(bare(i))
        if not x or x[0] & 0xffff != OP_GROUP_NON_UNIFORM_SHUFFLE or cval(x[3]) != SCOPE_SUBGROUP: return None
        k = masked(x[5], OP_BITWISE_OR, lane) if lane else x[5]
        k = masked(k, OP_BITWISE_AND, 0xffffffe0) if k else None
        return bare(x[4]) if k and is_lane(k) else None
    def tested(i, lane):   # the mask, when i tests its bit for the lane
        k = masked(i, OP_INOT_EQUAL, 0); k = masked(k, OP_BITWISE_AND, 1) if k else None
        if not k or not lane: return k
        a = args(k, OP_SHR_LOGICAL); return a[0] if a and cval(a[1]) == lane else None
    def warp_ballot(i):   # the word of the active lanes' ballot that holds this lane's warp
        x = defs.get(bare(i))
        if not x or x[0] & 0xffff != OP_SELECT: return False
        k = masked(x[3], OP_INOT_EQUAL, 0); k = masked(k, OP_BITWISE_AND, 32) if k else None
        if not k or not is_lane(k): return False
        for v, word in ((x[4], 1), (x[5], 0)):
            y = defs.get(bare(v)); b = defs.get(y[3]) if y and y[0] & 0xffff == OP_COMPOSITE_EXTRACT and y[4:] == [word] else None
            if not b or b[0] & 0xffff != OP_GROUP_NON_UNIFORM_BALLOT or cval(b[3]) != SCOPE_SUBGROUP or b[4] not in true or block[b[2]] != block[x[2]]: return False
        return True
    true = {x[2] for x in m.ins if x[0] & 0xffff == 41}   # OpConstantTrue
    def match(x):   # a REDUX's last select → (the value, the group operation, its neutral value)
        mask = tested(x[3], 31)
        if not mask or not warp_ballot(mask): return None
        kind = value = None; here = block[x[2]]
        for lane in range(31, 0, -1):
            if x[0] & 0xffff != OP_SELECT or tested(x[3], lane) != mask or block[x[2]] != here: return None
            acc = bare(x[5]); y = defs.get(bare(x[4])); op = y[0] & 0xffff if y else None
            if op == OP_EXT_INST and y[3] in glsl and len(y) == 7: step, pair = (op, y[4]), (bare(y[5]), bare(y[6]))
            elif op is not None and (op, None) in _REDUCE_OPS: step, pair = (op, None), (bare(y[3]), bare(y[4]))
            else: return None
            if acc not in pair or step not in _REDUCE_OPS or kind not in (None, step): return None
            kind = step; got = shuffled(pair[1] if pair[0] == acc else pair[0], lane)
            if got is None or value not in (None, got) or block[bare(pair[1] if pair[0] == acc else pair[0])] != here: return None
            value = got; x = defs.get(acc)
            if not x: return None
        group, neutral = _REDUCE_OPS[kind]
        if x[0] & 0xffff != OP_SELECT or tested(x[3], 0) != mask or block[x[2]] != here or shuffled(x[4], 0) != value or block[bare(x[4])] != here or cval(x[5]) != neutral: return None
        return value, group, neutral
    found = {x[2]: got for x in m.ins if x[0] & 0xffff == OP_SELECT for got in [match(x)] if got}
    if not found: return 0
    u32 = m.add_type(OP_TYPE_INT, 32, 0); C = {v: m.add_const(u32, v) for v in {SCOPE_SUBGROUP, 32, 0, *(n for _, _, n in found.values())}}
    bty = next(x[1] for x in m.ins if x[0] & 0xffff == OP_TYPE_BOOL)
    out = []
    for x in m.ins:
        if x[0] & 0xffff != OP_SELECT or x[2] not in found: out.append(x); continue
        value, group, neutral = found[x[2]]
        def e(op, ty, *a): i = m.new_id(); out.append([(3 + len(a)) << 16 | op, ty, i, *a]); return i
        v = e(OP_BITCAST, u32, value) if defs[value][1] != u32 else value
        high = e(OP_INOT_EQUAL, bty, e(OP_BITWISE_AND, u32, e(OP_LOAD, u32, lane_var), C[32]), C[0])
        lo = e(group, u32, C[SCOPE_SUBGROUP], 0, e(OP_SELECT, u32, high, C[neutral], v))
        hi = e(group, u32, C[SCOPE_SUBGROUP], 0, e(OP_SELECT, u32, high, v, C[neutral]))
        r = e(OP_SELECT, u32, high, hi, lo)
        out.append([4 << 16 | (OP_COPY_OBJECT if x[1] == u32 else OP_BITCAST), x[1], x[2], r])
    m.ins = out
    _drop_unread(m, {OP_GROUP_NON_UNIFORM_SHUFFLE, OP_GROUP_NON_UNIFORM_BALLOT, OP_SELECT, OP_BITCAST, OP_COPY_OBJECT, OP_EXT_INST, OP_IADD, OP_BITWISE_AND, OP_BITWISE_OR,
                     OP_BITWISE_XOR, OP_SHR_LOGICAL, OP_INOT_EQUAL, OP_COMPOSITE_EXTRACT})
    m.ins.insert(max(k for k, x in enumerate(m.ins) if x[0] & 0xffff == OP_CAPABILITY) + 1, [2 << 16 | OP_CAPABILITY, CAP_GROUP_NON_UNIFORM_ARITHMETIC])
    m.index()
    return len(found)


def _drop_unread(m, ops):
    """The instructions of these (without side effects) nothing reads, from a chain's end back to its start"""
    first = m.first_function()
    if _words is not None and ops:
        keep = _words.drop(m.ins, first, m.header[3], bytes(i in ops for i in range(max(ops)+1)))
        if keep is not None:
            m.ins = keep
            return
    def ids(x):   # (what may be an id: a literal counted as one keeps an instruction at worst)
        op = x[0] & 0xffff
        return x[1:4] if op == OP_COMPOSITE_EXTRACT else x[1:4] + x[5:] if op == OP_EXT_INST else x[1:]
    uses = collections.Counter(itertools.chain.from_iterable(map(ids, m.ins[first:])))
    keep, gone = [], set()
    for x in reversed(m.ins[first:]):
        if x[0] & 0xffff in ops and uses[x[2]] == 1:
            gone.add(x[2])
            for v in ids(x): uses[v] -= 1
        else: keep.append(x)
    keep.reverse()
    m.ins = [x for x in m.ins[:first] if x[0] & 0xffff not in (OP_NAME, OP_DECORATE) or x[1] not in gone] + keep
