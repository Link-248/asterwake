"""Detect polling loops that need a host yield and emit their copies."""
import bisect
import os
import re
import struct

from capstone.arm64 import ARM64_OP_IMM, ARM64_OP_MEM, ARM64_OP_REG
from nso_asm import ADDI, ADRP, BLR, LDP_POST, STP_PRE
from rewrite_gates import emit_gate_call
from rewrite_workers import in_parallel
from rewrite_x18 import num


# ---- Spin waits (every module) ----
# A guest loop that polls memory until another thread changes it fills only its own core on the Switch, where any higher-priority thread pinned there preempts it, so the
# spin costs the game nothing; on the host it takes a whole core from the threads doing the work. Paper Mario: The Thousand-Year Door's gfx::ParallelManager workers
# (main+0xa8e680, three, pinned at priority 45) poll their job list this way while a batch is pending.
# A loop counts as a spin wait only when it provably cannot leave by itself. From its head T, every pass along the region R (the paths from T back to T, within SPIN_WIN bytes
# after T) runs only loads, register and flag arithmetic, direct branches and barriers: no store, call, SVC, system register or event wait; and no register or flag that is
# live at T is written in R (no counter, cursor or delay). One exception: an exclusive add of a constant (ld(a)xr; add/sub #k; st(l)xr; cbnz) that every path back to T
# undoes on the same address (a worker that registers with a job, sees it finished and backs out). Three more let a poll that takes a spin lock to look at the state it waits
# for count too (spin_lock, spin_store): a lock taken (an exclusive test-and-set retried until its store succeeds) and released (an exclusive compare-and-clear, or a store-release
# of zero) on the same address on every path back to T; a test loop on a word (load, compare with a constant, branch back to the load) inside R; and stores whose value and
# address registers R never writes, at most SPIN_STORES of them and only beside a load (see below). Every loop the search took without these still counts as before, the
# same region over the same back-edges or a wider one over more. Breath of the Wild's job queue (main+0xef62dc) is such a poll: the first item of some jobs is for the
# thread of core 0, and the others wait until it is taken, taking and releasing the queue's lock on every pass; polled at full speed by two workers, the lock went back and
# forth between their cores, and the main thread, whose item it was, lost nearly every exclusive store to them (CPU frames of 30-200 ms with three cores spinning there).
# 1.6.0's compiler writes the same lock without clrex, its failed test going straight back to the exclusive load (main+0x12c0e48); spin_lock takes both forms. A lock that
# heads no poll still has its own retry loop as a spin wait (Mario vs. Donkey Kong's test-and-test-and-set locks, main+0x470fa8).
# Such a pass leaves memory and registers as it found them (a pass with stores, from its last state change on), so only another thread can end the loop, and a pause
# there changes only timing. R is copied into the patch area; the original back-edges jump to the copy (no pause on the first pass, so a
# single retry costs nothing), the copy's back-edges go through a spin gate, which the host takes as a yield with the yield back-off (hle_thread.c dm_spin_wait), and exits
# from the copy go back to the original code. The gate keeps every register and the flags (entry.S)
SPIN_PATHS, SPIN_STEPS, SPIN_STORES = 256, 4096, 4   # complete paths back to T; search steps (R itself lies within SPIN_WIN bytes)
# Stores in a region: each writes a fixed value to a fixed address, so the words they write can hold only their first values or the stored ones, and the registers at T are the
# same on every pass: with at most SPIN_STORES of them a loop can change its own state only a few hundred passes at most (each a cycle of a few instructions), then its passes
# repeat, and only another thread ends it. The gate polls on for its first 2 ms, so a loop that ends by itself never sleeps there
SPIN_LSE = ('ldadd', 'ldclr', 'ldeor', 'ldset', 'ldsmax', 'ldsmin', 'ldumax', 'ldumin')
SPIN_BAD = {'bl', 'blr', 'br', 'ret', 'eret', 'svc', 'hvc', 'smc', 'brk', 'hlt', 'udf', 'mrs', 'msr', 'sys', 'sysl', 'wfe', 'wfi', 'sev', 'sevl', 'clrex', 'dc', 'ic', 'at',
            'tlbi', 'drps', 'dcps1', 'dcps2', 'dcps3', 'blraa', 'blrab', 'blraaz', 'blrabz', 'braa', 'brab', 'braaz', 'brabz', 'retaa', 'retab', 'eretaa', 'eretab'}


def spin_norm(n):
    n = {'fp': 'x29', 'lr': 'x30', 'wsp': 'sp'}.get(n, n)
    if n in ('wzr', 'xzr'): return None
    m = re.fullmatch(r'[wx](\d+)', n)
    if m: return 'x' + m.group(1)
    m = re.fullmatch(r'[bhsdqv](\d+)', n)
    return 'v' + m.group(1) if m else n


def spin_rw(ins):
    """(registers read, registers written), w / x and the vector views merged. Capstone's own lists are not enough: it lists a compare's first operand as written and the flags
    as read by cbz / tbz, and leaves out the destination of adds (sdk+0x31033c in Paper Mario: The Thousand-Year Door, adds w9,w9,#8; b.ne: a counted loop). So every register
    operand counts as well: operand 0 written and the others read, or for a load all of them written (its address registers are in capstone's reads)"""
    m = ins.mnemonic
    regs = [spin_norm(ins.reg_name(o.reg)) for o in ins.operands if o.type == ARM64_OP_REG]
    ops = set(regs) - {None}
    if m in ('cbz', 'cbnz', 'tbz', 'tbnz'): return ops, set()
    if m.startswith('b.'): return {'nzcv'}, set()
    if m == 'b': return set(), set()
    if m in ('cmp', 'cmn', 'tst', 'fcmp', 'fcmpe'): return ops, {'nzcv'}
    if m in ('ccmp', 'ccmn', 'fccmp', 'fccmpe'): return ops | {'nzcv'}, {'nzcv'}
    r, w = ins.regs_access()
    r, w = {spin_norm(ins.reg_name(x)) for x in r} - {None}, {spin_norm(ins.reg_name(x)) for x in w} - {None}
    if m.startswith(('ld', 'prfm', 'prfum')): return r, w | ops
    return r | (set(regs[1:]) - {None}), w | (set(regs[:1]) - {None})


def spin_kind(ins):
    """'br' direct branch, 'pc' adr / adrp, 'ok' a load or register / flag arithmetic, None anything else"""
    if ins is None: return None
    m = ins.mnemonic
    if m in ('b', 'cbz', 'cbnz', 'tbz', 'tbnz') or m.startswith('b.'): return 'br'
    if m in ('adr', 'adrp'): return 'pc'
    if m in SPIN_BAD or m.startswith(('st', 'cas', 'swp') + SPIN_LSE): return None
    mem = any(o.type == ARM64_OP_MEM for o in ins.operands)
    if m.startswith(('ld', 'prfm', 'prfum')): return 'ok' if mem else None   # no memory operand: a pc-relative literal load
    return None if mem else 'ok'


def spin_store(ins):
    """str / strb / strh / stur / sturb / sturh of a w register or zr to [xN{,#imm}] (no writeback, no register offset) → (value register or None for zr, base register), or None"""
    if ins is None or ins.mnemonic not in ('str', 'strb', 'strh', 'stur', 'sturb', 'sturh') or ins.writeback or len(ins.operands) != 2: return None
    v, o = ins.operands
    if v.type != ARM64_OP_REG or o.type != ARM64_OP_MEM or o.mem.index: return None
    vn = ins.reg_name(v.reg)
    if not (vn.startswith('w') or vn in ('xzr',)): return None
    return (spin_norm(vn), spin_norm(ins.reg_name(o.mem.base)))


# Instruction words that end every path through them, told apart by their encoding alone: bl; br / blr / ret; svc / brk; str / strb / strh and the vector str (unsigned offset;
# unscaled, pre / post-index; register offset); stp / stnp; ldadd and the other LSE atomics. Exclusive stores are left to the full check (the exclusive add), and so are the pre /
# post-index loads: a seqlock read in SDK 15's nn::time (sdk+0x3d3270) moves a base it sets again on each pass
SPIN_STOP = ((0xFC000000, 0x94000000), (0xFE000000, 0xD6000000), (0xFF000000, 0xD4000000), (0x3FC00000, 0x39000000), (0x3FC00000, 0x3D000000), (0x3FC00000, 0x3D800000),
             (0x3FE00000, 0x38000000), (0x3FE00C00, 0x38200800), (0x3FE00000, 0x3C000000), (0x3FE00000, 0x3C800000), (0x3A400000, 0x28000000), (0x3F200C00, 0x38200000))


def spin_quick(IMG, T, hi):
    """a back-edge to T can be reached from T without passing a word of SPIN_STOP (only such heads get the full check, which decodes)"""
    seen, todo = set(), [T]
    while todo:
        a = todo.pop()
        if a in seen or not T <= a <= hi: continue
        seen.add(a); w = struct.unpack_from('<I', IMG, a)[0]; t = w >> 24
        if 0x14 <= t <= 0x17: succ = (a + (((w & 0x3FFFFFF) ^ 0x2000000) - 0x2000000) * 4,)
        elif t == 0x54 or t & 0x7E == 0x34: succ = (a + ((((w >> 5) & 0x7FFFF) ^ 0x40000) - 0x40000) * 4, a + 4)
        elif t & 0x7E == 0x36: succ = (a + ((((w >> 5) & 0x3FFF) ^ 0x2000) - 0x2000) * 4, a + 4)
        elif any(w & m == v for m, v in SPIN_STOP) and not (w & 0xBFC00000 in (0xB9000000, 0x39000000, 0x79000000) or w & 0xBFE00C00 in (0xB8000000, 0x38000000, 0x78000000)): continue   # str / strb / strh (immediate, unscaled) may store the same on every pass
        else: succ = (a + 4,)
        if T in succ: return True
        todo.extend(succ)
    return False


class SpinNo(Exception): pass


def spin_rmw(spin_ins, a):
    """ld(a)xr wA,[xN]; add|sub wB,wA,#k; st(l)xr wS,wB,[xN]; cbnz wS,<the load> at a → (xN, ±k, registers written, the four instructions), or None"""
    l = [spin_ins(a + 4 * i) for i in range(4)]
    if None in l or l[0].mnemonic not in ('ldxr', 'ldaxr') or l[1].mnemonic not in ('add', 'sub') or l[2].mnemonic not in ('stxr', 'stlxr') or l[3].mnemonic != 'cbnz': return None
    r = lambda x, i: x.reg_name(x.operands[i].reg)
    if len(l[1].operands) != 3 or l[1].operands[2].type != ARM64_OP_IMM or 'lsl' in l[1].op_str: return None
    base = l[0].operands[1].mem
    if base.disp or base.index or l[2].operands[2].mem.base != base.base or l[2].operands[2].mem.disp: return None
    if r(l[1], 1) != r(l[0], 0) or r(l[2], 1) != r(l[1], 0) or r(l[3], 0) != r(l[2], 0) or l[3].operands[1].imm != a: return None
    k = l[1].operands[2].imm * (1 if l[1].mnemonic == 'add' else -1)
    return spin_norm(l[0].reg_name(base.base)), k, {spin_norm(r(l[0], 0)), spin_norm(r(l[1], 0)), spin_norm(r(l[2], 0))} - {None}, l

def spin_lock(spin_ins, a):
    """An exclusive spin lock sequence or a test loop entered at a → (kind, xN, its instructions, how many of them come before a, how many from a on, registers read, registers written)
    'acq'  ld(a)xr wA,[xN]; cbz wA,+16; clrex; b <the load>; st(l)xr wS,wK,[xN]; cbnz wS,<the load>    test-and-set, retried until the store succeeds (wK not zero)
           ld(a)xr wA,[xN]; cbnz wA,<the load>; st(l)xr wS,wK,[xN]; cbnz wS,<the load>                    the same without clrex (Breath of the Wild 1.6.0's compiler)
    'rel'  clrex; ld(a)xr wA,[xN]; cmp wA,#k; b.ne <the clrex>; st(l)xr wS,wzr,[xN]; cbnz wS,<the load>  compare-and-clear, entered at the load; or stlr wzr,[xN]
           ld(a)xr wA,[xN]; cmp wA,#k; b.ne <the load>; st(l)xr wS,wzr,[xN]; cbnz wS,<the load>           the same without clrex
    'tst'  ldr|ldrb|ldrh wA,[xN{,#imm}]; cmp wA,#k; b.eq|b.ne <the load>                                 a test loop that only another thread ends
    The forms without clrex retry the exclusive load at once: the next exclusive load replaces the reservation the failed test left"""
    first = spin_ins(a)
    if first is None or first.mnemonic not in ('ldxr', 'ldaxr', 'stlr', 'ldr', 'ldrb', 'ldrh'): return None
    # A plain load can start only the three-word test whose second word is cmp.
    plain_load = first.mnemonic in ('ldr', 'ldrb', 'ldrh')
    if plain_load and ((second := spin_ins(a + 4)) is None or second.mnemonic != 'cmp'): return None
    count = 3 if plain_load else 1 if first.mnemonic == 'stlr' else 6
    l = [first] + [spin_ins(a + 4 * i) for i in range(1, count)]
    r = lambda x, i: x.reg_name(x.operands[i].reg)
    plain = lambda x, i: x.operands[i].type == ARM64_OP_MEM and not x.operands[i].mem.index and not x.operands[i].mem.disp
    m0 = l[0].mnemonic
    if m0 in ('ldxr', 'ldaxr') and None not in l and r(l[0], 0).startswith('w') and plain(l[0], 1):
        base = l[0].operands[1].mem.base; bn = spin_norm(l[0].reg_name(base))
        if (l[1].mnemonic == 'cbnz' and r(l[1], 0) == r(l[0], 0) and l[1].operands[1].imm == a
                and l[2].mnemonic in ('stxr', 'stlxr') and plain(l[2], 2) and l[2].operands[2].mem.base == base and r(l[2], 1) not in ('wzr', 'xzr')
                and l[3].mnemonic == 'cbnz' and r(l[3], 0) == r(l[2], 0) and l[3].operands[1].imm == a):
            return ('acq', bn, l[:4], 0, 4, {bn, spin_norm(r(l[2], 1))}, {spin_norm(r(l[0], 0)), spin_norm(r(l[2], 0))})
        if (l[1].mnemonic == 'cmp' and r(l[1], 0) == r(l[0], 0) and l[1].operands[1].type == ARM64_OP_IMM
                and l[2].mnemonic == 'b.ne' and l[2].operands[0].imm == a and l[3].mnemonic in ('stxr', 'stlxr') and r(l[3], 1) == 'wzr'
                and plain(l[3], 2) and l[3].operands[2].mem.base == base and l[4].mnemonic == 'cbnz' and r(l[4], 0) == r(l[3], 0) and l[4].operands[1].imm == a):
            return ('rel', bn, l[:5], 0, 5, {bn}, {spin_norm(r(l[0], 0)), spin_norm(r(l[3], 0)), 'nzcv'})
        if (l[1].mnemonic == 'cbz' and r(l[1], 0) == r(l[0], 0) and l[1].operands[1].imm == a + 16 and l[2].mnemonic == 'clrex' and l[3].mnemonic == 'b' and l[3].operands[0].imm == a
                and l[4].mnemonic in ('stxr', 'stlxr') and plain(l[4], 2) and l[4].operands[2].mem.base == base and r(l[4], 1) not in ('wzr', 'xzr')
                and l[5].mnemonic == 'cbnz' and r(l[5], 0) == r(l[4], 0) and l[5].operands[1].imm == a):
            return ('acq', bn, l, 0, 6, {bn, spin_norm(r(l[4], 1))}, {spin_norm(r(l[0], 0)), spin_norm(r(l[4], 0))})
        p = spin_ins(a - 4)
        if (p is not None and p.mnemonic == 'clrex' and l[1].mnemonic == 'cmp' and r(l[1], 0) == r(l[0], 0) and l[1].operands[1].type == ARM64_OP_IMM
                and l[2].mnemonic == 'b.ne' and l[2].operands[0].imm == a - 4 and l[3].mnemonic in ('stxr', 'stlxr') and r(l[3], 1) == 'wzr'
                and plain(l[3], 2) and l[3].operands[2].mem.base == base and l[4].mnemonic == 'cbnz' and r(l[4], 0) == r(l[3], 0) and l[4].operands[1].imm == a):
            return ('rel', bn, [p] + l[:5], 1, 5, {bn}, {spin_norm(r(l[0], 0)), spin_norm(r(l[3], 0)), 'nzcv'})
    if m0 == 'stlr' and len(l[0].operands) == 2 and r(l[0], 0) in ('wzr', 'xzr') and plain(l[0], 1):
        bn = spin_norm(l[0].reg_name(l[0].operands[1].mem.base)); return ('rel', bn, l[:1], 0, 1, {bn}, set())
    if (m0 in ('ldr', 'ldrb', 'ldrh') and None not in l[:3] and len(l[0].operands) == 2 and r(l[0], 0).startswith('w') and l[0].operands[1].type == ARM64_OP_MEM
            and not l[0].operands[1].mem.index and not l[0].writeback and l[1].mnemonic == 'cmp' and r(l[1], 0) == r(l[0], 0) and l[1].operands[1].type == ARM64_OP_IMM
            and l[2].mnemonic in ('b.eq', 'b.ne') and l[2].operands[0].imm == a):
        bn = spin_norm(l[0].reg_name(l[0].operands[1].mem.base)); return ('tst', bn, l[:3], 0, 3, {bn}, {spin_norm(r(l[0], 0)), 'nzcv'})
    return None


class SpinSearch:
    """The worker's read-only inputs and the decoder cache for one candidate head."""

    def __init__(self, img, data_blocks, touched, candidates, md=None):
        if md is None:
            from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
            md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
            md.detail = True
        self.img, self.decoded = img, {}
        decoded = self.decoded
        def spin_ins(a):
            if a not in decoded: decoded[a] = next(md.disasm(bytes(img[a:a + 4]), a), None)
            return decoded[a]
        self.spin_ins = spin_ins
        self.data_blocks, self.touched = data_blocks, touched
        self.candidates, self.heads = candidates, sorted(candidates)

    def __reduce__(self):
        # A spawned worker opens its own decoder and starts with an empty cache.
        return SpinSearch, (self.img, self.data_blocks, self.touched, self.candidates)

    def __call__(self, first, step):
        spin_region, spin_cand = self.spin_region, self.candidates
        return [T for T in self.heads[first::step] if spin_region(T, spin_cand[T])]

    def spin_region(self, T, bes, quick_checked=False):
        """the spin wait region with head T (bes: the backward branches to T found by the scan) → dict, or None. A store whose value or address a pass changes is no part of a region:
        the paths through it are dropped and the region is found again without them (a poll that takes its item once the wait is over stores the new cursor there). When the paths
        through stores bring in a register that a pass changes, the region is looked for once more with every store ending its path, as before stores could be part of one.
        A lock sequence at T is one node of a poll that it heads (its own branches back to T stay inside it); when there is no such poll, T is the head of the sequence's own retry
        loop (a lock's wait for its holder, ld(a)xr; cbnz <the load>), found as plain instructions as before the lock rules"""
        # The decode cache serves one head's searches (up to ten over the same code). Kept for every head it held a detailed capstone instruction
        # for every word any search reached, gigabytes on a large main (Mario Kart World), and on a phone capstone ran out of memory (CS_ERR_MEM)
        hi = max(bes)
        if any(s < hi + 4 and T < e for s, e in self.data_blocks) or not quick_checked and not spin_quick(self.img, T, hi): return None
        self.decoded.clear()
        lk = spin_lock(self.spin_ins, T)
        for head in (True, False) if lk and lk[0] in ('acq', 'rel') else (True,):
            ban = set()
            used_store = []
            for _ in range(8):
                g = self.spin_region1(T, bes, ban, used_store, head)
                if not isinstance(g, set): break
                ban |= g
            old = self.spin_region1(T, bes, set(), None, head) if used_store else g   # the region without stores, which the search took before: the wider one only when it covers its back-edges
            g = g if isinstance(g, dict) and (not old or old['valid'] <= g['valid']) else old
            if g: break
        return g

    def spin_region1(self, T, bes, ban, stores, head):
        hi = max(bes)
        IMG, spin_touched = self.img, self.touched
        spin_ins = self.spin_ins
        nodes, back, bad, inner = {}, set(), set(), set()
        todo = [T]
        while todo:
            a = todo.pop()
            if a in nodes or a in bad: continue
            if a in ban: bad.add(a); continue
            rmw = spin_rmw(spin_ins, a) if a + 12 <= hi and struct.unpack_from('<I', IMG, a)[0] & 0x3FE00000 == 0x08400000 else None   # ldxr / ldaxr
            lk = None if rmw else spin_lock(spin_ins, a)
            if lk and a == T and (lk[0] == 'tst' or not head): lk = None   # the region's own test loop, or a lock sequence taken as plain instructions (spin_region)
            if rmw:
                n = {'kind': 'rmw', 'base': rmw[0], 'k': rmw[1], 'ins': rmw[3], 'uses': {rmw[0]}, 'defs': rmw[2], 'succ': [a + 16]}
            elif lk:
                n = {'kind': lk[0], 'base': lk[1], 'k': {'acq': 1, 'rel': -1, 'tst': 0}[lk[0]], 'ins': lk[2], 'pre': lk[3], 'uses': lk[5], 'defs': lk[6], 'succ': [a + 4 * lk[4]]}
            elif stores is not None and (st := spin_store(spin_ins(a))):
                stores[:] = [True]   # without a reachable store both searches are identical
                x = spin_ins(a); n = {'kind': 'stc', 'st': st, 'ins': [x], 'uses': {st[1]} | ({st[0]} - {None}), 'defs': set(), 'succ': [a + 4]}
            else:
                x = spin_ins(a); k = spin_kind(x)
                if k is None: bad.add(a); continue
                if k == 'br':
                    t = x.operands[-1].imm
                    succ = [t] if x.mnemonic == 'b' else [t, a + 4]
                else: succ = [a + 4]
                n = {'kind': k, 'ins': [x], 'succ': succ}
            pre = n.get('pre', 0)
            if any(a + 4 * (i - pre) in spin_touched for i in range(len(n['ins']))): bad.add(a); continue
            nodes[a] = n
            if n['kind'] == 'rmw': inner |= {a + 4, a + 8, a + 12}
            if n['kind'] in ('acq', 'rel', 'tst'): inner |= {a + 4 * (i - pre) for i in range(len(n['ins']))} - {a}
            for s in n['succ']:
                if s == T: back.add(a)
                elif T < s <= hi: todo.append(s)
        if not back or inner & set(nodes) or any(s in inner for n in nodes.values() for s in n['succ']): return None
        parents = {}
        for a, n in nodes.items():
            for dest in n['succ']:
                if dest != T: parents.setdefault(dest, []).append(a)
        def prune(ends):
            keep, todo = set(ends), list(ends)
            while todo:
                for a in parents.get(todo.pop(), ()):
                    if a not in keep: keep.add(a); todo.append(a)
            return keep
        R = prune(back)
        for a in R:
            if 'uses' not in nodes[a]: nodes[a]['uses'], nodes[a]['defs'] = spin_rw(nodes[a]['ins'][0])
        # every path from T to a back-edge: no inner cycle, and the exclusive adds on each address (a register between two writes to it) sum to 0
        bad_back, cnt = set(), [0, 0]
        def walk(a, onpath, ver, delta):
            cnt[1] += 1
            if cnt[1] > SPIN_STEPS: raise SpinNo
            n = nodes[a]
            if n['kind'] in ('rmw', 'acq', 'rel'):   # exclusive adds and lock / unlock pairs, each kind on its own
                key = (n['kind'] != 'rmw', n['base'], ver.get(n['base'], 0)); delta = dict(delta); delta[key] = delta.get(key, 0) + n['k']
                if n['kind'] != 'rmw' and not 0 <= delta[key] <= 1: raise SpinNo   # a release before its acquire or a second acquire: not a lock this pass takes once
            if n['defs']: ver = dict(ver); ver.update({r: ver.get(r, 0) + 1 for r in n['defs']})
            for s in n['succ']:
                if s == T:
                    cnt[0] += 1
                    if cnt[0] > SPIN_PATHS: raise SpinNo
                    if any(delta.values()): bad_back.add(a)
                elif s in R:
                    if s in onpath: raise SpinNo
                    walk(s, onpath | {s}, ver, delta)
        try: walk(T, {T}, {}, {})
        except SpinNo: return None
        valid = back - bad_back
        if not valid: return None
        R = prune(valid)
        # no state carried from one pass to the next: nothing live at T is written in R
        live, more = {a: set() for a in R}, True
        while more:
            more = False
            for a in sorted(R, reverse=True):
                n, out = nodes[a], set()
                for s in n['succ']:
                    if s == T: out |= live[T] if a in valid else set()
                    elif s in R: out |= live[s]
                new = n['uses'] | (out - n['defs'])
                if new != live[a]: live[a] = new; more = True
        defs = set().union(*(nodes[a]['defs'] for a in R))
        if any(nodes[a]['kind'] == 'stc' for a in R) and not any(nodes[a]['kind'] in ('rmw', 'acq', 'rel', 'tst') or nodes[a]['ins'][0].mnemonic.startswith('ld') for a in R): return None   # stores and nothing polled
        vary = {a for a in R if nodes[a]['kind'] == 'stc' and nodes[a]['uses'] & defs}   # a store's value and address must come from registers no pass writes
        if vary: return vary
        if sum(nodes[a]['kind'] == 'stc' for a in R) > SPIN_STORES: return None
        if live[T] & defs: return None
        return {'T': T, 'R': sorted(R), 'nodes': nodes, 'valid': valid}


def find_spin_regions(search, native, workers, progress):
    """spin_region for every candidate head that has one, in address order. Each job takes every nth head, so the slow stretches
    of code are spread across the workers. A region holds capstone objects, which can't be sent back from a worker, so the workers
    only say which heads have one and the regions are built again here."""
    spin_heads, spin_cand, spin_region = search.heads, search.candidates, search.spin_region
    if native:
        regions = []
        for i, (T, checked) in enumerate(native.spin_heads(spin_heads, spin_cand, SPIN_STOP)):
            if g := spin_region(T, spin_cand[T], quick_checked=checked): regions.append(g)
            if not i % 256: progress('spin', bisect.bisect_left(spin_heads, T), len(spin_heads))
        return regions
    step = min(8 * workers if workers > 1 else 64, len(spin_heads))   # one worker: 64 jobs only for finer progress lines (the regions are sorted below either way)
    heads = []
    for found in in_parallel(search, [(first, step) for first in range(step)], 'spin', workers=workers, progress=progress):
        heads += found
    return [spin_region(T, spin_cand[T]) for T in sorted(heads)]


def spin_rebranch(rw, ins, pc, tgt):
    """the direct branch ins re-encoded at pc with target tgt"""
    w = struct.unpack('<I', ins.bytes)[0]; off = tgt - pc
    if ins.mnemonic == 'b': return rw.bx(pc, tgt)
    if ins.mnemonic in ('tbz', 'tbnz'):
        assert -(1 << 15) <= off < (1 << 15) and off % 4 == 0, f'spin wait tbz out of range {pc:#x}'
        return (w & ~(0x3FFF << 5)) | (((off >> 2) & 0x3FFF) << 5)
    assert -(1 << 20) <= off < (1 << 20) and off % 4 == 0, f'spin wait branch out of range {pc:#x}'
    return (w & ~(0x7FFFF << 5)) | (((off >> 2) & 0x7FFFF) << 5)


def spin_emit(rw, g):
    T, R, nodes, valid = g['T'], g['R'], g['nodes'], g['valid']
    rw.use_area(T)
    patch, PATCH_BASE = rw.patch, rw.patch_base
    emit, here, BX = rw.emit, rw.here, rw.bx
    cpy, fixes, tramp = {}, [], {}
    for i, a in enumerate(R):
        n = nodes[a]; cpy[a] = here(); x = n['ins'][0]
        if n['kind'] == 'rmw':
            for y in n['ins'][:3]: emit(struct.unpack('<I', y.bytes)[0])
            fixes.append((len(patch), n['ins'][3], a)); emit(0)         # retry: the copy's exclusive load
        elif n['kind'] in ('acq', 'rel'):   # copied as they are: their branches stay inside the sequence
            cpy[a] = here() + 4 * n['pre']
            for y in n['ins']: emit(struct.unpack('<I', y.bytes)[0])
        elif n['kind'] == 'tst':   # its branch back goes to the original loop, which passes its own spin gate when it is a spin wait itself
            for y in n['ins'][:2]: emit(struct.unpack('<I', y.bytes)[0])
            fixes.append((len(patch), n['ins'][2], ('orig', a))); emit(0)
        elif n['kind'] == 'pc':
            rd, tgt = num(spin_norm(x.reg_name(x.operands[0].reg))), x.operands[1].imm
            emit(ADRP(rd, here(), tgt))
            if x.mnemonic == 'adr': emit(ADDI(rd, rd, tgt & 0xFFF))
        elif n['kind'] == 'br': fixes.append((len(patch), x, None)); emit(0)
        else: emit(struct.unpack('<I', x.bytes)[0])
        if not (n['kind'] == 'br' and x.mnemonic == 'b'):
            ft = a + 4 * (len(n['ins']) - n.get('pre', 0))
            if not (i + 1 < len(R) and R[i + 1] == ft): fixes.append((len(patch), None, ft)); emit(0)   # the next instruction is not the next one copied
    pause = here()
    emit(STP_PRE(29, 30, 31, -16)); emit_gate_call(rw); emit(BLR(30)); ret = here(); emit(LDP_POST(29, 30, 31, 16))
    rw.gates.append((ret, 'spin', 0, T)); emit(BX(here(), cpy[T]))
    def out(t):   # an exit taken by a conditional branch: through a b next to the copy
        if t not in tramp: tramp[t] = here(); emit(BX(here(), t))
        return tramp[t]
    for idx, x, info in fixes:
        pc = PATCH_BASE + idx
        if x is None: w = BX(pc, cpy.get(info, info))
        elif isinstance(info, tuple): w = spin_rebranch(rw, x, pc, out(info[1]))
        elif info is not None: w = spin_rebranch(rw, x, pc, cpy[info])
        else:
            t, cond = x.operands[-1].imm, x.mnemonic != 'b'
            d = pause if t == T and x.address in valid else cpy[t] if t in cpy and t != T else out(t) if cond else t
            w = spin_rebranch(rw, x, pc, d)
        struct.pack_into('<I', patch, idx, w)
    for b in sorted(valid):   # the original back-edges enter the copy
        x = nodes[b]['ins'][0]
        if x.mnemonic == 'b': rw.put_branch(b, cpy[T])
        else: st = here(); emit(spin_rebranch(rw, x, here(), cpy[T])); emit(BX(here(), b + 4)); rw.put_branch(b, st)
    rw.stat('spin')


def patch_spins(rw):
    IMG, ORIG_TEXT, NAME = rw.img, rw.orig_text, rw.name
    kinds, windows, FLAG_STORES = rw.kinds, rw.windows, rw.flag_stores
    spin_touched = set(kinds) | rw.done | {o for off, oid, ow, why in rw.obs for o in (off,)} | {o for off, ob, nb, why in rw.cuts for o in range(off, off + len(ob) // 2, 4)}
    search = SpinSearch(IMG, rw.data_blocks, spin_touched, rw.spin_cand, rw.md)
    rw.progress('spin')
    spin_regions = find_spin_regions(search, rw.native, rw.workers, rw.progress)   # all found on the unchanged image first: emitting patches back-edges
    spin_sites = [(g['T'], sorted(g['valid']), sum(len(g['nodes'][a]['ins']) for a in g['R'])) for g in spin_regions]
    for g in spin_regions: spin_emit(rw, g)
    # A flag store (flag_store_sites) runs in the patch area with a dmb ish after it
    _copied = {a for g in spin_regions for a in g['R']}
    _left = [o for o in FLAG_STORES if IMG[o:o + 4] != ORIG_TEXT[o:o + 4] or o in kinds or o in _copied or any(seg[0].address <= o < seg[-1].address + 4 for seg in windows)]
    for o in sorted(set(FLAG_STORES) - set(_left)):
        rw.use_area(o); at = rw.here(); rw.emit(struct.unpack_from('<I', IMG, o)[0]); rw.emit(0xD5033BBF); rw.emit(rw.bx(rw.here(), o + 4)); rw.put_branch(o, at); rw.stat('flag_store_ordered')
    if _left: print(f'{NAME}: no barrier after {len(_left)} flag stores, another rewrite is there: ' + ', '.join(hex(o) for o in _left))
    if os.environ.get('DM_SPIN_LIST'):
        for T, bes, n in spin_sites: print(f'{NAME} spin wait {T:#x} ({n} instructions), back-edges ' + ' '.join(f'{b:#x}' for b in bes))

    rw.spin_regions, rw.spin_sites = spin_regions, spin_sites   # changed words and sites.tsv
