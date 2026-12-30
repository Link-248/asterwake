"""Read global memory through entries found once per draw."""
import collections
from spv_loads import _RUN_BREAKERS, _raw_load_helper
from spv_module import (DEC_BUFFER_BLOCK, NO_RESULT_OPS, OP_ACCESS_CHAIN, OP_BITCAST, OP_BITWISE_AND, OP_BITWISE_OR, OP_BRANCH,
                        OP_BRANCH_CONDITIONAL, OP_COMPOSITE_CONSTRUCT, OP_COMPOSITE_EXTRACT, OP_CONVERT_U_TO_PTR, OP_COPY_OBJECT,
                        OP_DECORATE, OP_FUNCTION, OP_FUNCTION_CALL, OP_IADD, OP_IEQUAL_, OP_IMUL, OP_INOT_EQUAL,
                        OP_IN_BOUNDS_ACCESS_CHAIN, OP_ISUB, OP_LABEL, OP_LOAD, OP_LOGICAL_AND, OP_LOGICAL_OR, OP_MEMBER_DECORATE, OP_PHI,
                        OP_RETURN, OP_SELECT, OP_SELECTION_MERGE, OP_SHL_LOGICAL, OP_SHR_LOGICAL, OP_STORE, OP_TYPE_ARRAY, OP_TYPE_BOOL,
                        OP_TYPE_INT, OP_TYPE_MATRIX, OP_TYPE_STRUCT, OP_TYPE_VECTOR, OP_ULESS_THAN, OP_ULESS_THAN_EQUAL,
                        OP_UMUL_EXTENDED, OP_VARIABLE, SC_FUNCTION, SC_OUTPUT, SC_PRIVATE, SC_STORAGE_BUFFER, SC_UNIFORM, _clone_remap,
                        _dominance)


GMEM_STEPS = 13            # the table search's steps (dmsh_abi.h DMSH_GMEM_MAP_ENTRIES 8192: the first step is 4096)
GMEM_DIRECT_SPAN = 4096    # the most bytes one shared check of direct_raw_loads covers; a failed check reads that far past the sink, and 8 KiB follow it (vka_mem.c vka_mem_sink)
# what main may not hold for direct_raw_loads: loops, phis, an early end, and whatever may not run twice or lies between the calls of a run (_RUN_BREAKERS)
_DIRECT_BREAKERS = _RUN_BREAKERS | {245, 246} | set(range(251, 256))   # OpPhi, OpLoopMerge; OpSwitch, OpKill, the returns, OpUnreachable


def _output_written(v, idx, stored, parts):   # this run of main has stored the whole of what the path names: it, or each of its parts
    n = parts(v, idx)
    return any(s == (v, idx[:len(s[1])]) for s in stored) or n > 0 and all(_output_written(v, idx + (k,), stored, parts) for k in range(n))


def _pointer_words(v, defs, strip, ptr_word, depth=4):   # the pointer words among the terms of a sum
    v = strip(v)
    if ptr_word(v): return [v]
    x = defs.get(v)
    if not depth or x is None or x[0] & 0xffff != OP_IADD: return []
    return _pointer_words(x[3], defs, strip, ptr_word, depth - 1) + _pointer_words(x[4], defs, strip, ptr_word, depth - 1)


def direct_raw_loads(m, tables, runs):
    """A vertex shader whose main has no loop and whose raw global memory loads all take their address from pointers the game keeps in a storage buffer
    (pointer + offset: a light-probe grid read per vertex, Ocarina of Time's models), rewritten so that the vertex path has no pool table lookup left:

    - For each pointer the pool table entry holding it is found from values that are the same for every vertex of a draw: an entry already found for an earlier
      pointer when it holds this one, else the table's 2 MiB hint as the helper tests it, else, in a block that only then runs, the hint of the next or the previous
      chunk when its entry holds the pointer (a pool that starts or ends inside the chunk), else, in a block inside that, the helper's 13-step search written
      straight. A driver that runs draw-constant code once a draw (Turnip's preamble) hoists all of it, the blocks included. The entry's end is taken no further
      than the next entry's start: below that the helper's search (the last entry starting at or below an address) finds this entry for any address.
    - main runs once as a copy in which every load checks its address against its pointer's entry with plain arithmetic (start <= address, the last byte
      read < end, no wrap) and reads address + delta directly; a load whose check fails reads the table's sink instead, so no address outside a pool is read, and
      clears a flag. The 16-byte loads of one record (pointer + (X + c) * S for one X and several constants c) share one check of the record's first and last byte.
    - When the flag is clear at the end, the module's own main (unchanged, helper calls and all) runs after it and stores every output again.

    So a vertex whose loads all lie in their pointers' entries gets the words the helpers read, and any other vertex gets the original code's result. main must be
    safe to run twice: it stores to outputs and local variables only, reads no output it has not stored, reads no Private variable but the wide helper's words after a wide load, and
    calls nothing but the raw load helpers (the wide helper, and cache_raw_loads' functions: runs). It may branch, but the loads and the output stores lie in
    blocks every run passes, so what the copy found for one load holds at the later ones. Any other module is left as it is.

    Why: the driver pays the lookups per draw, not per vertex (the kept entry misses on the first words of every invocation, and the table reads behind it are
    serial): Ocarina of Time's 40 such shaders cost 54 to 180 us a draw on Turnip whatever the vertex count, 21.8 ms of a 49 ms frame at the market; with this,
    23 to 33 % less where a run function was there and 71 to 79 % less for the wide loads (docs/reference/shaders.md, Raw global memory loads cost a time per draw).
    tables: the pool table variables; runs: cache_raw_loads' made. → the number of loads read directly (0: the module is unchanged)"""
    if not tables: return 0
    ent = m.entry_function()
    a, b = m.function_range(ent)
    if m.ins[a + 1][0] & 0xffff != OP_LABEL or m.ins[b - 1][0] & 0xffff != OP_RETURN: return 0
    body = m.ins[a + 2:b - 1]
    if any(x[0] & 0xffff in _DIRECT_BREAKERS or x[0] & 0xffff == OP_VARIABLE and len(x) > 4 for x in body): return 0   # (a local's initializer runs once)
    blks, preds = [m.ins[a + 1][1]], collections.defaultdict(list)
    for x in body:
        if x[0] & 0xffff == OP_LABEL: blks.append(x[1])
        elif x[0] & 0xffff in (OP_BRANCH, OP_BRANCH_CONDITIONAL):
            for t in x[1:2] if x[0] & 0xffff == OP_BRANCH else x[2:4]: preds[t].append(blks[-1])
    dominates = _dominance(blks, preds)
    always = {k for k in blks if dominates(k, blks[-1])}   # the blocks every run passes: the last one holds main's only return
    u32 = m.find_type(OP_TYPE_INT, 32, 0)
    kind = dict(runs)   # callee → (words of a run, or 0 for the wide load; the helper's facts)
    for f in [x[2] for x in m.ins if x[0] & 0xffff == OP_FUNCTION]:
        h = f != ent and f not in runs and _raw_load_helper(m, f, tables, wide=True)
        if h: kind[f] = (0, h)
    defs = {x[2]: x for x in body if len(x) > 2 and (x[0] & 0xffff) not in NO_RESULT_OPS}
    def strip(v):
        while v in defs and defs[v][0] & 0xffff in (OP_BITCAST, OP_COPY_OBJECT): v = defs[v][3]
        return v
    def path(p):   # (variable, indices) of a pointer through access chains: an index is its constant's value, or (id,) when it is no constant
        idx = ()
        while p in defs and defs[p][0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COPY_OBJECT):
            if defs[p][0] & 0xffff != OP_COPY_OBJECT: idx = tuple(m.consts[i][1][0] if i in m.consts else (i,) for i in defs[p][4:]) + idx
            p = defs[p][3]
        return p, idx
    def parts(v, idx):   # how many parts the value at a variable's path has (0: a scalar)
        t = m.pointee(m.vars[v][0])[1]
        for i in idx: t = m.types[t][2 + i] if m.op(t) == OP_TYPE_STRUCT else m.types[t][2]
        x = m.types[t]; o = x[0] & 0xffff
        return len(x) - 2 if o == OP_TYPE_STRUCT else x[3] if o in (OP_TYPE_VECTOR, OP_TYPE_MATRIX) else m.consts.get(x[3], (0, [0]))[1][0] if o == OP_TYPE_ARRAY else 0
    # main may run twice, and every call is a raw load
    sites, stored, wide_seen, wload, passed = [], [], set(), {}, True
    for x in body:
        op = x[0] & 0xffff
        if op == OP_LABEL: passed = x[1] in always
        elif op == OP_FUNCTION_CALL:
            if x[3] not in kind or len(x) != 6 or not passed: return 0
            if not kind[x[3]][0]: wide_seen.add(kind[x[3]][1]['words'])
            sites.append(x)
        elif op == OP_STORE:
            v, idx = path(x[1])
            sc = m.vars.get(v, (0, None))[1]
            if sc == SC_FUNCTION: continue
            if sc != SC_OUTPUT or not passed: return 0
            stored.append((v, idx))
        elif op == OP_LOAD:
            v, idx = path(x[3])
            sc = m.vars.get(v, (0, None))[1]
            if sc in (SC_OUTPUT, SC_PRIVATE) and not passed: return 0
            if sc == SC_OUTPUT and not _output_written(v, idx, stored, parts): return 0   # an output read before this run of main wrote it
            if sc == SC_PRIVATE:   # only a word the wide load before it left
                k = idx[0] if len(idx) == 1 and isinstance(idx[0], int) else 3
                if v not in wide_seen or k > 2 or x[1] != u32: return 0
                wload[x[2]] = (v, k)
    if not sites or len({kind[x[3]][1]['table'] for x in sites}) != 1: return 0
    # each address one pointer plus an offset
    def ptr_word(v):   # a word a storage buffer other than the pool table holds: half of a pointer the game put there
        x = defs.get(v)
        if x is None or x[0] & 0xffff != OP_LOAD or (m.int_type(x[1]) or (0,))[0] != 32: return False
        var = path(x[3])[0]; t = m.vars.get(var)
        if t is None or var in tables: return False
        return t[1] == SC_STORAGE_BUFFER or t[1] == SC_UNIFORM and DEC_BUFFER_BLOCK in m.decos.get(m.strip_arrays(m.pointee(t[0])[1])[0], {})
    base = {}
    for x in sites:
        lo, hi = _pointer_words(x[4], defs, strip, ptr_word), _pointer_words(x[5], defs, strip, ptr_word)
        if len(lo) != 1 or len(hi) != 1: return 0
        base[x[2]] = (lo[0], hi[0])
    # Records: wide loads at pointer + (X + c) * S for one X and scale S and different constants c. Their addresses are A0 + (c - cmin) * S when X + cmax does not
    # wrap, so one check of the first and the last byte serves all. A load is taken only when its address words are exactly that sum as the translator writes
    # it (the 64-bit product, the carry into the high word)
    def cint(v):
        t = m.consts.get(v)
        return t[1][0] if t and (m.int_type(t[0]) or (0,))[0] == 32 else None
    def indexed(x, bk):   # → (X, S, c, the product's type)
        lo, hi = defs.get(strip(x[4])), defs.get(strip(x[5]))
        if lo is None or lo[0] & 0xffff != OP_IADD or hi is None or hi[0] & 0xffff != OP_IADD: return None
        t = [v for v in lo[3:5] if strip(v) != bk[0]]
        mul = defs.get(strip(t[0])) if len(t) == 1 else None
        if mul is None or mul[0] & 0xffff != OP_IMUL: return None
        sc, v = cint(mul[4]), strip(mul[3])
        if sc is None or not 0 < sc <= GMEM_DIRECT_SPAN: return None
        ad = defs.get(v); X, c = v, 0
        if ad is not None and ad[0] & 0xffff == OP_IADD and cint(ad[4]) is not None: X, c = strip(ad[3]), cint(ad[4])
        if c > GMEM_DIRECT_SPAN: return None
        parts = [defs.get(strip(i)) for i in hi[3:5]]
        sums = [p for p in parts if p is not None and p[0] & 0xffff == OP_IADD]; sels = [p for p in parts if p is not None and p[0] & 0xffff == OP_SELECT]
        if len(sums) != 1 or len(sels) != 1: return None
        hs = [i for i in sums[0][3:5] if strip(i) != bk[1]]
        ex = defs.get(strip(hs[0])) if len(hs) == 1 else None
        if ex is None or ex[0] & 0xffff != OP_COMPOSITE_EXTRACT or ex[4:] != [1]: return None
        mx = defs.get(ex[3])
        if mx is None or mx[0] & 0xffff != OP_UMUL_EXTENDED or strip(mx[3]) != v or cint(mx[4]) != sc or m.types[mx[1]][2:] != [u32, u32]: return None
        lt = defs.get(sels[0][3])
        if cint(sels[0][4]) != 1 or cint(sels[0][5]) != 0 or lt is None or lt[0] & 0xffff != OP_ULESS_THAN or strip(lt[3]) != lo[2] or strip(lt[4]) != mul[2]: return None
        return X, sc, c, mx[1]
    records, member = {}, {}
    for x in sites:
        r = not kind[x[3]][0] and indexed(x, base[x[2]])
        if r: records.setdefault((base[x[2]], x[3], r[0], r[1], r[3]), []).append((x[2], r[2]))
    for rk, mem in records.items():
        cs = [c for _, c in mem]
        if len(mem) > 1 and len(set(cs)) == len(cs) and (max(cs) - min(cs)) * rk[3] + 16 <= GMEM_DIRECT_SPAN:
            for r, c in mem: member[r] = (rk, c, min(cs), max(cs))
    # ---- the module fits: the copy of main with direct loads, then the original under `if (!ok)`
    M32 = 0xffffffff
    h0 = kind[sites[0][3]][1]; table, tptr, ity = h0['table'], h0['tptr'], h0['ity']
    bty, v2, u64 = m.add_type(OP_TYPE_BOOL), m.add_type(OP_TYPE_VECTOR, u32, 2), m.add_type(OP_TYPE_INT, 64, 0)
    U = lambda v: m.add_const(u32, v)
    I = lambda v: m.add_const(ity, v)
    new = []
    def e(op, ty, *o):
        r = m.new_id(); new.append([(3 + len(o)) << 16 | op, ty, r, *o]); return r
    def cast(v, frm, to): return v if frm == to else e(OP_BITCAST, to, v)
    AND = lambda p, q: e(OP_LOGICAL_AND, bty, p, q)
    OR = lambda p, q: e(OP_LOGICAL_OR, bty, p, q)
    sel = lambda c, p, q: e(OP_SELECT, u32, c, p, q)
    def tab(en, w):   # word w of table entry en
        p = e(OP_ACCESS_CHAIN, tptr, table, I(0), e(OP_IADD, ity, e(OP_IMUL, ity, en, I(8)), I(w)))
        return cast(e(OP_LOAD, m.pointee(tptr)[1], p), m.pointee(tptr)[1], u32)
    def le64(alo, ahi, blo, bhi): return OR(e(OP_ULESS_THAN, bty, ahi, bhi), AND(e(OP_IEQUAL_, bty, ahi, bhi), e(OP_ULESS_THAN_EQUAL, bty, alo, blo)))
    def lt64(alo, ahi, blo, bhi): return OR(e(OP_ULESS_THAN, bty, ahi, bhi), AND(e(OP_IEQUAL_, bty, ahi, bhi), e(OP_ULESS_THAN, bty, alo, blo)))
    def add64(lo, hi, dlo, dhi):
        l = e(OP_IADD, u32, lo, dlo)
        return l, e(OP_IADD, u32, e(OP_IADD, u32, hi, dhi), sel(e(OP_ULESS_THAN, bty, l, lo), U(1), U(0)))
    def access(h, lo, hi):   # the helper's read at a physical address
        p = e(OP_CONVERT_U_TO_PTR, h['pptr'], e(OP_BITCAST, u64, e(OP_COMPOSITE_CONSTRUCT, v2, lo, hi)))
        if h['member']: p = e(OP_ACCESS_CHAIN, h['member'][0], p, h['member'][1])
        return e(OP_LOAD, h['word'], p, *h['mem'])
    def row(en):
        # An entry's start, end and delta, its end cut back to the next entry's start: below that no later entry starts at or below an address, so the helper's
        # search lands on this entry for every address the checks let through, whatever else the table holds
        r = [tab(en, k) for k in range(6)]
        last = e(OP_IEQUAL_, bty, en, U(8191)); nx = sel(last, en, e(OP_IADD, u32, en, U(1)))
        nlo, nhi = sel(last, U(M32), tab(nx, 0)), sel(last, U(M32), tab(nx, 1))
        cut = lt64(nlo, nhi, r[2], r[3])
        r[2], r[3] = sel(cut, nlo, r[2]), sel(cut, nhi, r[3])
        return r
    remap, rows, index, cur = {}, {}, {}, [m.ins[a + 1][1]]   # cur: the label of the block the copy is in
    def find_entry(bk):
        blo, bhi = remap[bk[0]], remap[bk[1]]
        en, found = U(0), None
        for other in reversed(list(index)):   # an entry found for an earlier pointer that holds this one
            r = rows[other]; holds = AND(le64(r[0], r[1], blo, bhi), lt64(blo, bhi, r[2], r[3]))
            en = sel(holds, index[other], en); found = holds if found is None else OR(found, holds)
        chunk = e(OP_BITWISE_OR, u32, e(OP_SHL_LOGICAL, u32, bhi, U(11)), e(OP_SHR_LOGICAL, u32, blo, U(21)))   # the hint: word 6 of entry (chunk & 8191)
        hw = tab(e(OP_BITWISE_AND, u32, chunk, U(8191)), 6); eh = e(OP_BITWISE_AND, u32, hw, U(8191))
        good = AND(AND(e(OP_INOT_EQUAL, bty, eh, U(0)), e(OP_IEQUAL_, bty, e(OP_SHR_LOGICAL, u32, hw, U(13)), chunk)), e(OP_ULESS_THAN, bty, bhi, U(256)))
        hint = sel(good, eh, U(0))
        en, have = (hint, good) if found is None else (sel(found, en, hint), OR(found, good))
        blk, merge = m.new_id(), m.new_id()   # else, in a block that only then runs:
        new.extend([[3 << 16 | OP_SELECTION_MERGE, merge, 0], [4 << 16 | OP_BRANCH_CONDITIONAL, have, merge, blk], [2 << 16 | OP_LABEL, blk]])
        # the hint of the next or the previous chunk when its entry holds the pointer: a pool that starts or ends inside the pointer's chunk holds that chunk only in
        # part, so it has no hint there, but it holds its neighbour whole (Ocarina of Time's probe pointers lie in the first 2 MiB of a 38 MiB pool). The entry's
        # bounds are checked here, since such a hint names a pool that may not hold the pointer
        nen, ngood = U(0), None
        for nc in (e(OP_ISUB, u32, chunk, U(1)), e(OP_IADD, u32, chunk, U(1))):   # the next chunk's wins: tried last
            nw = tab(e(OP_BITWISE_AND, u32, nc, U(8191)), 6); ne = e(OP_BITWISE_AND, u32, nw, U(8191))
            g = AND(AND(e(OP_INOT_EQUAL, bty, ne, U(0)), e(OP_IEQUAL_, bty, e(OP_SHR_LOGICAL, u32, nw, U(13)), nc)), e(OP_ULESS_THAN, bty, bhi, U(256)))
            g = AND(g, AND(le64(tab(ne, 0), tab(ne, 1), blo, bhi), lt64(blo, bhi, tab(ne, 2), tab(ne, 3))))
            nen = sel(g, ne, nen); ngood = g if ngood is None else OR(ngood, g)
        blk2, merge2 = m.new_id(), m.new_id()   # else the search, in a block that only then runs
        new.extend([[3 << 16 | OP_SELECTION_MERGE, merge2, 0], [4 << 16 | OP_BRANCH_CONDITIONAL, ngood, merge2, blk2], [2 << 16 | OP_LABEL, blk2]])
        es = U(0)
        for s in range(GMEM_STEPS - 1, -1, -1):
            mid = e(OP_IADD, u32, es, U(1 << s)); es = sel(le64(tab(mid, 0), tab(mid, 1), blo, bhi), mid, es)
        new.extend([[2 << 16 | OP_BRANCH, merge2], [2 << 16 | OP_LABEL, merge2]])
        j = m.new_id(); new.append([7 << 16 | OP_PHI, u32, j, nen, blk, es, blk2])
        new.extend([[2 << 16 | OP_BRANCH, merge], [2 << 16 | OP_LABEL, merge]])
        i = m.new_id(); new.append([7 << 16 | OP_PHI, u32, i, en, cur[0], j, merge2]); cur[0] = merge
        index[bk] = i; rows[bk] = row(i)
    ok, sink, words, rbase = None, None, {}, {}
    remap.update((k, m.new_id()) for k in blks[1:])
    for x in body:
        op = x[0] & 0xffff
        if op == OP_VARIABLE: continue   # both runs use the one variable
        if op in (OP_SELECTION_MERGE, OP_LABEL, OP_BRANCH, OP_BRANCH_CONDITIONAL):   # (a merge's control and a branch's weights are literals)
            k = 2 if op == OP_SELECTION_MERGE else 4
            new.append([x[0], *[remap.get(v, v) for v in x[1:k]], *x[k:]])
            if op == OP_LABEL: cur[0] = new[-1][1]
            continue
        if op == OP_LOAD and x[2] in wload:
            remap[x[2]] = words[wload[x[2]][0]][wload[x[2]][1]]; continue
        if op != OP_FUNCTION_CALL:
            y = list(x); _clone_remap(y, remap)
            if op not in NO_RESULT_OPS: remap[x[2]] = y[2] = m.new_id()
            new.append(y); continue
        (n, h), bk = kind[x[3]], base[x[2]]
        if sink is None: sink = (tab(U(0), 6), tab(U(0), 7))
        if bk not in rows: find_entry(bk)
        slo, shi, elo, ehi, dlo, dhi = rows[bk]
        if x[2] in member:
            rk, c, cmin, cmax = member[x[2]]; X, sc, pair = rk[2:]
            inside = None
            if rk not in rbase:   # the record's check, at its first load
                span = (cmax - cmin) * sc; xc = remap.get(X, X)
                v0 = e(OP_IADD, u32, xc, U(cmin))
                a0 = add64(e(OP_IMUL, u32, v0, U(sc)), e(OP_COMPOSITE_EXTRACT, u32, e(OP_UMUL_EXTENDED, pair, v0, U(sc)), 1), remap[bk[0]], remap[bk[1]])
                al = add64(*a0, U(span + 15), U(0))   # the last byte the record's loads read
                inside = AND(AND(e(OP_ULESS_THAN_EQUAL, bty, xc, U(M32 - cmax)), le64(*a0, *al)), AND(le64(slo, shi, *a0), lt64(*al, elo, ehi)))
                dev = add64(*a0, dlo, dhi)
                inside = AND(inside, e(OP_ULESS_THAN_EQUAL, bty, dev[0], U(M32 - span - 15)))   # the loads' device addresses then differ in the low word only
                rbase[rk] = (sel(inside, dev[0], sink[0]), sel(inside, dev[1], sink[1]))
            plo, phi = rbase[rk]
            if c != cmin: plo = e(OP_IADD, u32, plo, U((c - cmin) * sc))
        else:
            # the last byte read (16 of a wide load, 4 n of a run) lies in the entry too, and the load does not wrap: stricter than the wide helper, which tests
            # the first byte only, so the direct path never reads past a pool's end; an address the helper takes and this refuses runs the original code
            lo, hi = remap.get(x[4], x[4]), remap.get(x[5], x[5])
            last = add64(lo, hi, U(4 * n - 1 if n else 15), U(0))
            inside = AND(AND(le64(slo, shi, lo, hi), lt64(*last, elo, ehi)), le64(lo, hi, *last))
            dev = add64(lo, hi, dlo, dhi)
            plo, phi = sel(inside, dev[0], sink[0]), sel(inside, dev[1], sink[1])
        if inside is not None: ok = inside if ok is None else AND(ok, inside)
        if n:
            w = [cast(access(h, *((plo, phi) if k == 0 else add64(plo, phi, U(4 * k), U(0)))), h['word'], u32) for k in range(n)]
            remap[x[2]] = e(OP_COMPOSITE_CONSTRUCT, x[1], *w, *[U(0)] * (4 - n))
        else:
            v = access(h, plo, phi)
            w = [e(OP_COMPOSITE_EXTRACT, u32, v, k) for k in range(4)]
            remap[x[2]] = cast(w[0], u32, x[1]); words[h['words']] = w[1:]
    slow, end = m.new_id(), m.new_id()
    new.extend([[3 << 16 | OP_SELECTION_MERGE, end, 0], [4 << 16 | OP_BRANCH_CONDITIONAL, ok, end, slow], [2 << 16 | OP_LABEL, slow]])
    a, b = m.function_range(ent)   # (the declarations added moved it)
    local = [x for x in body if x[0] & 0xffff == OP_VARIABLE]   # first in the function's first block
    m.ins[a + 2:b - 1] = local + new + [x for x in body if x[0] & 0xffff != OP_VARIABLE] + [[2 << 16 | OP_BRANCH, end], [2 << 16 | OP_LABEL, end]]
    deco = [[x[0], remap[x[1]], *x[2:]] for x in m.ins[:a] if x[0] & 0xffff == OP_DECORATE and x[1] in remap]   # the copy's values decorated as the original's
    if deco:
        at = max(k for k, x in enumerate(m.ins[:a]) if x[0] & 0xffff in (OP_DECORATE, OP_MEMBER_DECORATE)) + 1
        m.ins[at:at] = deco
    m.index()
    return len(sites)
