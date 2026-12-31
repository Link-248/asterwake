"""Recognise raw load runs and build constant buffer and cached load helpers."""
from spv_module import (LOOP_DONT_UNROLL, NO_RESULT_OPS, OP_ACCESS_CHAIN, OP_BITCAST, OP_BITWISE_AND, OP_BITWISE_OR, OP_BRANCH,
                        OP_BRANCH_CONDITIONAL, OP_COMPOSITE_CONSTRUCT, OP_COMPOSITE_EXTRACT, OP_CONSTANT_NULL, OP_CONTROL_BARRIER,
                        OP_CONVERT_U_TO_PTR, OP_COPY_OBJECT, OP_DECORATE, OP_ENTRY_POINT, OP_FUNCTION, OP_FUNCTION_CALL, OP_FUNCTION_END,
                        OP_FUNCTION_PARAMETER, OP_IADD, OP_IEQUAL_, OP_IMAGE_WRITE, OP_IMUL, OP_INOT_EQUAL, OP_IN_BOUNDS_ACCESS_CHAIN,
                        OP_ISUB, OP_KILL, OP_LABEL, OP_LOAD, OP_LOGICAL_AND, OP_LOGICAL_OR, OP_LOOP_MERGE, OP_MEMORY_BARRIER, OP_NAME,
                        OP_PHI, OP_RETURN_VALUE, OP_SELECT, OP_SELECTION_MERGE, OP_SHL_LOGICAL, OP_SHR_ARITH, OP_SHR_LOGICAL, OP_STORE,
                        OP_TYPE_ARRAY, OP_TYPE_BOOL, OP_TYPE_FUNCTION_, OP_TYPE_INT, OP_TYPE_POINTER, OP_TYPE_STRUCT, OP_TYPE_VECTOR,
                        OP_ULESS_THAN, OP_ULESS_THAN_EQUAL, OP_VARIABLE, OP_VECTOR_INSERT_DYNAMIC, SC_FUNCTION,
                        SC_PHYSICAL_STORAGE_BUFFER, SC_PRIVATE, SC_STORAGE_BUFFER, SC_UNIFORM)


GMEM_RUN_WORDS = 4   # the most words of one run cache_raw_loads reads at once (the translator splits a 128-bit global load into four 32-bit raw loads)
GMEM_CACHE_MIN_CALLS = 4   # a module with fewer raw load calls is left as it is: its few inlined helpers cost little, and its library entry stays the same
_ADDRESS_OPS = {OP_IADD, OP_ISUB, OP_IMUL, OP_SHR_LOGICAL, OP_SHR_ARITH, OP_SHL_LOGICAL, OP_BITWISE_OR, OP_BITWISE_AND, OP_SELECT, OP_ULESS_THAN}   # what an address is worked out with: operands are ids only
                           # (agl's compute shaders with one or two raw loads, which several games ship: their libraries need no update for this pass)
# instructions that may not lie between the calls of one run: they write memory, order memory, end the invocation or call something else
_RUN_BREAKERS = {63, 64, OP_IMAGE_WRITE, 218, 219, 220, 221, OP_CONTROL_BARRIER, OP_MEMORY_BARRIER, OP_KILL, 4416, 4448, 5294, 5295, 5364, 5365, 5380} | set(range(227, 243))


def _store_class(m, defs, p):   # the storage class of the variable a pointer is into (through access chains), or None
    while p in defs and defs[p][0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COPY_OBJECT): p = defs[p][3]
    return m.vars[p][1] if p in m.vars else None


# Keep recursive checks outside the passes that own the module. A recursive closure holds its tables until the worker collects at the end of the batch.
def _loaded_word(v, k, defs, bits_of, load):   # word k of the vector read, through casts and a vector built of another's components
    x = defs.get(bits_of(v))
    if x is None or x[0] & 0xffff != OP_COMPOSITE_EXTRACT or len(x) != 5: return False
    y = defs.get(bits_of(x[3]))
    if y is not None and y[0] & 0xffff == OP_COMPOSITE_CONSTRUCT and len(y) == 7: return _loaded_word(y[3 + x[4]], k, defs, bits_of, load)
    return bits_of(x[3]) == load[2] and x[4] == k


def _raw_load_helper(m, f, tables, wide=False):
    """f's facts when it is a GlobalToStorage raw load helper of one of the pool tables (the variables in tables): two 32-bit integer parameters (the address's low
    and high words), one physical pointer read once, its value (bits unchanged) or 0 returned, nothing written but Function or Private variables, nothing called;
    the table read as [table, 0, word] (a uint pointer of the table's storage class). Else None.
    wide: the translator's 16-byte load instead (a 128-bit global load whose four words the shader uses): the pointer is to a vector of four 32-bit words read
    once, word 0 is returned and words 1..3 are stored to elements 0..2 of one Private array of three words ('words'), 0 returned and stored in no pool"""
    a, e = m.function_range(f)
    body = m.ins[a:e + 1]
    rty = body[0][1]
    params = [x for x in body[1:3] if x[0] & 0xffff == OP_FUNCTION_PARAMETER]
    if len(params) != 2 or (body[3][0] & 0xffff) == OP_FUNCTION_PARAMETER: return None
    if any((m.int_type(t) or (0,))[0] != 32 for t in (rty, params[0][1], params[1][1])): return None
    cu = [x for x in body if x[0] & 0xffff == OP_CONVERT_U_TO_PTR]
    if len(cu) != 1: return None
    sc, pt = m.pointee(cu[0][1])
    if sc != SC_PHYSICAL_STORAGE_BUFFER: return None
    ptr, member = cu[0][2], None
    if m.op(pt) == OP_TYPE_STRUCT:   # a block of one word (GLSL's buffer_reference): its member 0
        uses = [x for x in body if ptr in x[1:] and x is not cu[0]]
        if len(uses) != 1 or uses[0][0] & 0xffff != OP_ACCESS_CHAIN or len(uses[0]) != 5 or uses[0][3] != ptr or m.consts.get(uses[0][4], (0, [1]))[1] != [0]: return None
        member = (uses[0][1], uses[0][4]); ptr = uses[0][2]; pt = m.pointee(uses[0][1])[1]
    if wide:
        vt = m.types.get(pt, [0])
        if vt[0] & 0xffff != OP_TYPE_VECTOR or vt[3] != 4 or m.int_type(vt[2]) != (32, 0): return None
    elif (m.int_type(pt) or (0,))[0] != 32: return None
    uses = [x for x in body if ptr in x[1:] and x[2:3] != [ptr]]
    if len(uses) != 1 or uses[0][0] & 0xffff != OP_LOAD or uses[0][3] != ptr: return None
    load = uses[0]
    defs = {x[2]: x for x in body if len(x) > 2 and (x[0] & 0xffff) not in NO_RESULT_OPS and x[0] & 0xffff != OP_LABEL}
    for x in body:
        op = x[0] & 0xffff
        if op in _RUN_BREAKERS or op == OP_FUNCTION_CALL or (op == OP_STORE and _store_class(m, defs, x[1]) not in (SC_FUNCTION, SC_PRIVATE)): return None
    chains = [x for x in body if x[0] & 0xffff == OP_ACCESS_CHAIN and x[3] in tables]
    if not chains or len({x[3] for x in chains}) != 1 or any(len(x) != 6 or m.consts.get(x[4], (0, [1]))[1] != [0] for x in chains): return None
    tptr = chains[0][1]
    if m.pointee(tptr)[0] not in (SC_UNIFORM, SC_STORAGE_BUFFER) or (m.int_type(m.pointee(tptr)[1]) or (0,))[0] != 32: return None
    def bits_of(v):   # the value through bit-preserving casts
        while v in defs and defs[v][0] & 0xffff in (OP_BITCAST, OP_COPY_OBJECT): v = defs[v][3]
        return v
    zero = lambda v: v in m.consts and m.consts[v][1] == [0] or any(y[0] & 0xffff == OP_CONSTANT_NULL and y[2] == v for y in m.ins[:a])
    rets = [x[1] for x in body if x[0] & 0xffff == OP_RETURN_VALUE]
    facts = {'ret': rty, 'lo': params[0][1], 'hi': params[1][1], 'table': chains[0][3], 'tptr': tptr, 'ity': m.consts[chains[0][4]][0], 'word': pt,
             'pptr': cu[0][1], 'member': member, 'mem': load[4:]}
    if not wide:
        if not rets or any(bits_of(v) != load[2] and not zero(v) for v in rets) or not any(bits_of(v) == load[2] for v in rets): return None
        return facts
    def word(v, k): return _loaded_word(v, k, defs, bits_of, load)
    if not rets or any(not word(v, 0) and not zero(v) for v in rets) or not any(word(v, 0) for v in rets): return None
    def three_words(v):   # a Private array of three of the vector's words
        t = m.types[m.pointee(m.vars[v][0])[1]]
        return m.vars[v][1] == SC_PRIVATE and t[0] & 0xffff == OP_TYPE_ARRAY and t[2] == vt[2] and m.consts.get(t[3], (0, [0]))[1] == [3]
    arrays, kept = set(), set()
    for x in body:
        if x[0] & 0xffff != OP_STORE: continue
        ch = defs.get(x[1])
        if x[1] in m.vars and three_words(x[1]): return None   # the array written whole
        if ch is None or ch[0] & 0xffff != OP_ACCESS_CHAIN or ch[3] not in m.vars or not three_words(ch[3]): continue
        k = m.consts.get(ch[4], (0, [3]))[1][0] if len(ch) == 5 else 3
        if k > 2 or not (word(x[2], k + 1) or zero(x[2])): return None
        arrays.add(ch[3])
        if word(x[2], k + 1): kept.add(k)
    if len(arrays) != 1 or kept != {0, 1, 2}: return None
    return dict(facts, words=arrays.pop())


def _equal_values(m, body):
    """{id: one id for its value}: the translator works a buffer's address out again for every word it reads, so equal sums of equal values have to compare equal.
    The id is for comparing only: its definition need not dominate the other ids' uses."""
    same, sums = {}, {}
    for v, (_, w) in m.consts.items():
        if len(w) == 1: same[v] = sums.setdefault(w[0], v)
    for x in body:   # a definition stands before its uses, but for an OpPhi's
        op = x[0] & 0xffff
        if op in (OP_BITCAST, OP_COPY_OBJECT): same[x[2]] = same.get(x[3], x[3])
        elif op in _ADDRESS_OPS: same[x[2]] = sums.setdefault((op, *(same.get(v, v) for v in x[3:])), x[2])
    return same


def buffer_loads(m, tables):
    """Words read through a constant buffer's 64-bit handle (cx[URb][offset], the translator's ABindlessConstant: address >> 4 in bits 0..44, size >> 4 in bits 45..63)
    read directly: the buffer is looked up in the pool table once, where its handle is known, and every word is then one load at the buffer's host address + offset,
    with a comparison against its end instead of a lookup. A word outside the buffer, or in no pool, is 0 as before.

    A buffer that runs over the end of its table entry goes on in the next one when that starts there (sparse pools: neighbouring pages need not be neighbours in host
    memory). ponytail: two entries, enough for the 64 KiB a constant buffer can have on pages of 64 KiB; past the second one a word reads 0, and so does a buffer that starts
    in no pool. A third needs one more comparison in read.

    Why: a material shader reads 100 to 400 such words from a handful of buffers in turn. The entry cache_raw_loads keeps is the last buffer's, so most reads searched the
    table again, each inlined with its search loops: up to 70,000 instructions and 600 loops in one of PRAGMATA's shaders on Turnip. → the number of loads replaced"""
    if not tables: return 0
    ent = m.entry_function()
    fns = [m.ins[a][2] for a, _ in m.functions()]
    helpers = {f: h for f in fns if f != ent for h in [_raw_load_helper(m, f, tables)] if h}
    if not helpers: return 0
    made, done = {}, 0
    for f in fns:
        if f in helpers: continue
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        same = _equal_values(m, body)
        defs, at, uses = {}, {}, {}
        for k, x in enumerate(body):
            op = x[0] & 0xffff
            if op not in NO_RESULT_OPS and op != OP_LABEL and len(x) > 2: defs[x[2]] = x; at[x[2]] = k
            for v in set(x[1:]): uses.setdefault(v, []).append(x)
        def strip(v):
            while v in defs and defs[v][0] & 0xffff in (OP_BITCAST, OP_COPY_OBJECT): v = defs[v][3]
            return v
        def eq(u, v): return same.get(u, u) == same.get(v, v)   # noqa: B023   (called within this function scan)
        def cval(v):
            w = m.consts.get(same.get(v, v), (0, ()))[1]   # noqa: B023   (called within this function scan)
            return w[0] if len(w) == 1 else None
        def args(v, op):   # the operands of v's definition when it is an op, both ways round for a commutative one
            x = defs.get(strip(v))   # noqa: B023   (called within this function scan)
            if x is None or x[0] & 0xffff != op: return []
            return [x[3:], x[:2:-1]] if op in (OP_IADD, OP_BITWISE_AND, OP_BITWISE_OR) else [x[3:]]
        def add(lo, hi):   # (hi:lo) = (h:p) + q with the translator's carry → (p, q, h)
            for p, q in args(lo, OP_IADD):
                for h, s in args(hi, OP_IADD):
                    for t, one, zero in args(s, OP_SELECT):
                        if cval(one) == 1 and cval(zero) == 0 and any(eq(total, lo) and eq(part, p) for total, part in args(t, OP_ULESS_THAN)): yield p, q, h
        def handle(lo, hi):   # (hi:lo) = the address of a handle → (its low word, its high word)
            for w, four in args(lo, OP_SHL_LOGICAL):
                for o, mask in args(hi, OP_BITWISE_AND):
                    for up, down in args(o, OP_BITWISE_OR):
                        for h, four2 in args(up, OP_SHL_LOGICAL):
                            if cval(four) == 4 and cval(four2) == 4 and cval(mask) == 0x1ffff and any(eq(v, w) and cval(n) == 28 for v, n in args(down, OP_SHR_LOGICAL)): return w, h
        def indexed(lo, hi):   # ... or that and a signed index → (low, high, index or None)
            got = handle(lo, hi)
            if got: return (*got, None)
            for p, q, h in add(lo, hi):
                for h0, s in args(h, OP_IADD):
                    if any(eq(v, q) and cval(n) == 31 for v, n in args(s, OP_SHR_ARITH)):
                        got = handle(p, h0)
                        if got: return (*got, q)
        def parse(lo, hi):   # ... and a constant → (low, high, index or None, constant)
            got = indexed(lo, hi)
            if got: return (*got, 0)
            for p, q, h in add(lo, hi):
                n = cval(q)
                if n is None: continue
                for h0 in [y for y, minus in args(h, OP_IADD) if cval(minus) == 0xffffffff] if n >> 31 else [h]:
                    got = indexed(p, h0)
                    if got: return (*got, n)
        def bounded(v, hi):   # every use drops the word outside the handle's size: Select(offset < size, word, 0)
            pending = [v]   # follow copies without keeping this module alive in a recursive closure
            while pending:
                v = pending.pop()
                for x in uses.get(v, ()):   # noqa: B023   (called within this function scan)
                    op = x[0] & 0xffff
                    if op == OP_FUNCTION_CALL and x[2] == v: continue
                    if op in (OP_BITCAST, OP_COPY_OBJECT):
                        if x[2] != v: pending.append(x[2])
                        continue
                    if op != OP_SELECT or not eq(x[4], v) or m.consts.get(x[5], (0, [1]))[1] != [0]: return False
                    if not any(eq(b, hi) or any(eq(w, hi) and cval(n) == 13 for w, n in args(b, OP_SHR_LOGICAL)) for _, b in args(x[3], OP_ULESS_THAN)): return False
            return True
        groups = {}
        for k, x in enumerate(body):
            if x[0] & 0xffff != OP_FUNCTION_CALL or x[3] not in helpers or len(x) != 6: continue
            got = parse(x[4], x[5])
            if got and bounded(x[2], got[1]): groups.setdefault((x[3], strip(got[0]), strip(got[1])), []).append((k, x, *got[2:]))
        after, rep = {}, {}
        for (helper, lo, hi), calls in groups.items():
            if lo not in defs or hi not in defs: continue
            u32 = m.add_type(OP_TYPE_INT, 32, 0)
            if helper not in made: made[helper] = _buffer_fns(m, helpers[helper])
            find, read, pair, v4, v2 = made[helper]
            def u(v, out):   # v as an unsigned word
                r = m.new_id(); out.append([4 << 16 | OP_BITCAST, u32, r, v]); return r   # noqa: B023   (called within this group)
            k = max(at[lo], at[hi])
            while body[k + 1][0] & 0xffff in (OP_PHI, OP_VARIABLE): k += 1
            use = min(k0 for k0, *_ in calls) - 1
            if not any(x[0] & 0xffff == OP_LABEL for x in body[k:use + 1]): k = use   # in the handle's own block: at the first read, so that the handles' loads stay together
            new = after.setdefault(k, [])
            s, p, l = m.new_id(), m.new_id(), m.new_id()
            new.append([6 << 16 | OP_FUNCTION_CALL, pair, s, find, u(lo, new), u(hi, new)])
            new += [[5 << 16 | OP_COMPOSITE_EXTRACT, v4, p, s, 0], [5 << 16 | OP_COMPOSITE_EXTRACT, v2, l, s, 1]]
            for k, x, idx, n in calls:
                out = rep[k] = []
                off = m.add_const(u32, n)
                if idx is not None:
                    i = u(idx, out); off = i
                    if n: off = m.new_id(); out.append([5 << 16 | OP_IADD, u32, off, i, m.add_const(u32, n)])
                w = m.new_id()
                out += [[7 << 16 | OP_FUNCTION_CALL, u32, w, read, p, l, off], [4 << 16 | (OP_COPY_OBJECT if x[1] == u32 else OP_BITCAST), x[1], x[2], w]]
                done += 1
        if not rep: continue
        a, e = m.function_range(f)   # (the declarations moved it)
        m.ins[a:e + 1] = [y for k, x in enumerate(body) for y in (*rep.get(k, [x]), *after.get(k, ()))]
    if done:
        _drop_uncalled(m, helpers)
        m.index()
    return done


def _drop_uncalled(m, helpers):   # the helpers no call is left to
    called = {x[3] for x in m.ins if x[0] & 0xffff == OP_FUNCTION_CALL}
    for f in helpers:
        if f in called: continue
        a, e = m.function_range(f)
        gone = {x[1] if x[0] & 0xffff == OP_LABEL else x[2] for x in m.ins[a:e + 1] if (x[0] & 0xffff) not in NO_RESULT_OPS and len(x) > 2 or x[0] & 0xffff == OP_LABEL}
        del m.ins[a:e + 1]
        m.ins = [y for y in m.ins if not ((y[0] & 0xffff) in (OP_NAME, OP_DECORATE) and y[1] in gone)]


def _buffer_fns(m, h):
    """buffer_loads' two functions for a raw load helper of facts h:
    find(handle low, high) → {(host address of the buffer in its table entry, in the next entry), (bytes up to the entry's end, bytes that can be read)}
    read(those two, byte offset) → the word there, 0 past the bytes that can be read"""
    ins = []
    bty = m.add_type(OP_TYPE_BOOL); u32 = m.add_type(OP_TYPE_INT, 32, 0); u64 = m.add_type(OP_TYPE_INT, 64, 0)
    v2 = m.add_type(OP_TYPE_VECTOR, u32, 2); v4 = m.add_type(OP_TYPE_VECTOR, u32, 4)
    pair = m.new_id(); x = [4 << 16 | OP_TYPE_STRUCT, pair, v4, v2]; m._insert_decl(x); m.types[pair] = x
    ity, tptr, table = h['ity'], h['tptr'], h['table']
    U = lambda n: m.add_const(u32, n)
    I = lambda n: m.add_const(ity, n)
    def op(o, *w): ins.append([(len(w) + 1) << 16 | o, *w])
    def val(o, ty, *w):
        r = m.new_id(); ins.append([(len(w) + 3) << 16 | o, ty, r, *w]); return r
    def cast(v, frm, to): return v if frm == to else val(OP_BITCAST, to, v)
    def word(idx, w):   # table word w of entry idx
        p = val(OP_ACCESS_CHAIN, tptr, table, I(0), val(OP_IADD, ity, val(OP_IMUL, ity, idx, I(8)), I(w)))
        ty = m.pointee(tptr)[1]
        return cast(val(OP_LOAD, ty, p), ty, u32)
    def both(p, q): return val(OP_LOGICAL_AND, bty, p, q)
    def pick(c, t, f): return val(OP_SELECT, u32, c, t, f)
    def lt(a, b): return val(OP_ULESS_THAN, bty, a, b)
    def lt64(alo, ahi, blo, bhi, last=OP_ULESS_THAN):
        return val(OP_LOGICAL_OR, bty, lt(ahi, bhi), both(val(OP_IEQUAL_, bty, ahi, bhi), val(last, bty, alo, blo)))
    def add64(alo, ahi, blo, bhi):
        lo = val(OP_IADD, u32, alo, blo)
        return lo, val(OP_IADD, u32, val(OP_IADD, u32, ahi, bhi), pick(lt(lo, alo), U(1), U(0)))
    def shift(o, v, n): return val(o, u32, v, U(n))
    def function(ret, *params):
        fid, ps = m.new_id(), [m.new_id() for _ in params]
        fty = m.add_type(OP_TYPE_FUNCTION_, ret, *params)
        op(OP_FUNCTION, ret, fid, 0, fty)
        for t, p in zip(params, ps): op(OP_FUNCTION_PARAMETER, t, p)
        start = m.new_id(); op(OP_LABEL, start)
        return fid, ps, start
    find, (hlo, hhi), E = function(pair, u32, u32)
    blo = shift(OP_SHL_LOGICAL, hlo, 4)
    bhi = val(OP_BITWISE_AND, u32, val(OP_BITWISE_OR, u32, shift(OP_SHL_LOGICAL, hhi, 4), shift(OP_SHR_LOGICAL, hlo, 28)), U(0x1ffff))
    size = shift(OP_SHL_LOGICAL, shift(OP_SHR_LOGICAL, hhi, 13), 4)
    def left(elo, ehi):   # the bytes from the buffer's start to an end past it, at most 2^32 - 1
        high = val(OP_ISUB, u32, val(OP_ISUB, u32, ehi, bhi), pick(lt(elo, blo), U(1), U(0)))
        return pick(val(OP_IEQUAL_, bty, high, U(0)), val(OP_ISUB, u32, elo, blo), U(0xffffffff))
    def least(p, q): return pick(lt(p, q), p, q)
    # the entry: the 2 MiB chunk's hint, else the search for the last entry that starts at or below the address (as the helper does)
    chunk = val(OP_BITWISE_OR, u32, shift(OP_SHL_LOGICAL, bhi, 11), shift(OP_SHR_LOGICAL, blo, 21))
    hint = word(cast(val(OP_BITWISE_AND, u32, chunk, U(8191)), u32, ity), 6)
    held = val(OP_BITWISE_AND, u32, hint, U(8191)); held_i = cast(held, u32, ity)
    good = both(both(val(OP_INOT_EQUAL, bty, held, U(0)), val(OP_IEQUAL_, bty, shift(OP_SHR_LOGICAL, hint, 13), chunk)),
                both(lt(bhi, U(256)), lt64(blo, bhi, word(held_i, 2), word(held_i, 3))))
    S, H, B, C, M, K, W, D, x0, x1, s0, s1 = (m.new_id() for _ in range(12))
    op(OP_SELECTION_MERGE, K, 0); op(OP_BRANCH_CONDITIONAL, good, K, S)
    op(OP_LABEL, S); op(OP_BRANCH, H)
    op(OP_LABEL, H)
    op(OP_PHI, ity, x0, I(0), S, x1, C); op(OP_PHI, ity, s0, I(4096), S, s1, C)
    op(OP_LOOP_MERGE, M, C, LOOP_DONT_UNROLL); op(OP_BRANCH, B)
    op(OP_LABEL, B)
    nx = val(OP_IADD, ity, x0, s0)
    op(OP_SELECT, ity, x1, lt64(word(nx, 0), word(nx, 1), blo, bhi, OP_ULESS_THAN_EQUAL), nx, x0)
    op(OP_SHR_LOGICAL, ity, s1, s0, I(1))
    more = val(OP_INOT_EQUAL, bty, s1, I(0))
    op(OP_BRANCH, C); op(OP_LABEL, C); op(OP_BRANCH_CONDITIONAL, more, H, M)
    op(OP_LABEL, M); op(OP_BRANCH, K)
    op(OP_LABEL, K)
    idx = val(OP_PHI, ity, held_i, E, x1, M)
    slo, shi, elo, ehi, dlo, dhi = (word(idx, w) for w in range(6))
    found = both(lt64(slo, shi, blo, bhi, OP_ULESS_THAN_EQUAL), lt64(blo, bhi, elo, ehi))
    plo, phi = add64(blo, bhi, dlo, dhi)
    plo, phi = pick(found, plo, word(I(0), 6)), pick(found, phi, word(I(0), 7))   # in no entry: the table's sink, which any shader may read
    split = pick(found, left(elo, ehi), U(0))
    limit = least(size, split)
    over = both(found, lt(split, size))
    op(OP_SELECTION_MERGE, D, 0); op(OP_BRANCH_CONDITIONAL, over, W, D)
    # the buffer runs over the entry's end: the next entry, when it starts there (entries are sorted, unused ones start at ~0; the last one has no next)
    op(OP_LABEL, W)
    last = val(OP_IEQUAL_, bty, idx, I(8191))
    nxt = val(OP_IADD, ity, idx, val(OP_SELECT, ity, last, I(0), I(1)))
    s2lo, s2hi, e2lo, e2hi, d2lo, d2hi = (word(nxt, w) for w in range(6))
    joined = both(val(OP_IEQUAL_, bty, s2lo, elo), val(OP_IEQUAL_, bty, s2hi, ehi))
    limit2 = pick(joined, least(size, left(e2lo, e2hi)), limit)
    qlo, qhi = add64(blo, bhi, d2lo, d2hi)
    op(OP_BRANCH, D)
    op(OP_LABEL, D)
    rlo, rhi, lim = (val(OP_PHI, u32, v, K, w, W) for v, w in ((plo, qlo), (phi, qhi), (limit, limit2)))
    op(OP_RETURN_VALUE, val(OP_COMPOSITE_CONSTRUCT, pair, val(OP_COMPOSITE_CONSTRUCT, v4, plo, phi, rlo, rhi), val(OP_COMPOSITE_CONSTRUCT, v2, split, lim)))
    op(OP_FUNCTION_END)
    read, (hosts, ends, off), _ = function(u32, v4, v2, u32)
    part = lambda v, k: val(OP_COMPOSITE_EXTRACT, u32, v, k)
    ok = lt(off, part(ends, 1))
    o = pick(ok, off, U(0))
    first = lt(o, part(ends, 0))
    alo, ahi = add64(pick(first, part(hosts, 0), part(hosts, 2)), pick(first, part(hosts, 1), part(hosts, 3)), o, U(0))
    p = val(OP_CONVERT_U_TO_PTR, h['pptr'], val(OP_BITCAST, u64, val(OP_COMPOSITE_CONSTRUCT, v2, alo, ahi)))
    if h['member']: p = val(OP_ACCESS_CHAIN, h['member'][0], p, h['member'][1])
    op(OP_RETURN_VALUE, pick(ok, cast(val(OP_LOAD, h['word'], p, *h['mem']), h['word'], u32), U(0)))
    op(OP_FUNCTION_END)
    m.ins += ins
    return find, read, pair, v4, v2


def cache_raw_loads(m, tables, made=None):
    """The GlobalToStorage raw load helpers' calls (a guest global load whose address the shader read from memory: docs/reference/shaders.md, Global memory at an
    address loaded from memory) replaced by calls of one generated function per helper and run length: the pool table entry of the last access kept in six Private
    words (start, end, delta), and a run of up to four words at one base address (the translator splits a 128-bit load into four calls at +0, +4, +8, +12 of the
    same 64-bit address) read at once when the entry holds all of them: no table read, no branch taken. Otherwise (the first access of an invocation, another pool,
    a run that leaves its entry) a cold loop looks each word up as the helper does (the 2 MiB chunk's hint, else the 13-step search), keeps its entry and reads it; an
    address in no entry reads the table's sink (entry 0, words 6 and 7) and gives 0, as the helper gives 0. The value of every word is the helper's.

    Why: the driver inlines every call, each with the helper's branches and search loop, so a vertex shader of 253 calls became ~1,000 small blocks; Turnip's ir3
    then spilled heavily (Ocarina of Time b1f06157308e3b22: 48 registers, 1,859 + 3,832 spill instructions, 2 us a vertex against 0.03 on Qualcomm's driver). With one
    likely-taken branch a run: 77 lookups instead of 253, 2.8x faster on Turnip, 2x on Qualcomm's driver (docs/reference/shaders.md, Raw global memory loads one block
    each on Turnip). tables: the pool table variables (reflection kind GMEM_MAP). made (a dict, when given) gets
    {generated function: (its words, the helper's facts)} for direct_raw_loads. → the number of calls replaced"""
    if not tables: return 0
    ent = m.entry_function()
    fns = [m.ins[a][2] for a, _ in m.functions()]
    helpers = {f: h for f in fns if f != ent for h in [_raw_load_helper(m, f, tables)] if h}
    if not helpers: return 0
    # runs of calls: one block, consecutive calls of one helper, nothing between them that writes or orders memory, addresses (H:B) + c, c + 4, ... (no carry out of c)
    runs = []
    for f in fns:
        if f in helpers: continue
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        defs = {x[2]: x for x in body if len(x) > 2 and (x[0] & 0xffff) not in NO_RESULT_OPS and x[0] & 0xffff != OP_LABEL}
        same = _equal_values(m, body)
        def root(v): return same.get(v, v)   # noqa: B023   (called within this function scan)
        def cval(v):
            v = root(v)
            return m.consts[v][1][0] if v in m.consts and len(m.consts[v][1]) == 1 else None
        def addr(lo, hi):   # (B, H, c): the address is (H:B) + c, c a 32-bit constant, the high word with the translator's carry (B + c < B)
            x = defs.get(root(lo))
            if x is not None and x[0] & 0xffff == OP_IADD and (cval(x[3]) is not None) != (cval(x[4]) is not None):
                b, c = (root(x[4]), cval(x[3])) if cval(x[3]) is not None else (root(x[3]), cval(x[4]))
                y = defs.get(root(hi))
                if y is None or y[0] & 0xffff != OP_IADD: return (b, root(hi), c) if c == 0 else None
                for h, s in ((y[3], y[4]), (y[4], y[3])):
                    s = defs.get(root(s))
                    if s is None or s[0] & 0xffff != OP_SELECT or cval(s[4]) != 1 or cval(s[5]) != 0: continue
                    lt = defs.get(root(s[3]))
                    if lt is not None and lt[0] & 0xffff == OP_ULESS_THAN and root(lt[3]) == root(lo) and root(lt[4]) == b: return (b, root(h), c)
                return None
            return (root(lo), root(hi), 0)
        cur = []
        for k, x in enumerate(body):
            op = x[0] & 0xffff
            if op == OP_FUNCTION_CALL and x[3] in helpers and len(x) == 6:
                ad = addr(x[4], x[5])
                if (cur and ad is not None and cur[-1][2] is not None and x[3] == cur[-1][1][3] and ad[:2] == cur[-1][2][:2] and ad[2] == cur[-1][2][2] + 4
                        and len(cur) < GMEM_RUN_WORDS):
                    cur.append((k, x, ad)); continue
                if cur: runs.append((f, cur))
                cur = [(k, x, ad)]; continue
            if op == OP_LABEL or op in _RUN_BREAKERS or op == OP_FUNCTION_CALL or (op == OP_STORE and _store_class(m, defs, x[1]) not in (SC_FUNCTION, SC_PRIVATE)):
                if cur: runs.append((f, cur))
                cur = []
        if cur: runs.append((f, cur))
    if sum(len(c) for _, c in runs) < GMEM_CACHE_MIN_CALLS: return 0
    # declarations
    bty = m.add_type(OP_TYPE_BOOL)
    u32 = m.add_type(OP_TYPE_INT, 32, 0)
    v2 = m.add_type(OP_TYPE_VECTOR, u32, 2)
    v4 = m.add_type(OP_TYPE_VECTOR, u32, 4)
    u64 = m.add_type(OP_TYPE_INT, 64, 0)
    ppriv = m.add_type(OP_TYPE_POINTER, SC_PRIVATE, u32)
    U = {v: m.add_const(u32, v) for v in (0, 1, 4, 11, 13, 21, 256, 8191, 0xffffffff)}
    U.update({4 * k: m.add_const(u32, 4 * k) for k in range(1, GMEM_RUN_WORDS)})
    z4 = m.new_id(); m._insert_decl([3 << 16 | OP_CONSTANT_NULL, v4, z4])
    caches, gfns, new_globals = {}, {}, []
    for h in helpers.values():
        if h['table'] in caches: continue
        cv = []
        for k in range(6):   # start (low, high), end (low, high), delta (low, high): an empty entry at first (start ~0, end 0)
            i = m.new_id(); m._insert_decl([5 << 16 | OP_VARIABLE, ppriv, i, SC_PRIVATE, U[0xffffffff] if k < 2 else U[0]]); cv.append(i); new_globals.append(i)
        caches[h['table']] = cv
    if m.header[1] >= 0x10400:   # SPIR-V 1.4: the entry point lists every global variable it uses
        m.entry = m.entry + new_globals; m.entry[0] = len(m.entry) << 16 | OP_ENTRY_POINT
        m.ins[next(k for k, x in enumerate(m.ins) if x[0] & 0xffff == OP_ENTRY_POINT)] = m.entry
    for f, h in helpers.items():
        for n in sorted({len(c) for g, c in runs if c[0][1][3] == f}):
            gfns[f, n] = _cached_load_fn(m, h, n, caches[h['table']], f, dict(bool=bty, u32=u32, v2=v2, v4=v4, u64=u64, z4=z4, U=U))
            if made is not None: made[gfns[f, n]] = (n, h)
    # the call sites
    done = 0
    for f in fns:
        if f in helpers: continue
        mine = [c for g, c in runs if g == f]
        if not mine: continue
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        rep = {}
        for c in mine:
            k0, x0, _ = c[0]; n = len(c); r = m.new_id()
            new = [[6 << 16 | OP_FUNCTION_CALL, v4, r, gfns[x0[3], n], x0[4], x0[5]]]
            for j, (_, x, _) in enumerate(c):
                w = m.new_id()
                new += [[5 << 16 | OP_COMPOSITE_EXTRACT, u32, w, r, j], [4 << 16 | (OP_COPY_OBJECT if x[1] == u32 else OP_BITCAST), x[1], x[2], w]]
            rep[k0] = new
            for k, _, _ in c[1:]: rep[k] = []
            done += n
        out = []
        for k, x in enumerate(body): out += rep.get(k, [x])
        m.ins[a:e + 1] = out
    _drop_uncalled(m, helpers)
    m.index()
    return done


def _cached_load_fn(m, h, n, cache, helper, T):
    """cache_raw_loads' function for runs of n words of helper h: (low, high) of the first word → uvec4 of the n words' bits (the rest 0)"""
    ins = []
    bty, u32, v2, v4, u64, z4, U = T['bool'], T['u32'], T['v2'], T['v4'], T['u64'], T['z4'], T['U']
    ity, tptr, table = h['ity'], h['tptr'], h['table']
    def op(o, *w): ins.append([(len(w) + 1) << 16 | o, *w])
    def val(o, ty, *w):
        r = m.new_id(); ins.append([(len(w) + 3) << 16 | o, ty, r, *w]); return r
    def cast(v, frm, to): return v if frm == to else val(OP_BITCAST, to, v)
    I = {v: m.add_const(ity, v) for v in (0, 1, 2, 3, 4, 5, 6, 7, 8, 4096)}
    def word(idx_i, w):   # table word w of entry idx (an int of the index type) → u32
        p = val(OP_ACCESS_CHAIN, tptr, table, I[0], val(OP_IADD, ity, val(OP_IMUL, ity, idx_i, I[8]), I[w]))
        return cast(val(OP_LOAD, m.pointee(tptr)[1], p), m.pointee(tptr)[1], u32)
    def lt(ahi, alo, bhi, blo, eq=False):   # (ahi:alo) < (bhi:blo), or <=
        return val(OP_LOGICAL_OR, bty, val(OP_ULESS_THAN, bty, ahi, bhi),
                   val(OP_LOGICAL_AND, bty, val(OP_IEQUAL_, bty, ahi, bhi), val(OP_ULESS_THAN_EQUAL if eq else OP_ULESS_THAN, bty, alo, blo)))
    def add64(alo, ahi, blo, bhi):
        lo = val(OP_IADD, u32, alo, blo)
        return lo, val(OP_IADD, u32, val(OP_IADD, u32, ahi, bhi), val(OP_SELECT, u32, val(OP_ULESS_THAN, bty, lo, alo), U[1], U[0]))
    def access(alo, ahi):   # the word at a physical address
        p = val(OP_CONVERT_U_TO_PTR, h['pptr'], val(OP_BITCAST, u64, val(OP_COMPOSITE_CONSTRUCT, v2, alo, ahi)))
        if h['member']: p = val(OP_ACCESS_CHAIN, h['member'][0], p, h['member'][1])
        return cast(val(OP_LOAD, h['word'], p, *h['mem']), h['word'], u32)
    fid, plo, phi = m.new_id(), m.new_id(), m.new_id()
    fty = m.add_type(OP_TYPE_FUNCTION_, v4, h['lo'], h['hi'])
    E, HOT, COLD, M = m.new_id(), m.new_id(), m.new_id(), m.new_id()
    ins += [[5 << 16 | OP_FUNCTION, v4, fid, 0, fty], [3 << 16 | OP_FUNCTION_PARAMETER, h['lo'], plo], [3 << 16 | OP_FUNCTION_PARAMETER, h['hi'], phi]]
    op(OP_LABEL, E)
    lu, hu = cast(plo, h['lo'], u32), cast(phi, h['hi'], u32)
    al, ah = [lu], [hu]
    for k in range(1, n):
        x, y = add64(lu, hu, U[4 * k], U[0]); al.append(x); ah.append(y)
    c = [val(OP_LOAD, u32, v) for v in cache]
    hit = val(OP_LOGICAL_AND, bty, lt(c[1], c[0], hu, lu, eq=True), lt(ah[-1], al[-1], c[3], c[2]))
    op(OP_SELECTION_MERGE, M, 0); op(OP_BRANCH_CONDITIONAL, hit, HOT, COLD)
    # every word in the kept entry
    op(OP_LABEL, HOT)
    hv = [access(*add64(al[k], ah[k], c[4], c[5])) for k in range(n)]
    hr = val(OP_COMPOSITE_CONSTRUCT, v4, *hv, *[U[0]] * (4 - n))
    op(OP_BRANCH, M)
    # each word looked up: hint, else search; its entry kept when it holds the word
    LH, LB, LC, LM, SB, SH, SBB, SC, SM, SMM = (m.new_id() for _ in range(10))
    k0, acc, k1, acc2, x0, s0, x1, s1 = (m.new_id() for _ in range(8))
    op(OP_LABEL, COLD); op(OP_BRANCH, LH)
    op(OP_LABEL, LH)
    ins.append([7 << 16 | OP_PHI, u32, k0, U[0], COLD, k1, LC]); ins.append([7 << 16 | OP_PHI, v4, acc, z4, COLD, acc2, LC])
    op(OP_LOOP_MERGE, LM, LC, LOOP_DONT_UNROLL); op(OP_BRANCH, LB)
    op(OP_LABEL, LB)
    x, y = add64(lu, hu, val(OP_IMUL, u32, k0, U[4]), U[0])
    chunk = val(OP_BITWISE_OR, u32, val(OP_SHL_LOGICAL, u32, y, U[11]), val(OP_SHR_LOGICAL, u32, x, U[21]))
    hw = word(cast(val(OP_BITWISE_AND, u32, chunk, U[8191]), u32, ity), 6)
    hidx = val(OP_BITWISE_AND, u32, hw, U[8191])
    hok = val(OP_LOGICAL_AND, bty, val(OP_LOGICAL_AND, bty, val(OP_INOT_EQUAL, bty, hidx, U[0]), val(OP_IEQUAL_, bty, val(OP_SHR_LOGICAL, u32, hw, U[13]), chunk)),
              val(OP_ULESS_THAN, bty, y, U[256]))
    hidx_i = cast(hidx, u32, ity)
    hok = val(OP_LOGICAL_AND, bty, hok, lt(y, x, word(hidx_i, 3), word(hidx_i, 2)))
    op(OP_SELECTION_MERGE, SMM, 0); op(OP_BRANCH_CONDITIONAL, hok, SMM, SB)
    op(OP_LABEL, SB); op(OP_BRANCH, SH)
    op(OP_LABEL, SH)
    ins.append([7 << 16 | OP_PHI, ity, x0, I[0], SB, x1, SC]); ins.append([7 << 16 | OP_PHI, ity, s0, I[4096], SB, s1, SC])
    op(OP_LOOP_MERGE, SM, SC, LOOP_DONT_UNROLL); op(OP_BRANCH, SBB)
    op(OP_LABEL, SBB)
    nx = val(OP_IADD, ity, x0, s0)
    ins.append([6 << 16 | OP_SELECT, ity, x1, lt(word(nx, 1), word(nx, 0), y, x, eq=True), nx, x0])
    ins.append([5 << 16 | OP_SHR_LOGICAL, ity, s1, s0, I[1]])
    more = val(OP_INOT_EQUAL, bty, s1, I[0])
    op(OP_BRANCH, SC); op(OP_LABEL, SC); op(OP_BRANCH_CONDITIONAL, more, SH, SM)
    op(OP_LABEL, SM); op(OP_BRANCH, SMM)
    op(OP_LABEL, SMM)
    idx = val(OP_PHI, ity, hidx_i, LB, x1, SM)
    ws = [word(idx, w) for w in range(6)]
    found = val(OP_LOGICAL_AND, bty, lt(ws[1], ws[0], y, x, eq=True), lt(y, x, ws[3], ws[2]))
    for v, wv in zip(cache, ws):
        op(OP_STORE, v, val(OP_SELECT, u32, found, wv, val(OP_LOAD, u32, v)))
    pl, ph = add64(x, y, ws[4], ws[5])
    sink = [word(I[0], 6), word(I[0], 7)]
    got = access(val(OP_SELECT, u32, found, pl, sink[0]), val(OP_SELECT, u32, found, ph, sink[1]))
    ins.append([6 << 16 | OP_VECTOR_INSERT_DYNAMIC, v4, acc2, acc, val(OP_SELECT, u32, found, got, U[0]), k0])
    ins.append([5 << 16 | OP_IADD, u32, k1, k0, U[1]])
    more2 = val(OP_ULESS_THAN, bty, k1, m.add_const(u32, n))
    op(OP_BRANCH, LC); op(OP_LABEL, LC); op(OP_BRANCH_CONDITIONAL, more2, LH, LM)
    op(OP_LABEL, LM); op(OP_BRANCH, M)
    op(OP_LABEL, M)
    op(OP_RETURN_VALUE, val(OP_PHI, v4, hr, HOT, acc2, LM))
    op(OP_FUNCTION_END)
    m.ins += ins
    return fid
