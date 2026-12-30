"""Simplify global memory helpers and the pool table search."""
from spv_module import (LOOP_DONT_UNROLL, NO_RESULT_OPS, OP_ACCESS_CHAIN, OP_ATOMIC_COMPARE_EXCHANGE, OP_ATOMIC_OR, OP_BITCAST,
                        OP_BRANCH, OP_BRANCH_CONDITIONAL, OP_COMPOSITE_CONSTRUCT, OP_CONVERT_U_TO_PTR, OP_DECORATE, OP_FUNCTION_CALL,
                        OP_FUNCTION_PARAMETER, OP_IADD, OP_INOT_EQUAL, OP_LABEL, OP_LOAD, OP_LOOP_MERGE, OP_NAME, OP_PHI, OP_RETURN,
                        OP_RETURN_VALUE, OP_SELECT, OP_SELECTION_MERGE, OP_SHR_LOGICAL, OP_STORE, OP_TYPE_BOOL, OP_TYPE_FUNCTION_,
                        OP_TYPE_POINTER, OP_VARIABLE, SC_FUNCTION, SC_STORAGE_BUFFER, SC_UNIFORM, _remap_operands)


GMEM_MAP_SINK_WORDS = (6, 7)   # dmsh_abi.h DMSH_GMEM_MAP_*: entry 0's last two words, the device address of a scratch word the host keeps for accesses out of every pool


def gmem_sink(m, body, cond):
    """A GlobalToStorage raw helper (TryGenerateRawStorageOp) about to lose its inPool branch: its physical address taken from the table's sink (entry 0, words 6 and 7)
    when the address is in no pool (cond false), and its write log made to write nothing then: the old log's compare-exchanges (a hash set of pages) get the comparator ~0,
    which no page is, and the bitmap log's OR (one bit a table entry, a319e773) ORs 0. Only the log's atomics, on storage buffer words: an atomic through the physical
    pointer (a small integer's store loop) is the access itself and goes to the sink. True when done; False leaves the helper as it is (the branch is then kept)"""
    cu = [x for x in body if x[0] & 0xffff == OP_CONVERT_U_TO_PTR]
    ac = next((x for x in body if x[0] & 0xffff == OP_ACCESS_CHAIN and len(x) == 6), None)   # the search's first table word: table, uint pointer type, constant 0
    if len(cu) != 1 or ac is None or ac[4] not in m.consts: return False
    defs = {x[2]: x for x in body if len(x) > 2 and (x[0] & 0xffff) not in NO_RESULT_OPS}
    bc = defs.get(cu[0][3])
    cc = defs.get(bc[3]) if bc is not None and bc[0] & 0xffff == OP_BITCAST else None
    if cc is None or cc[0] & 0xffff != OP_COMPOSITE_CONSTRUCT or len(cc) != 5: return False
    u32 = m.types.get(cc[1], [0, 0, 0])[2]
    if m.pointee(ac[1]) != (SC_UNIFORM, u32) and m.pointee(ac[1]) != (SC_STORAGE_BUFFER, u32): return False
    ity = m.consts[ac[4]][0]
    ins = []
    for k, w in zip((3, 4), GMEM_MAP_SINK_WORDS):
        p_, v_, s_ = m.new_id(), m.new_id(), m.new_id()
        ins += [[6 << 16 | OP_ACCESS_CHAIN, ac[1], p_, ac[3], ac[4], m.add_const(ity, w)], [4 << 16 | OP_LOAD, u32, v_, p_], [6 << 16 | OP_SELECT, u32, s_, cond, cc[k], v_]]
        cc[k] = s_
    at = body.index(cc); body[at:at] = ins
    never, nothing = m.add_const(u32, 0xffffffff), m.add_const(u32, 0)
    def log_word(x):   # an atomic on a storage buffer word (the log), not on the physical pointer
        ch = defs.get(x[3])
        return ch is not None and ch[0] & 0xffff == OP_ACCESS_CHAIN and m.pointee(ch[1])[0] == SC_STORAGE_BUFFER
    for x in list(body):
        if x[0] & 0xffff == OP_ATOMIC_COMPARE_EXCHANGE and log_word(x):
            s_ = m.new_id(); body.insert(body.index(x), [6 << 16 | OP_SELECT, u32, s_, cond, x[8], never]); x[8] = s_
        elif x[0] & 0xffff == OP_ATOMIC_OR and log_word(x):
            s_ = m.new_id(); body.insert(body.index(x), [6 << 16 | OP_SELECT, u32, s_, cond, x[6], nothing]); x[6] = s_
    return True


def simplify_helpers(m):
    """Read-only Function pointer parameters of non-entry functions passed by value; in the translator's GlobalToStorage raw helpers (the functions that make a
    physical pointer: GMEM_MAP search, GMEM_LOG probes, the access) the 8-probe log CAS chain collapsed to one probe and the inPool branch removed, the access going to
    the table's sink word when the address is in no pool (gmem_sink), so inlining hundreds of helper calls does not multiply basic blocks, SSA defs, and Function
    variables in the driver (Turnip nir_opt_algebraic). The binary search keeps all its steps (13, GlobalToStorage.GmemMapLog2): the table holds up to
    DMSH_GMEM_MAP_ENTRIES pools, and a shorter search finds only the first 2^steps (cut to 6, it found the first 64: Donkey Kong Bananza's terrain records sat past them,
    docs/reference/shaders.md, Global memory at an address loaded from memory; the cut came back once with a merge, A search cut that came back). The helpers' own fast
    paths (the entry chosen last, the 2 MiB chunk's hint) are what make most lookups short now. The inPool branch goes only when it is the branch around the access
    (the physical pointer inside its true block): the helpers since a319e773 open with the last-entry and hint branches, whose blocks hold no access, so they keep
    every branch. → whether anything changed"""
    ent = m.entry_function()
    ro_fns, changed = {}, False
    for f in [m.ins[a][2] for a, _ in m.functions() if m.ins[a][2] != ent]:
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        raw = any(x[0] & 0xffff == OP_CONVERT_U_TO_PTR for x in body)
        cas = [i for i, x in enumerate(body) if (x[0] & 0xffff) == OP_ATOMIC_COMPARE_EXCHANGE]
        if raw and len(cas) == 8:
            k0 = cas[0]
            ksel = next((i for i in range(k0 + 1, min(k0 + 12, len(body))) if (body[i][0] & 0xffff) == OP_SELECTION_MERGE), None)
            if ksel is not None:
                mlbl = body[ksel][1]
                km = next((i for i in range(ksel + 2, len(body)) if (body[i][0] & 0xffff) == OP_LABEL and body[i][1] == mlbl), None)
                if km is not None:
                    gone = {y[2] for y in body[k0 + 1:km + 1] if len(y) > 2 and (y[0] & 0xffff) not in NO_RESULT_OPS} | {y[1] for y in body[k0 + 1:km + 1] if y[0] & 0xffff == OP_LABEL}
                    del body[k0 + 1:km + 1]; changed = True
                    m.ins[a:e + 1] = body
                    m.ins = [y for y in m.ins if not (y[0] & 0xffff in (OP_NAME, OP_DECORATE) and y[1] in gone)]
                    a, e = m.function_range(f); body = m.ins[a:e + 1]
        ksel = next((i for i, x in enumerate(body) if (x[0] & 0xffff) == OP_SELECTION_MERGE), None) if raw else None
        if ksel is not None and ksel + 2 < len(body) and (body[ksel + 1][0] & 0xffff) == OP_BRANCH_CONDITIONAL:
            merge_lbl = body[ksel][1]
            kbr = ksel + 1
            cond = body[kbr][1]
            true_lbl = body[kbr][2]
            km_lbl = next((i for i in range(ksel + 2, len(body)) if (body[i][0] & 0xffff) == OP_LABEL and body[i][1] == merge_lbl), None)
            around = km_lbl is not None and any(body[i][0] & 0xffff == OP_CONVERT_U_TO_PTR for i in range(kbr, km_lbl))   # the branch guards the access
            if around and km_lbl + 1 < len(body) and (body[km_lbl + 1][0] & 0xffff) in (OP_RETURN, OP_RETURN_VALUE) and gmem_sink(m, body, cond):
                changed = True
                km_lbl = next(i for i in range(ksel + 2, len(body)) if (body[i][0] & 0xffff) == OP_LABEL and body[i][1] == merge_lbl)
                a, e = m.function_range(f)   # (constants were declared before the functions)
                ret_true = body[km_lbl - 1]
                ret_false = body[km_lbl + 1]
                op_rt = ret_true[0] & 0xffff
                op_rf = ret_false[0] & 0xffff
                if op_rt == OP_RETURN_VALUE and op_rf == OP_RETURN_VALUE:
                    t_ins = next((x for x in body if len(x) > 2 and x[2] == ret_true[1]), None)
                    if t_ins is not None:
                        ret_ty = t_ins[1]
                        res_id = m.new_id()
                        sel_ins = [6 << 16 | OP_SELECT, ret_ty, res_id, cond, ret_true[1], ret_false[1]]
                        ret_true[1] = res_id
                        del body[km_lbl:km_lbl + 2]
                        del body[ksel:ksel + 3]
                        ret_idx = body.index(ret_true)
                        body.insert(ret_idx, sel_ins)
                        m.ins[a:e + 1] = body
                        gone_lbls = {merge_lbl, true_lbl}
                        m.ins = [y for y in m.ins if not ((y[0] & 0xffff) in (OP_NAME, OP_DECORATE) and y[1] in gone_lbls)]
                        a, e = m.function_range(f); body = m.ins[a:e + 1]
                elif op_rt == OP_RETURN and op_rf == OP_RETURN:
                    del body[km_lbl:km_lbl + 2]
                    del body[ksel:ksel + 3]
                    m.ins[a:e + 1] = body
                    gone_lbls = {merge_lbl, true_lbl}
                    m.ins = [y for y in m.ins if not ((y[0] & 0xffff) in (OP_NAME, OP_DECORATE) and y[1] in gone_lbls)]
                    a, e = m.function_range(f); body = m.ins[a:e + 1]
        params = []
        k = 1
        while k < len(body) and (body[k][0] & 0xffff) == OP_FUNCTION_PARAMETER:
            params.append((k, body[k][1], body[k][2])); k += 1
        if not params: continue
        p_ids = {pid for _, _, pid in params}
        bad = set()
        for x in body[k:]:
            op = x[0] & 0xffff
            if op == OP_LOAD and len(x) == 4 and x[3] in p_ids: continue
            for w in x[1:]:
                if w in p_ids: bad.add(w)
        ro, new_ptys = {}, []
        for idx, (_, pty, pid) in enumerate(params):
            if pid not in bad and m.op(pty) == OP_TYPE_POINTER and m.types[pty][2] == SC_FUNCTION:
                vty = m.types[pty][3]
                ro[idx] = (pid, vty); body[idx + 1][1] = vty; new_ptys.append(vty)
            else: new_ptys.append(pty)
        if not ro: continue
        ro_pid = {pid: vty for pid, vty in ro.values()}
        remap, out = {}, []
        for x in body:
            op = x[0] & 0xffff
            if op == OP_LOAD and len(x) == 4 and x[3] in ro_pid:
                remap[x[2]] = x[3]; continue
            if remap: _remap_operands(x, remap)
            out.append(x)
        body = out
        body[0][4] = m.add_type(OP_TYPE_FUNCTION_, body[0][1], *new_ptys)
        a, e = m.function_range(f)
        m.ins[a:e + 1] = body
        ro_fns[f] = ro
    if ro_fns:
        out = []
        for x in m.ins:
            if (x[0] & 0xffff) == OP_FUNCTION_CALL and x[3] in ro_fns:
                x = list(x)
                for idx, (_, vty) in ro_fns[x[3]].items():
                    r = m.new_id()
                    out.append([4 << 16 | OP_LOAD, vty, r, x[4 + idx]])
                    x[4 + idx] = r
            out.append(x)
        m.ins = out
    if ro_fns or changed: m.index()
    return bool(ro_fns) or changed


def loop_pool_search(m):
    """The pool table search in each GlobalToStorage raw helper (after promote_locals: a chain of n OpSelects, step k taking entry idx + 2^(n-k) when its start is at or
    below the address, each select's false operand the select before it) made one loop of n iterations with LoopControl DontUnroll: the step's own instructions once, the
    index and the step in two Function variables. The search stays whole (every entry of the table reachable) and its code is one step, not n: the driver inlines the
    helper at every call site (Ocarina of Time's mesh shader 73dc0b90c4082e43: 637 calls), and 13 unrolled steps there ran Qualcomm's compiler out of memory
    (std::bad_alloc: docs/reference/shaders.md, The pool table search cut back to 6 steps by a merge). → the number of searches made loops"""
    ent = m.entry_function()
    i32b = m.find_type(OP_TYPE_BOOL)
    done = 0
    for f in [m.ins[a][2] for a, _ in m.functions() if m.ins[a][2] != ent]:
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        if not any(x[0] & 0xffff == OP_CONVERT_U_TO_PTR for x in body): continue
        at = {x[2]: k for k, x in enumerate(body) if len(x) > 2 and (x[0] & 0xffff) not in NO_RESULT_OPS and x[0] & 0xffff != OP_LABEL}
        def const_of(i): return m.consts[i][1][0] if i in m.consts and len(m.consts[i][1]) == 1 else None
        def step_of(s, prev):   # (index of its IAdd, step) when s = Select(c, prev + step, prev)
            if s[0] & 0xffff != OP_SELECT or len(s) != 6 or s[5] != prev or s[4] not in at: return None
            t = body[at[s[4]]]
            if t[0] & 0xffff != OP_IADD or t[3] != prev or const_of(t[4]) is None: return None
            return at[s[4]], const_of(t[4])
        chain = None
        for k, s in enumerate(body):
            if s[0] & 0xffff != OP_SELECT or len(s) != 6 or const_of(s[5]) != 0: continue
            st = step_of(s, s[5])
            if st is None: continue
            ch = [(st[0], k, st[1])]
            while True:
                nxt = next((j for j in range(ch[-1][1] + 1, len(body)) if body[j][0] & 0xffff == OP_SELECT and body[j][5] == body[ch[-1][1]][2]), None)
                st = step_of(body[nxt], body[ch[-1][1]][2]) if nxt is not None else None
                if st is None: break
                ch.append((st[0], nxt, st[1]))
            if len(ch) >= 2: chain = ch; break
        if chain is None: continue
        n = len(chain); ity = body[chain[0][1]][1]
        if [c[2] for c in chain] != [chain[0][2] >> k for k in range(n)] or chain[-1][2] != 1: continue
        if any(chain[k + 1][0] != chain[k][1] + 1 for k in range(n - 1)): continue   # the steps follow each other
        lo_k, hi_k = chain[0][0], chain[-1][1]
        if any(body[j][0] & 0xffff in (OP_LABEL, OP_STORE, OP_FUNCTION_CALL) or (body[j][0] & 0xffff) in NO_RESULT_OPS for j in range(lo_k, hi_k + 1)): continue
        defs = {body[j][2] for j in range(lo_k, hi_k + 1)}
        last = body[hi_k][2]
        if any(w in defs - {last} for x in body[:lo_k] + body[hi_k + 1:] for w in x[1:]): continue   # nothing after the search reads a step's values
        s1 = body[chain[0][1]][2]
        tpl = [list(x) for x in body[chain[1][0]:chain[1][1] + 1]]
        tdefs = {x[2] for x in tpl}
        if any(w in defs and w not in tdefs and w != s1 for x in tpl for w in x[3:]): continue   # step 2 reads only its own values and step 1's index
        # declarations first (they move the function)
        pty = m.add_type(OP_TYPE_POINTER, SC_FUNCTION, ity)
        bty = i32b if i32b is not None else m.add_type(OP_TYPE_BOOL)
        c0, c1, cstart = m.add_const(ity, 0), m.add_const(ity, 1), m.add_const(ity, chain[0][2])
        vlo, vst, lbl_h, lbl_b, lbl_c, lbl_m = (m.new_id() for _ in range(6))
        lo, st, snew, stn, more = (m.new_id() for _ in range(5))
        for x in tpl:
            for i in range(3, len(x)):
                if x[i] == s1: x[i] = lo
        tpl[0][4] = st   # step 2's IAdd: idx + step
        tpl[-1][2] = snew
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        loop = [[3 << 16 | OP_STORE, vlo, c0], [3 << 16 | OP_STORE, vst, cstart], [2 << 16 | OP_BRANCH, lbl_h],
                [2 << 16 | OP_LABEL, lbl_h], [4 << 16 | OP_LOOP_MERGE, lbl_m, lbl_c, LOOP_DONT_UNROLL], [2 << 16 | OP_BRANCH, lbl_b],
                [2 << 16 | OP_LABEL, lbl_b], [4 << 16 | OP_LOAD, ity, lo, vlo], [4 << 16 | OP_LOAD, ity, st, vst], *tpl,
                [3 << 16 | OP_STORE, vlo, snew], [5 << 16 | OP_SHR_LOGICAL, ity, stn, st, c1], [3 << 16 | OP_STORE, vst, stn],
                [5 << 16 | OP_INOT_EQUAL, bty, more, stn, c0], [2 << 16 | OP_BRANCH, lbl_c],
                [2 << 16 | OP_LABEL, lbl_c], [4 << 16 | OP_BRANCH_CONDITIONAL, more, lbl_h, lbl_m],
                [2 << 16 | OP_LABEL, lbl_m], [4 << 16 | OP_LOAD, ity, last, vlo]]
        pre = next(body[j][1] for j in range(lo_k, -1, -1) if body[j][0] & 0xffff == OP_LABEL)
        for x in body:   # the block's end moves to the loop's merge block
            if x[0] & 0xffff == OP_PHI: x[4::2] = [lbl_m if p == pre else p for p in x[4::2]]
        body[lo_k:hi_k + 1] = loop
        k0 = next(k for k, x in enumerate(body) if x[0] & 0xffff == OP_LABEL)
        body[k0 + 1:k0 + 1] = [[4 << 16 | OP_VARIABLE, pty, vlo, SC_FUNCTION], [4 << 16 | OP_VARIABLE, pty, vst, SC_FUNCTION]]
        m.ins[a:e + 1] = body
        gone = defs - tdefs - {last}
        m.ins = [y for y in m.ins if not ((y[0] & 0xffff) in (OP_NAME, OP_DECORATE) and y[1] in gone)]
        done += 1
    if done: m.index()
    return done
