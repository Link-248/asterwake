"""Relocate an exclusive reservation and its retries as a unit."""
import re
import struct

from nso_asm import ADRP, B, LDP, LDRX, NOP, STP, STRX
from rewrite_x18 import has18, num, pick, regs_in, subst


# ---- Exclusive windows ----
EXCL_LD = ('ldxr', 'ldaxr', 'ldxp', 'ldaxp', 'ldxrb', 'ldaxrb', 'ldxrh', 'ldaxrh')
EXCL_ST = ('stxr', 'stlxr', 'stxp', 'stlxp', 'stxrb', 'stlxrb', 'stxrh', 'stlxrh')


def find_windows(insl):
    out = []
    for i, ins in enumerate(insl):
        if ins.mnemonic not in EXCL_LD: continue
        j = i
        limit = min(len(insl), i + 16)
        while j < limit and insl[j].mnemonic not in EXCL_ST: j += 1
        if j == limit: continue
        # Another exclusive load before the store: this one has no store of its own (a retry block, see retry_block); spanning both would merge two sequences
        # (Tears of the Kingdom main+0x5a4674: ldxr w18; cmp; b.eq <stxr of 0x5a427c>; ...; 0x5a469c: ldxr w13; and; stxr; cbnz, a loop other code branches to)
        if any(x.mnemonic in EXCL_LD for x in insl[i + 1:j]): continue
        if j + 1 < len(insl) and insl[j + 1].mnemonic in ('cbz', 'cbnz'): j += 1
        seg = insl[i:j + 1]
        if any(has18(x) for x in seg): out.append(seg)
    return out

def window_adrp(x, S, pc):
    """An adrp inside a window, copied to pc: the same page from the copy's address (x18 as its stand-in S). Pikmin 4 1.1.1 main+0x43da140 (Unreal Engine 4.26.2): ldaxr x9,[x9]; cmp; b.ne;
    adrp x10 + add x10 (the same address again for the store); mov x18,x26; stlxr w9,x8,[x10]; …; cbnz w9"""
    rd = num(x.reg_name(x.operands[0].reg))
    return ADRP(S if rd == 18 else rd, pc, x.operands[1].imm)

def check_window_branches(seg):
    """For windows with a B, reject exits that carry a reservation through a stub's store."""
    if not any(x.mnemonic == 'b' for x in seg): return
    assert all(b.address == a.address + 4 for a, b in zip(seg, seg[1:])), f'noncontiguous window {seg[0].address:x}'
    by_addr = {x.address: x for x in seg}
    pending, seen = [(seg[0].address, False)], set()
    while pending:
        addr, live = pending.pop()
        if addr not in by_addr:
            assert not live, f'branch leaves window with live reservation {addr:x}'
            continue
        if (addr, live) in seen: continue
        seen.add((addr, live))
        x = by_addr[addr]; m = x.mnemonic
        if m in EXCL_LD: live = True
        elif m in EXCL_ST or m == 'clrex': live = False
        if m == 'b':
            tgt = x.operands[-1].imm
            pending.append((tgt, live))
        elif m in ('cbz', 'cbnz', 'tbz', 'tbnz') or m.startswith('b.'):
            pending.extend(((x.operands[-1].imm, live), (addr + 4, live)))
        else: pending.append((addr + 4, live))

def site_window(rw, seg):
    check_window_branches(seg)
    used = set()
    for x in seg: used |= regs_in(x)
    S, T = pick(used)
    lo, hi = seg[0].address, seg[-1].address + 4
    start = rw.here()
    rw.emit(STP(S, T, 31, -16)); rw.emit_tp(T); rw.emit_slot_addr(T, S, 'K18'); rw.emit(LDRX(S, T))
    copy0 = rw.here(); n = len(seg)
    # Exit stubs: the first stub right after the window must be the fall-through one (after the last window instruction, hi); targets of branches leaving the window come after it.
    # Previously the fall-through stub came last: as soon as a window contains a conditional branch out (e.g. ldxr; cmp; b.ne out; stxr; cbnz), a successful stxr fell into the
    # first branch-out stub, i.e. took the "compare not equal" path (SMBW main 0x81c40: the enqueue retried forever, the tail index filled up without storing a single task, and the job system hung). D2R's windows had no branch out, so it never hit this.
    exits = copy0 + 4 * n + 16
    ex_targets = []; words = []
    for k, x in enumerate(seg):
        w = struct.unpack('<I', x.bytes)[0]
        if has18(x): w = subst(rw, x, S)
        m = x.mnemonic
        if m in ('b', 'cbz', 'cbnz', 'tbz', 'tbnz') or m.startswith('b.'):
            tgt = x.operands[-1].imm
            if lo <= tgt < hi: newt = copy0 + (tgt - lo)
            else: ex_targets.append(tgt); newt = exits + 16 * (len(ex_targets) - 1)
            pc = copy0 + 4 * k; off = (newt - pc) >> 2
            if m == 'b': w = B(pc, newt)
            elif m in ('tbz', 'tbnz'): w = (w & 0xFFF8001F) | ((off & 0x3FFF) << 5)
            else: w = (w & 0xFF00001F) | ((off & 0x7FFFF) << 5)
            dd = rw.dis(w, pc); assert dd.operands[-1].imm == newt and dd.mnemonic == m
        elif m == 'adrp': w = window_adrp(x, S, copy0 + 4 * k)
        else:
            assert m not in ('adr', 'adrp', 'b', 'bl', 'br', 'blr', 'ret') and not (m == 'ldr' and '[' not in x.op_str), hex(x.address)
        words.append(w)
    for w in words: rw.emit(w)
    for t in [hi] + ex_targets:   # fall-through first
        rw.emit(STRX(S, T)); rw.emit(LDP(S, T, 31, -16)); rw.emit(rw.bx(rw.here(), t)); rw.emit(NOP)
    return start, lo, hi

def is_branch(x): return x.mnemonic in ('b', 'bl', 'cbz', 'cbnz', 'tbz', 'tbnz') or x.mnemonic.startswith('b.')

def stores_first(tail):
    """Whether code that enters a window at tail[0] can reach its store-exclusive, and so has to bring a reservation"""
    at = {y.address: y for y in tail}; pending, seen = [tail[0].address], set()
    while pending:
        a = pending.pop()
        if a in seen or a not in at: continue
        seen.add(a); m = at[a].mnemonic
        if m in EXCL_ST: return True
        if m in EXCL_LD or m == 'clrex': continue
        if is_branch(at[a]): pending.append(at[a].operands[-1].imm)
        if m != 'b': pending.append(a + 4)
    return False

def retry_block(insl, k, tail):
    """The branch insl[k] lands in the middle of a window, at tail[0], on the way to its store-exclusive. Accepted only when it ends an out-of-line retry block: an exclusive load,
    then instructions that may leave for elsewhere, then this branch. Tears of the Kingdom main+0x18598: ldxr w17,[x10]; cmp w15,w17; b.eq 0x181fc,
    where 0x181fc is the stxr w17,w18,[x10] of the window 0x181ec..0x18200, whose failed stxr branches back to 0x18598 (same shape at 0x185e8 → 0x18244). A compiler that
    finds no place beside the block writes b.ne <out>; b <the store> instead. Returns the block, or None"""
    for p in range(k - 1, max(-1, k - 8), -1):
        q = insl[p]
        if q.address != insl[k].address - 4 * (k - p): return None
        if q.mnemonic in EXCL_LD: return insl[p:k + 1]
        if q.mnemonic in ('b', 'bl', 'br', 'blr', 'ret', 'clrex') or q.mnemonic in EXCL_ST: return None
    return None

def not_copyable(seg):
    """The first instruction of seg that does something else in the copy of site_retry_window: it reads beside the program counter, moves sp (the copy keeps two registers below
    it) or is a site of its own (a thread register's read, a system call)"""
    for x in seg:
        if x.mnemonic in ('mrs', 'msr', 'svc', 'adr') or x.mnemonic in ('ldr', 'ldrsw', 'prfm') and '[' not in x.op_str: return x
        if re.match(r'w?sp\b', x.op_str) or re.search(r'\[sp\], |\[sp, [^]]*\]!', x.op_str): return x
    return None

def entries_into_windows(insl, ws, done, retries, newly_accepted):
    """Finds the branches of a function that land in the middle of a window of ws, whose words are only valid as one copy. Two forms get a copy of their own (site_retry_window), which goes
    to retries: a retry block that goes on to the window's store (retry_block; one with a branch of its own is newly accepted and held to more), and a way in that never reaches the store, such as another loop's failed compare that shares the
    clrex. Any other stops the rewrite. → the addresses inside retry blocks, where no branch may land either"""
    inwin = {x.address for wseg in ws for x in wseg}; heads = {wseg[0].address for wseg in ws}
    rmid, entered = set(), set()
    for k, x in enumerate(insl):
        if not is_branch(x): continue
        t = x.operands[-1].imm
        if t not in inwin or t in heads: continue
        wseg = next(w for w in ws if any(y.address == t for y in w))
        if x.mnemonic != 'bl' and any(y.address == x.address for y in wseg):
            newly_accepted.add(wseg[0].address)
            continue
        tail = [y for y in wseg if y.address >= t]; block = None
        if x.mnemonic != 'bl':
            if not stores_first(tail):
                if t in entered: continue
                entered.add(t)
            else: block = retry_block(insl, k, tail)
        if x.mnemonic == 'bl' or t not in entered and not block:
            def text(seg): return '; '.join(f'{y.address:x} {y.mnemonic} {y.op_str}'.rstrip() for y in seg)
            raise AssertionError(f'branch into window {x.address:x} (from {text(insl[max(0, k - 7):k + 1])} into {text(wseg)})')
        inside = {y.address for y in tail}
        if block:
            assert not any(y.address in done for y in block), f'retry block overlaps a window {block[0].address:x}'
            inside |= {y.address for y in block}
        if not block or any(y.mnemonic == 'b' for y in block + tail) or tail[0].mnemonic not in EXCL_ST or any(is_branch(y) for y in block[:-1]):
            bad = not_copyable((block or []) + tail)
            assert not bad, f'way into window {t:x} cannot be copied: {bad.address:x} {bad.mnemonic} {bad.op_str}'
            if block: newly_accepted |= {block[0].address, wseg[0].address}
        for y in tail:
            if is_branch(y):
                dest = y.operands[-1].imm
                assert dest not in inwin or dest in heads or dest in inside, f'retry copy branches into window {y.address:x}'
        end = (tail, wseg[-1].address + 4)
        if block:
            retries.append([(block, x.address + 4), end])
            done |= {y.address for y in block}; rmid |= {y.address for y in block[1:]}
        else: retries.append([end])
    for x in insl if rmid else ():
        if is_branch(x): assert x.operands[-1].imm not in rmid, f'branch into retry block {x.address:x}'
    return rmid

def site_retry_window(rw, parts):
    """A retry block (see retry_block) gets a patch copy of its own: it cannot jump into the window's copy, because the x18 stand-in would have to be loaded
    between its exclusive load and the store. parts = [(retry block, its fall-through), (window from the store on, the window's fall-through)] are copied one
    after the other under one prologue, each followed by its fall-through stub; branches to any copied instruction (between the parts, and the failed store's
    branch back to the retry block's head) stay inside the copy, every other target leaves through an exit stub as in site_window"""
    used = set()
    for seg, _ in parts:
        for x in seg: used |= regs_in(x)
    S, T = pick(used)
    start = rw.here()
    rw.emit(STP(S, T, 31, -16)); rw.emit_tp(T); rw.emit_slot_addr(T, S, 'K18'); rw.emit(LDRX(S, T))
    pos, at = {}, rw.here()
    for seg, _ in parts:
        for x in seg: pos[x.address] = at; at += 4
        at += 16
    exits, ex_targets = at, []
    for seg, ft in parts:
        for x in seg:
            w = struct.unpack('<I', x.bytes)[0]
            if has18(x): w = subst(rw, x, S)
            m, pc = x.mnemonic, rw.here()
            if m in ('b', 'cbz', 'cbnz', 'tbz', 'tbnz') or m.startswith('b.'):
                tgt = x.operands[-1].imm
                if tgt not in pos and tgt not in ex_targets: ex_targets.append(tgt)
                newt = pos[tgt] if tgt in pos else exits + 16 * ex_targets.index(tgt)
                off = (newt - pc) >> 2
                if m == 'b': w = B(pc, newt)
                elif m in ('tbz', 'tbnz'): w = (w & 0xFFF8001F) | ((off & 0x3FFF) << 5)
                else: w = (w & 0xFF00001F) | ((off & 0x7FFFF) << 5)
                dd = rw.dis(w, pc); assert dd.operands[-1].imm == newt and dd.mnemonic == m
            elif m == 'adrp': w = window_adrp(x, S, pc)
            else:
                assert m not in ('adr', 'adrp', 'b', 'bl', 'br', 'blr', 'ret') and not (m == 'ldr' and '[' not in x.op_str), hex(x.address)
            rw.emit(w)
        rw.emit(STRX(S, T)); rw.emit(LDP(S, T, 31, -16)); rw.emit(rw.bx(rw.here(), ft)); rw.emit(NOP)
    for t in ex_targets:
        rw.emit(STRX(S, T)); rw.emit(LDP(S, T, 31, -16)); rw.emit(rw.bx(rw.here(), t)); rw.emit(NOP)
    return start
