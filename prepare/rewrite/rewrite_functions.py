"""Prove x18 dispatches and check all entries to exclusive windows before emitting any branch."""
import bisect
import re
import struct

import nso_code
from rewrite_exclusive import find_windows, retry_block
from rewrite_x18 import num, select_scratch, select_x18, writes_reg


def tail_call_at_end(insl, j):
    """The br x18 is an indirect tail call, not a jump table: the last write of x18 before it is a plain pointer load and the br ends the function. Ace Attorney Investigations Collection
    (Unity 2022.3 IL2CPP) main+0x1d271bc: ldr x18,[x0,#0x18]; ...; ldr x16,[sp]; ...; br x18, a thunk that moves stack arguments and jumps to the method pointer at +0x18"""
    if j + 1 != len(insl): return False
    for p in reversed(insl[:j]):
        if 'x18' not in [p.reg_name(r) for r in p.regs_access()[1]]: continue
        return p.mnemonic == 'ldr' and bool(re.fullmatch(r'x18, \[(x\d+|sp)(, #(0x[0-9a-f]+|\d+))?\]', p.op_str))
    return False


def tail_call_padded(insl, j):
    """An unframed, straight-line pointer thunk ending in br x18 and unreachable NOP or zero trap padding."""
    if j + 1 >= len(insl) or any(not (p.mnemonic == 'nop' or p.mnemonic == 'udf' and p.op_str == '#0') for p in insl[j + 1:]): return False
    if any(b.address != a.address + 4 for a, b in zip(insl, insl[1:])): return False
    for p in insl[:j]:
        if p.mnemonic not in ('mov', 'ldr', 'ldrh', 'ldp', 'add', 'str', 'stp'): return False
        if {p.reg_name(r) for r in p.regs_access()[1]} & {'sp', 'wsp', 'fp', 'lr', 'x29', 'w29', 'x30', 'w30'}: return False
    for p in reversed(insl[:j]):
        if not {'x18', 'w18'} & {p.reg_name(r) for r in p.regs_access()[1]}: continue
        return p.mnemonic in ('ldr', 'ldp') and bool(re.fullmatch(r'x18, (x\d+, )?\[(x\d+|sp)(, #(0x[0-9a-f]+|\d+))?\]', p.op_str))
    return False


def tail_call(insl, j):
    """After terminal or padded unframed tails, a br x18 with other code after it is a tail call only when the frame is provably gone: a jump inside a function needs that function's frame.
    A wrong accept is silent, where a rejection stops at `jump table <addr>`, so anything not proven here is rejected. Two forms (Warm Snow and Ori and the Blind Forest, Unity IL2CPP):
    a 16-byte thunk, stp x29,x30,[sp,#-0x10]!; mov x29,sp, only guards and argument moves, its error blocks after the br; or an ordinary function, sub sp,sp,#N first and add sp,sp,#N right
    before the br, the pair saved to and restored from one slot, whose body may branch and call (lazy init, loops) and whose other paths may follow the br. Either way nothing writes sp, x29
    or x30 on the way, no stack store touches the pair, and from the restore to the br every path runs straight"""
    if j + 1 == len(insl): return tail_call_at_end(insl, j)
    if tail_call_padded(insl, j): return True
    if j < 4 or any(b.address != a.address + 4 for a, b in zip(insl, insl[1:])): return False
    writes = lambda p: {p.reg_name(r) for r in p.regs_access()[1]}
    cond = lambda p: p.mnemonic in ('cbz', 'cbnz', 'tbz', 'tbnz') or p.mnemonic.startswith('b.')
    # The last write of x18 is a plain pointer load
    load = next((k for k in range(j - 1, -1, -1) if writes(insl[k]) & {'x18', 'w18'}), None)
    if load is None or insl[load].mnemonic not in ('ldr', 'ldp') or not re.fullmatch(r'x18, (x\d+, )?\[(x\d+|sp)(, #(0x[0-9a-f]+|\d+))?\]', insl[load].op_str): return False
    # The frame. disp is the saved pair's offset from sp
    thunk = insl[0].mnemonic == 'stp' and insl[0].op_str == 'x29, x30, [sp, #-0x10]!'
    if thunk:
        if insl[1].mnemonic != 'mov' or insl[1].op_str != 'x29, sp': return False
        if insl[j - 1].mnemonic != 'ldp' or insl[j - 1].op_str != 'x29, x30, [sp], #0x10': return False
        restore, start, disp, saved, fp_set = j - 1, 2, 0, True, True
    else:
        sub, add = (re.fullmatch(r'sp, sp, #(0x[0-9a-f]+|\d+)', p.op_str) if p.mnemonic == m else None for p, m in ((insl[0], 'sub'), (insl[j - 1], 'add')))
        if not sub or not add or int(sub[1], 0) != int(add[1], 0): return False
        restore = next((k for k in range(j - 2, 0, -1) if insl[k].mnemonic == 'ldp' and re.fullmatch(r'x29, x30, \[sp(, #(0x[0-9a-f]+|\d+))?\]', insl[k].op_str)), None)
        if restore is None: return False
        disp = insl[restore].operands[-1].mem.disp
        if disp < 0 or disp + 16 > int(sub[1], 0): return False
        start, saved, fp_set = 1, False, False
    tail = min(load, restore)   # no call or jump from here on
    after_br = insl[j].address
    setup_end = insl[start].address   # no branch re-enters the frame's setup: raised as the setup is walked
    targets = []
    guarded = False
    for k in range(start, j - 1):   # the body and the epilogue; j - 1 is the frame's last restore or add sp
        p = insl[k]
        if k == restore: continue
        if cond(p) or p.mnemonic == 'b':
            t = p.operands[-1].imm
            if not saved or k >= restore or p.mnemonic == 'b' and k >= tail: return False
            if t > after_br: guarded = True
            elif thunk: return False
            targets.append(t)
            continue
        if p.mnemonic in ('bl', 'blr'):
            # A saved x30, and x18 not live across the call
            if thunk or not saved or k >= tail: return False
            continue
        if p.mnemonic in ('br', 'ret', 'udf', 'brk', 'hlt', 'svc', 'hvc', 'smc', 'msr', 'sys', 'dc', 'ic'): return False
        w = writes(p)
        if w & {'sp', 'wsp', 'lr', 'x30', 'w30'}: return False
        if w & {'fp', 'x29', 'w29'}:
            sets_fp = p.op_str == 'x29, sp' and not disp if p.mnemonic == 'mov' else p.mnemonic == 'add' and p.op_str.startswith('x29, sp, #') and p.operands[2].imm == disp
            if k > restore or fp_set or not saved or not sets_fp: return False
            fp_set = True
            setup_end = insl[k + 1].address
            continue
        if not saved and p.mnemonic == 'stp' and p.op_str == insl[restore].op_str:
            saved = True
            setup_end = insl[k + 1].address
            continue
        if '[' not in p.op_str or p.mnemonic.startswith(('ldr', 'ldur', 'ldp', 'ldar', 'prfm')): continue
        # regs_access does not report memory writes, so a stack store's bytes are checked against the saved pair. A register offset is unproven. A store through another base can
        # alias it only through a pointer to the frame's own pair, which no compiled code holds; a function that calls out cannot prove that of its callees either, so only the thunk rejects them
        if k > restore or p.mnemonic not in ('str', 'strb', 'strh', 'stur', 'sturb', 'sturh', 'stp') or p.writeback: return False
        mem = p.operands[-1].mem
        base = p.reg_name(mem.base)
        if base not in ('sp', 'fp', 'x29'):
            if thunk: return False
            continue
        if mem.index or base != 'sp' and not fp_set: return False
        at = mem.disp + (disp if base != 'sp' else 0)
        size = {'b': 1, 'h': 2}.get(p.mnemonic[-1]) or {'x': 8, 'w': 4, 'q': 16, 'd': 8, 's': 4, 'h': 2, 'b': 1}.get(p.reg_name(p.operands[0].reg)[0], 8)
        if p.mnemonic == 'stp': size *= 2
        if at < 0 or at < disp + 16 and at + size > disp: return False
    if not saved: return False
    # What follows the br never comes back to a place whose stack it cannot vouch for. A thunk's is error blocks entered by a guard, leaving through a call or a trap; a function's may be any of its other paths
    suffix = insl[j + 1:]
    leaves = False
    for p in suffix:
        if p.mnemonic == 'bl':
            if insl[0].address <= p.operands[-1].imm <= insl[-1].address: return False
            leaves = True
        elif (cond(p) or p.mnemonic == 'b') and p.operands[-1].imm <= after_br: return False
    if thunk and (not guarded or not leaves or suffix[-1].mnemonic not in ('bl', 'udf', 'b') or any(p.mnemonic in ('ret', 'br', 'blr') for p in suffix)): return False
    # Nothing re-enters the frame's setup, or lands past the restore: the frame's end is what the proof rests on. A guard may skip a reload of x18 (Subnautica main+0x24f210 through x2)
    return not any(t < setup_end or insl[restore].address < t <= after_br for t in targets)

def jump_bytes_far(insl, j, half):
    """The byte / halfword table form with its add further back (Octopath Traveler 0 main+0x37f9bc8: adr x18,#L; ldrb w0,[x17,x15]; add x18,x18,x0,lsl #2, then 17 register moves before br x18).
    Up to 32 instructions back, and x18 must not change between the add and the br. Tried only where the 16-instruction search and the offset forms find nothing. Returns (base, width) or None;
    half(base): the pads a halfword table needs (half_pads)"""
    ctx = insl[max(0, j - 32):j]
    for k in range(len(ctx) - 1, -1, -1):
        p = ctx[k]
        if p.mnemonic == 'add' and p.op_str.startswith('x18, x18,') and 'lsl #2' in p.op_str: break
        if writes_reg(p, 'x18'): return None
    else: return None
    rn = p.reg_name(p.operands[2].reg); idx = {'lr': 30, 'fp': 29}.get(rn, num(rn))
    base = next((q.operands[1].imm for q in reversed(ctx[:k]) if q.mnemonic == 'adr' and q.op_str.startswith('x18,')), None)
    ld = next((q for q in reversed(ctx[:k]) if q.mnemonic in ('ldrb', 'ldrsb', 'ldrh', 'ldrsh') and num(q.reg_name(q.operands[0].reg)) == idx), None)
    if base is None or ld is None: return None
    return base, 256 if ld.mnemonic in ('ldrb', 'ldrsb') else half(base) or 65536


def disasm_fn(md, IMG, fa, fb):
    """A function's instructions. Capstone stops at the first word it cannot decode, so go on after it: Monster Hunter Rise main+0x6b34540 is a trap word (0xe7ffdefe)
    in the middle of a function, and the br x18 jump table after it (main+0x6b346d0) was never seen"""
    out, a = [], fa
    while a < fb:
        l = list(md.disasm(bytes(IMG[a:fb]), a))
        out += l; a = (l[-1].address + 4 if l else a) + 4
    return out
# Text with no unwind entry is one function to func_of. FINAL FANTASY RESONANCE 1.0.1 main (Unreal Engine 5.6.1) has 82 MB of it (main+0x6c5008 to +0x59220c0) beside the 6.65 MB before its
# first FDE: disassembled with details at once, it took 100 GB of memory and the rewrite never finished on a 16 GB Mac. A function longer than BIG_FN is analysed in pieces of about PIECE
# bytes, cut only right after an unconditional ret / br / b where no conditional branch and no b within ±PIECE_B crosses: a window, a jump table's context (the bounds check's branch
# and the table base before it) and a retry block reach each other by fall-through or by such branches, so each lies within one piece. Farther b / bl that cross a cut (calls and
# tail calls) are checked once every piece is done: none may land inside a window or a retry block (far_into). With b up to 1 MB counted, tail calls between neighbouring functions left
# 21,385 cut points in that 82 MB and pieces of up to 6.5 MB (about 4 GB while disassembled); with 64 KB, 185,228 points and none over PIECE
BIG_FN, PIECE, PIECE_B = 0x40000, 0x40000, 0x10000


def pieces(IMG, fa, fb):
    """[(start, end)] covering [fa, fb), and the far b / bl in it as [(site, target)]"""
    from array import array
    n = (fb - fa) // 4
    w = memoryview(bytes(IMG[fa:fa + 4 * n])).cast('I')
    cross = array('i', bytes(4 * (n + 2))); far = []
    for i in range(n):
        x = w[i]; t = x >> 24
        if t == 0x54 and not x & 0x10 or t & 0x7E == 0x34: d = (x >> 5) & 0x7FFFF; d -= (d & 0x40000) << 1   # b.cond, cbz / cbnz
        elif t & 0x7E == 0x36: d = (x >> 5) & 0x3FFF; d -= (d & 0x2000) << 1                                  # tbz / tbnz
        elif t & 0x7C == 0x14:                                                                                # b, bl
            d = x & 0x3FFFFFF; d -= (d & 0x2000000) << 1
            if t & 0x80 or 4 * abs(d) > PIECE_B: far.append((fa + 4 * i, fa + 4 * (i + d))); continue
        else: continue
        lo, hi = max(min(i, i + d), -1), min(max(i, i + d), n)   # the branch crosses the cut before instruction k when lo < k <= hi
        cross[lo + 1] += 1; cross[hi + 1] -= 1
    cand, c = [], 0
    for k in range(n):
        c += cross[k]
        x = w[k - 1] if k else 0
        if k and not c and (x & 0xFFFFFC1F in (0xD65F0000, 0xD61F0000) or x >> 26 == 0x05): cand.append(k)   # after ret / br / b, nothing crossing
    cuts, s = [], 0
    while s + PIECE // 4 < n:
        j = bisect.bisect_right(cand, s + PIECE // 4) - 1
        if j < 0 or cand[j] <= s: j = bisect.bisect_right(cand, s + PIECE // 4)
        if j >= len(cand): break
        s = cand[j]; cuts.append(s)
    b = [0] + cuts + [n]
    return [(fa + 4 * p, fa + 4 * q) for p, q in zip(b, b[1:])], far


def branch_entries(IMG, CODE_RANGES, ranges):
    """Direct branches (b, bl, b.cond, cbz / cbnz, tbz / tbnz) from anywhere in the module's code into each range from outside it: {range: {target}}. A data word that
    decodes as a branch only adds an entry, which makes a proof stricter. Only the words whose top byte is a branch's are decoded (found with bytes.translate and re, in
    C): b / bl in the whole text, the conditional branches, which reach 1 MB, only near the ranges (2.9 s for the 130 MB text of Sonic Superstars' main)"""
    out = {r: set() for r in ranges}
    if not ranges: return out
    lo_ = [a for a, _ in ranges]
    def marks(tops):
        b = bytearray(256)
        for t in tops: b[t] = 1
        return bytes(b)
    far, near = marks([*range(0x14, 0x18), *range(0x94, 0x98)]), marks([0x54, 0x34, 0x35, 0xB4, 0xB5, 0x36, 0x37, 0xB6, 0xB7])
    def scan(start, end, mark):
        n = (end - start) // 4
        if n <= 0: return
        data = bytes(IMG[start:start + 4 * n]); words = memoryview(data).cast('I')
        for m_ in re.finditer(b'\x01', data[3::4].translate(mark)):
            i = m_.start(); w = words[i]; t = w >> 24
            if t == 0x54 or t & 0x7E == 0x34:
                if t == 0x54 and w & 0x10: continue
                d = (w >> 5) & 0x7FFFF; d -= (d & 0x40000) << 1
            elif t & 0x7E == 0x36: d = (w >> 5) & 0x3FFF; d -= (d & 0x2000) << 1
            else: d = w & 0x3FFFFFF; d -= (d & 0x2000000) << 1
            at = start + 4 * i; dest = at + 4 * d
            k = bisect.bisect_right(lo_, dest) - 1
            if k >= 0 and dest < ranges[k][1] and not ranges[k][0] <= at < ranges[k][1]: out[ranges[k]].add(dest)
    windows = []
    for a, b in ranges:   # merged windows a conditional branch can reach the ranges from
        a, b = max(0, a - (1 << 20)) & ~3, b + (1 << 20)
        if windows and a <= windows[-1][1]: windows[-1][1] = max(windows[-1][1], b)
        else: windows.append([a, b])
    for start, end in CODE_RANGES:
        scan(start, end, far)
        for a, b in windows:
            if max(start, a) < min(end, b): scan(max(start, a), min(end, b), near)
    return out


def analyze_functions(rw):
    import jump_solver
    IMG, TEXT_END, CODE_RANGES = rw.img, rw.text_end, rw.code_ranges
    starts, DATA_BLOCKS, kinds = rw.starts, rw.data_blocks, rw.kinds
    md, native, progress = rw.md, rw.native, rw.progress
    def func_of(a):
        """The function holding a: from the FDE start at or before it to the next one. Code before the first FDE is one function as well, from the end of the data block before it (or the text's
        start) to the first FDE: FINAL FANTASY RESONANCE 1.0.1 main (Unreal Engine 5.6.1) has no unwind entry before main+0x6a75d4, and each of its sites there used to be a function of one
        instruction, so the byte jump table at main+0x219234 (adr x18; ldrb w0,[x17,x16]; add x18,x18,x0,lsl #2; br x18) was never seen. Of the 120 modules of 33 games on hand, only one other has x18
        sites before its first FDE (DRAGON QUEST VII Reimagined main, 110 before +0xb310, none in an exclusive window or a br x18), so every other rewrite is byte-identical"""
        i = bisect.bisect_right(starts, a) - 1
        if i >= 0: return (starts[i], starts[i + 1] if i + 1 < len(starts) else TEXT_END)
        return (max((e for s, e in DATA_BLOCKS if e <= a), default=0), starts[0]) if starts else (a, a + 4)
    done = set(); windows = []; jumps = {}; tabjumps = {}; tailcalls = set(); retries = []
    funcs = sorted({func_of(a) for a, (k, _) in kinds.items() if k == 'x18'})
    far_into, rmid_all, newly_accepted = [], set(), set()
    if any(fb - fa > BIG_FN for fa, fb in funcs):
        sites18 = sorted(a for a, (k, _) in kinds.items() if k == 'x18'); split = []
        for fa, fb in funcs:
            if fb - fa <= BIG_FN: split.append((fa, fb)); continue
            ps, far = pieces(IMG, fa, fb); far_into += far
            split += [(p, q) for p, q in ps if bisect.bisect_left(sites18, p) < bisect.bisect_left(sites18, q)]   # the pieces that hold x18 sites
            print(f'function {fa:#x}..{fb:#x} ({(fb - fa) / 2**20:.2f} MB, no unwind entries) analysed in {len(ps)} pieces')
        funcs = split
    # Offset tables (ldrsw / ldrb / ldrh + add + br x18) are proved by jump_solver, over each function's (or piece's) control flow: the values the index can take at the
    # load and the base on every path, every dispatch of the function together (see docs/reference/rewriter.md, "Jump tables proved over control flow"). Direct branches from
    # the rest of the module are entries of the functions they land in; targets of tables elsewhere are checked once every function is done
    def code_ok(a): return any(s_ <= a < e_ for s_, e_ in CODE_RANGES)
    solved, entries_in, pad_starts, pads_at = {}, {}, [], {}
    fde_starts = set(starts)
    def solve_fn(fa, fb, insl, outside=()):
        nonlocal pad_starts
        if not solved and not entries_in:
            entries_in.update(branch_entries(IMG, CODE_RANGES, funcs))
            pads_at.update(nso_code.landing_pads(IMG)); pad_starts = sorted(pads_at)   # C++ exception landing pads and the calls they catch
        i, j = bisect.bisect_left(pad_starts, fa), bisect.bisect_left(pad_starts, fb)
        landing = {a: pads_at[a] for a in pad_starts[i:j]}
        unwound = (fa, fb) == func_of(fa) and fa in fde_starts   # a function its FDE describes, not a piece of text without unwind entries
        solved[(fa, fb)] = jump_solver.solve_all(insl, IMG, code_ok, entries_in.get((fa, fb), ()), outside, landing, unwound)
        return solved[(fa, fb)]
    def table_at(fa, fb, insl, at):
        """(targets, None) for the table the br at at reads, or (None, why)"""
        found, failed = solved[(fa, fb)] if (fa, fb) in solved else solve_fn(fa, fb, insl)
        return found.get(at), failed.get(at, 'not a dispatch')
    def half_pads(fa, fb, insl, at, base):
        """Landing pads a halfword table needs (ldrh wE,[xT,xI,lsl #1]; ...; adr x18,#L; add x18,x18,xE,lsl #2; br x18: target = L + 4 x entry): its largest entry + 1, from the
        table the solver read, or None (site_br then gives all 65,536 entries a pad, 768 KB: Animal Crossing: New Horizons 3.0.3 main has 51 such tables, 40 MB, which put its patch
        area's end beyond the +-128 MB a B reaches). Byte tables keep their 256 pads (3 KB)"""
        tgt, _ = table_at(fa, fb, insl, at)
        if not tgt or any(t < base or (t - base) % 4 for t in tgt): return None
        return max(t - base for t in tgt) // 4 + 1
    selects = {}
    function_ends = dict(nso_code.fde_ranges(IMG))
    progress('functions')
    for n_fn, (fa, fb) in enumerate(funcs):
        progress('functions', n_fn, len(funcs))
        if native and not native.function(fa, fb, function_ends.get(fa, 0)): continue
        insl = disasm_fn(md, IMG, fa, fb)
        by_address = None
        ws = find_windows(insl)
        for wseg in ws:
            windows.append(wseg); done |= {x.address for x in wseg}
            if any(x.mnemonic == 'b' for x in wseg): newly_accepted.add(wseg[0].address)
        for j, ins in enumerate(insl):
            if ins.mnemonic == 'csel' and fa in function_ends and ins.address < function_ends[fa] <= fb and ins.address not in done:
                if args := select_x18(ins):
                    if by_address is None: by_address = {p.address: p for p in insl}
                    temp = select_scratch(ins.address, by_address, function_ends[fa], args[0])
                    if temp is not None: selects[ins.address] = args, temp
            if ins.mnemonic == 'br' and ins.op_str == 'x18':
                base = width = None
                # 16 instructions back, as for the offset-table form: Hades main+0x1135d0 has six vector moves between the add and the br, which put its adr x18 nine back
                ctx = insl[max(0, j - 16):j]
                for p in reversed(ctx):
                    if p.mnemonic == 'adr' and p.op_str.startswith('x18,'): base = p.operands[1].imm; break
                for p in reversed(ctx):
                    if p.mnemonic == 'add' and p.op_str.startswith('x18, x18,') and 'lsl #2' in p.op_str:
                        # capstone names x30 'lr' (and x29 'fp'): Age of Calamity main+0x1382160 indexes with add x18,x18,x30,lsl #2 after ldrb w30,[x14,x12]
                        rn = p.reg_name(p.operands[2].reg); idx = {'lr': 30, 'fp': 29}.get(rn, num(rn))
                        for q in reversed(ctx):
                            if q.mnemonic in ('ldrb', 'ldrsb') and num(q.reg_name(q.operands[0].reg)) == idx: width = 256
                            if q.mnemonic in ('ldrh', 'ldrsh') and num(q.reg_name(q.operands[0].reg)) == idx: width = (half_pads(fa, fb, insl, ins.address, base) if q.mnemonic == 'ldrh' else None) or 65536 if base else 65536
                            if width: break
                        break
                if not (base and width):
                    if (far := jump_bytes_far(insl, j, lambda b, fa=fa, fb=fb, insl=insl, at=ins.address: half_pads(fa, fb, insl, at, b))): jumps[ins.address] = far; continue   # a byte or halfword table keeps its pads wherever its add is
                    tgt, why = table_at(fa, fb, insl, ins.address)
                    if not tgt and tail_call(insl, j): tailcalls.add(ins.address); continue
                    assert tgt, f'jump table {ins.address:x}: {why}'
                    tabjumps[ins.address] = tgt; continue
                jumps[ins.address] = (base, width)
        # No jump may land in the middle of a window, except a retry block's branch onto the window's store-exclusive (retry_block), which gets a copy of its own
        inwin = {x.address for wseg in ws for x in wseg}; heads = {wseg[0].address for wseg in ws}
        rmid = set()
        for k, x in enumerate(insl) if ws else ():
            if x.mnemonic in ('b', 'bl', 'cbz', 'cbnz', 'tbz', 'tbnz') or x.mnemonic.startswith('b.'):
                t = x.operands[-1].imm
                if t in inwin and t not in heads:
                    wseg = next(w for w in ws if any(y.address == t for y in w))
                    if x.mnemonic != 'bl' and any(y.address == x.address for y in wseg):
                        newly_accepted.add(wseg[0].address)
                        continue
                    rb = retry_block(insl, k, wseg) if x.mnemonic not in ('b', 'bl') else None
                    assert rb, f'branch into window {x.address:x}'
                    assert not any(y.address in done for y in rb[0]), f'retry block overlaps a window {rb[0][0].address:x}'
                    tail_addrs = {y.address for y in rb[1]}
                    for y in rb[1]:
                        if y.mnemonic in ('cbz', 'cbnz', 'tbz', 'tbnz') or y.mnemonic.startswith('b.'):
                            dest = y.operands[-1].imm
                            assert dest not in inwin or dest in heads or dest in tail_addrs, f'retry copy branches into window {y.address:x}'
                    retries.append([(rb[0], x.address + 4), (rb[1], wseg[-1].address + 4)])
                    done |= {y.address for y in rb[0]}; rmid |= {y.address for y in rb[0][1:]}
        for x in insl if rmid else ():
            if x.mnemonic in ('b', 'bl', 'cbz', 'cbnz', 'tbz', 'tbnz') or x.mnemonic.startswith('b.'):
                assert x.operands[-1].imm not in rmid, f'branch into retry block {x.address:x}'
        for a_, tgt in tabjumps.items():
            if fa <= a_ < fb: assert not any(t in inwin and t not in heads for t in tgt), f'jump table target into window {a_:x}'
        rmid_all |= rmid
    # Windows and retry blocks own their words. The other sites use the proved
    # branch destinations or scratch registers, and sites.tsv records the tables.
    rw.done, rw.windows, rw.retries = done, windows, retries
    rw.jumps, rw.tabjumps, rw.tailcalls, rw.selects = jumps, tabjumps, tailcalls, selects
    check_entries(rw, funcs, far_into, rmid_all, newly_accepted, solved, solve_fn, func_of)


def check_entries(rw, funcs, far_into, rmid_all, newly_accepted, solved, solve_fn, func_of):
    IMG, CODE_RANGES = rw.img, rw.code_ranges
    windows, jumps, tabjumps = rw.windows, rw.jumps, rw.tabjumps
    if far_into:   # functions analysed in pieces (pieces above): their far b / bl, and every jump table's targets (a cut may follow a br x18), may not land inside a window or a retry block
        win_mid = {x.address for wseg in windows for x in wseg[1:]}
        for at, to in far_into: assert to not in win_mid and to not in rmid_all, f'far branch into a window or retry block {at:x}'
        for at, tgt in tabjumps.items(): assert not any(t in win_mid or t in rmid_all for t in tgt), f'jump table target into a window or retry block {at:x}'

    # Direct branches from other functions were not part of the per-function entry check above.
    for w in windows:
        if w[0].address in newly_accepted:
            assert all(b.address == a.address + 4 for a, b in zip(w, w[1:])), f'noncontiguous window {w[0].address:x}'
    new_mid = {x.address for w in windows if w[0].address in newly_accepted for x in w[1:]}
    # A table's targets in another function (or piece) are entries there that its proof did not see: prove those functions again with them
    fstarts = [fa for fa, _ in funcs]
    def range_of(a):
        i = bisect.bisect_right(fstarts, a) - 1
        return funcs[i] if i >= 0 and a < funcs[i][1] else None
    outside = {}
    for at, tgt in tabjumps.items():
        for t in tgt:
            if (r := range_of(t)) is not None and r != range_of(at): outside.setdefault(r, set()).add(t)
    for at, (b, width) in jumps.items():
        if (r0 := range_of(at)) is None: continue
        for t in range(b, b + 4 * width, 4):
            if (r := range_of(t)) is not None and r != r0: outside.setdefault(r, set()).add(t)
    for (fa, fb), ts in outside.items():
        if (fa, fb) not in solved: continue
        before = solved[(fa, fb)][0]
        found, _ = solve_fn(fa, fb, disasm_fn(rw.md, IMG, fa, fb), ts)
        for at in before:
            if at in tabjumps: assert set(found.get(at) or ()) == set(tabjumps[at]), f'jump table {at:x}: an entry from another function is not proved'
    if new_mid:
        for start, end in CODE_RANGES:
            for at in range(start, end - 3, 4):
                w = struct.unpack_from('<I', IMG, at)[0]; t = w >> 24
                if t == 0x54 and not w & 0x10 or t & 0x7E == 0x34: d = (w >> 5) & 0x7FFFF; d -= (d & 0x40000) << 1
                elif t & 0x7E == 0x36: d = (w >> 5) & 0x3FFF; d -= (d & 0x2000) << 1
                elif t & 0x7C == 0x14: d = w & 0x3FFFFFF; d -= (d & 0x2000000) << 1
                else: continue
                dest = at + 4 * d
                if dest in new_mid: assert func_of(at) == func_of(dest), f'branch into window from another function {at:x}'
