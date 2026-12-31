"""Guest x18 in K18, including stack, conditional, atomic pair and indirect branch sites."""
import re
import struct
from itertools import combinations

from nso_asm import *


def regset(ins):
    r, w = ins.regs_access()
    return {ins.reg_name(x) for x in r}, {ins.reg_name(x) for x in w}


def num(name):
    m = re.fullmatch(r'[xw](\d+)', name or ''); return int(m.group(1)) if m else None


def written_w(p):
    """The general-purpose registers p writes, as wN names, since a write of wN or xN changes the same register. Capstone's reg_name calls x30 lr and x29 fp; s0, d0, q0 and the like are not w0.
    Capstone lists a compare's first operand as written too, so a caller that only wants real writes leaves compares out"""
    names = ({'lr': 'x30', 'fp': 'x29'}.get(n, n) for n in map(p.reg_name, p.regs_access()[1]))
    return {f'w{num(n)}' for n in names if num(n) is not None}


def writes_reg(p, reg):
    """Whether p changes the general-purpose register reg (xN or wN): a write of wN clears the upper half of xN too, and a compare only sets the flags"""
    return p.mnemonic not in ('cmp', 'cmn', 'tst') and 'w' + reg[1:] in written_w(p)


def has18(ins): return re.search(r'\b[xw]18\b', ins.op_str) is not None


def regs_in(ins):
    s = {int(n) for n in re.findall(r'\b[xw](\d+)\b', ins.op_str)}
    try:
        rd, wr = regset(ins); s |= {num(n) for n in rd | wr} - {None}
    except Exception: pass
    return s


def pick(avoid, n=2):
    out = [r for r in range(16) if r not in avoid and r != 18][:n]; assert len(out) == n; return out

def subst(rw, ins, S):
    """x18/w18 → xS/wS: only the 4 register field positions are changed, verified against the disassembly text."""
    w = struct.unpack('<I', ins.bytes)[0]
    want = re.sub(r'\b([xw])18\b', lambda m: f'{m.group(1)}{S}', ins.op_str)
    pos = [p for p in (0, 5, 10, 16) if (w >> p) & 31 == 18]
    for k in range(len(pos), 0, -1):
        for c in combinations(pos, k):
            nw = w
            for p in c: nw = (nw & ~(31 << p)) | (S << p)
            try: dd = rw.dis(nw, ins.address)
            except AssertionError: continue
            if dd.mnemonic == ins.mnemonic and dd.op_str == want: return nw
    raise RuntimeError(f'subst fail {ins.address:x} {ins.mnemonic} {ins.op_str}')

# ---- Rewrite blocks of each kind ----


def sp_delta(ins):
    """The amount an instruction writes back to sp (pre-index [sp, #i]! / post-index [sp], #i); returns 0 if sp is not written back."""
    # Capstone can print a negative post-index as an unsigned hex word. The operand is signed.
    if '[sp, #' in ins.op_str and ins.op_str.endswith('!'): return ins.operands[-1].mem.disp
    if '[sp], #' in ins.op_str: return ins.operands[-1].imm
    assert not re.match(r'(sp|wsp),', ins.op_str), f'writes sp: {ins.address:x} {ins.op_str}'
    return 0


def site_auth_stack(rw, ins, S, T, dlt):
    """LDRAA/B authenticates its base on writeback. Keep the whole load, then address the saved pair through T."""
    start = rw.here()
    save = -32 if dlt in (-8, -16) else -16
    rw.emit(STP(S, T, 31, save)); rw.emit_tp(T); rw.emit_slot_addr(T, S, 'K18')
    rw.emit(subst(rw, ins, S)); rw.emit(STRX(S, T))
    # The signed, scaled displacement ranges from -4096 to +4088.
    if dlt == -4096: rw.emit(ADDI(T, 31, 1, 1))
    else: rw.emit((SUBI if dlt > 0 else ADDI)(T, 31, abs(dlt)))
    rw.emit(LDP(S, T, T, save)); rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start


def stack_words(ins, w, S, T, disp):
    """Keep the scratch pair clear of the access and within the suspended context's 32-byte scan below sp."""
    if -32 < disp < -16:
        pair = ins.mnemonic in ('ldp', 'stp', 'ldnp', 'stnp', 'ldpsw')
        width = (8 << (w >> 31)) if pair else (1 << (w >> 30))
        if disp + width > -16:
            # The access straddles sp-16. Push the pair below it and rebase the offset by the same amount.
            shift, mask, scale = (15, 127, width // 2) if pair else (12, 511, 1)
            w = (w & ~(mask << shift)) | (((disp + 48) // scale) << shift)
            return STP_PRE(S, T, 31, -48), w, LDP_POST(S, T, 31, 48)
    save = -32 if -16 <= disp < 0 else -16
    return STP(S, T, 31, save), w, LDP(S, T, 31, save)


def site_stack(rw, ins, S, T, dlt):
    """Keep guest writeback outside the scratch save and restore. A pop can put the save beyond LDP's signed, scaled offset.
    A pre-indexed push reserves its frame first. Otherwise keep the access relative to the old sp and apply writeback last.
    Here sp is the base and x18 is data only, so a load needs no old K18 and a store needs no K18 update."""
    w = subst(rw, ins, S)
    pre = ins.op_str.endswith('!')
    push = pre and dlt < 0 and dlt % 16 == 0
    disp = dlt if pre and not push else 0
    if ins.mnemonic in ('stp', 'ldp', 'ldpsw'):
        w = (w & ~(3 << 23)) | (2 << 23)   # offset pair
        if not disp: w &= ~(127 << 15)
    else:
        assert w & 0x3F200400 == 0x38000400, f'sp writeback {ins.address:x} {ins.mnemonic} {ins.op_str}'
        w &= ~(3 << 10)                     # unscaled single
        if not disp: w &= ~(511 << 12)
    save, w, restore = stack_words(ins, w, S, T, disp)
    load = ins.mnemonic.startswith('ld')
    adjust = (ADDI if dlt > 0 else SUBI)(31, 31, abs(dlt))
    start = rw.here()
    if push: rw.emit(adjust)
    rw.emit(save); rw.emit_tp(T); rw.emit_slot_addr(T, S, 'K18')
    if not load: rw.emit(LDRX(S, T))
    rw.emit(w)
    if load: rw.emit(STRX(S, T))
    rw.emit(restore)
    if not push: rw.emit(adjust)
    rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start


def site_plain(rw, ins):
    S, T = pick(regs_in(ins))
    dlt = sp_delta(ins)
    if dlt:
        if ins.mnemonic in ('ldraa', 'ldrab'): return site_auth_stack(rw, ins, S, T, dlt)
        return site_stack(rw, ins, S, T, dlt)
    disp = ins.operands[-1].mem.disp if '[sp, #' in ins.op_str else 0
    save, w, restore = stack_words(ins, subst(rw, ins, S), S, T, disp)
    start = rw.here()
    rw.emit(save); rw.emit_tp(T); rw.emit_slot_addr(T, S, 'K18'); rw.emit(LDRX(S, T))
    rw.emit(w)
    rw.emit(STRX(S, T))                 # Always write back: capstone can miss reporting a write (the adds w18 instance)
    rw.emit(restore); rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start

def select_x18(ins):
    """A CSEL with one guest x18 source and a normal register destination."""
    word = struct.unpack('<I', ins.bytes)[0]
    rd, rn, rm, cond = word & 31, (word >> 5) & 31, (word >> 16) & 31, (word >> 12) & 15
    if word & 0x7FE00C00 != 0x1A800000 or rd in (18, 31) or (rn == 18) == (rm == 18) or cond >= 14: return None
    return rd, (rm if rn == 18 else rn), (cond ^ (rn == 18)), bool(word >> 31)


# Only these instructions can carry a proof of a dead register across them. The first operand of a writer is a full xN/wN definition unless the instruction
# also reads it (including as an address register). A wN definition zeros the high half of xN. Stores, compares and NOP can never end a register's lifetime.
SELECT_WRITES = set('adr adrp add adds and ands asr bic csel eor ldr ldrb ldrh ldrsb ldrsh ldrsw ldur lsl lsr mov movn movz mul orn orr sbfx sub subs ubfx'.split())
SELECT_READS = {'cmp', 'cmn', 'tst', 'nop', 'str', 'strb', 'strh', 'stur', 'sturb', 'sturh'}


def select_scratch(at, by_address, function_end, rd):
    """One dead AAPCS64 temporary for a select, or None. The old value must be overwritten before a read on every path, or reach a normal return
    inside the same unwind function. Keep x0–x8, callee-saved registers and LR out of the search. Calls, unknown instructions, outgoing branches and
    an exhausted search budget give no proof."""
    budget = 64

    def dead_after(pc, pending):
        nonlocal budget
        if not pending or budget == 0 or pc >= function_end or (ins := by_address.get(pc)) is None: return set()
        budget -= 1
        m = ins.mnemonic
        if m == 'ret' and not ins.op_str: return pending
        if m == 'b': return dead_after(ins.operands[-1].imm, pending)
        if m.startswith('b.') or m in ('cbz', 'cbnz', 'tbz', 'tbnz'):
            pending = pending - regs_in(ins)
            return dead_after(pc + 4, pending) & dead_after(ins.operands[-1].imm, pending)
        if m not in SELECT_WRITES and m not in SELECT_READS: return set()
        dead = set()
        if m in SELECT_WRITES and not ins.writeback:
            dst, _, sources = ins.op_str.partition(',')
            dst_n = num(dst)
            if dst_n in pending:
                reads, _ = regset(ins)
                if not any(num(name) == dst_n for name in reads | set(re.findall(r'\b[xw]\d+\b', sources))):
                    dead.add(dst_n)
        return dead | dead_after(pc + 4, pending - regs_in(ins))

    return min(dead_after(at + 4, set(range(9, 18)) - {rd}), default=None)


def site_select(rw, ins, args, temp):
    """Split CSEL on its original flags. Only the arm selecting x18 needs the key page. In that arm the destination's old value is dead,
    so the destination and one dead temporary can load K18 without touching the guest stack."""
    rd, other, other_cond, wide = args
    start, skip = rw.here(), len(rw.patch)
    rw.emit(NOP)  # filled with the conditional branch once the other arm's address is known
    rw.emit_tp(temp); rw.emit_slot_addr(temp, rd, 'K18')  # the thread slot base as every other site reads it (tpidrro_el0 is 0 on Android)
    rw.emit(LDRX(rd, temp) if wide else 0xB9400000 | (temp << 5) | rd)  # ldr wD,[xT] zero-extends the result
    rw.emit(rw.bx(rw.here(), ins.address + 4))
    struct.pack_into('<I', rw.patch, skip, BEQ(start, rw.here()) | other_cond)
    if not wide or rd != other: rw.emit(MOVX(rd, other) if wide else MOVX(rd, other) & 0x7FFFFFFF)
    rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start


def site_sp(rw, ins):
    """Destination is sp and a source is x18 (Engage's alloca: mov x18, sp; sub x18, x18, x0; mov sp, x18). site_plain saves its scratch relative to the old sp and would restore it relative to the new one:
    copy the old sp into T first, and after the instruction restore S / T relative to T (without writeback, ldp may use the base register as a destination). x18 is not written, so the slot is not written back"""
    S, T = pick(regs_in(ins))
    start = rw.here()
    rw.emit(STP(S, T, 31, -16)); rw.emit_tp(T); rw.emit_slot_addr(T, S, 'K18'); rw.emit(LDRX(S, T))
    rw.emit(ADDI(T, 31, 0))             # mov T, sp (in add immediate, 31 is sp)
    rw.emit(subst(rw, ins, S))
    rw.emit(LDP(S, T, T, -16)); rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start

def casp_pair18(ins):
    """Whether ins is a compare and swap of a register pair (casp, caspa, caspl, caspal; x or w) whose compare pair (Rs) or new-value pair (Rt) is x18, x19"""
    w = struct.unpack('<I', ins.bytes)[0]
    return w & 0xBFA07C00 == 0x08207C00 and 18 in ((w >> 16) & 31, w & 31)

def site_casp(rw, ins):
    """A compare and swap whose pair is x18, x19. A pair is an even register and the next one, so subst cannot rename x18 alone (xS, x19 is no pair): the pair moves to a free even
    pair P, P + 1, P loaded from the slot K18 and P + 1 copied from x19. The instruction writes the compare pair with the memory's old value, so after it P goes back to the slot and
    P + 1 to x19; a new-value pair is only read. The memory access is still the one instruction, so it stays atomic. P, P + 1 and T (the slot's address) are saved below sp as in
    site_plain (casp has no writeback: sp does not move). Sonic Frontiers Definitive Edition main+0x19ce5c4: caspal x18, x19, x4, x5, [x16]"""
    w = struct.unpack('<I', ins.bytes)[0]
    rs, rn, rt = (w >> 16) & 31, (w >> 5) & 31, w & 31
    assert rn != 18, f'casp with x18 as its base and in a pair {ins.address:x} {ins.op_str}'
    used = regs_in(ins) | {18, 19}
    P = next(r for r in range(0, 16, 2) if not {r, r + 1} & used)
    T = next(r for r in range(16) if r not in used | {P, P + 1})
    nw = w
    if rs == 18: nw = (nw & ~(31 << 16)) | (P << 16)
    if rt == 18: nw = (nw & ~31) | P
    want = re.sub(r'\b([xw])(18|19)\b', lambda m: f'{m.group(1)}{P + (m.group(2) == "19")}', ins.op_str)
    dd = rw.dis(nw, ins.address)
    if (dd.mnemonic, dd.op_str) != (ins.mnemonic, want): raise RuntimeError(f'casp subst fail {ins.address:x} {ins.mnemonic} {ins.op_str}: {dd.mnemonic} {dd.op_str}')
    start = rw.here()
    rw.emit(STP(P, P + 1, 31, -16)); rw.emit(STUR(T, 31, -24))
    rw.emit_tp(T); rw.emit_slot_addr(T, P, 'K18'); rw.emit(LDRX(P, T)); rw.emit(MOVX(P + 1, 19))
    rw.emit(nw)
    if rs == 18: rw.emit(STRX(P, T)); rw.emit(MOVX(19, P + 1))
    rw.emit(LDUR(T, 31, -24)); rw.emit(LDP(P, P + 1, 31, -16)); rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start

def site_sp_align(rw, ins, n):
    """sub sp, sp, xN (no shift): Horizon leaves stack alignment checking off for user code, Apple's kernel does not, so an sp that is not 16-byte aligned faults (SIGBUS) at the next sp-based access.
    Paper Mario: The Thousand-Year Door's script call bridges (main+0x17c140 and five more beside it, hand-written) reserve the callee's stack arguments as their sizes add up (4 for one int)
    and give the area back with add sp, sp, xN: the callee's first stp faulted. xN is rounded up to 16 first, which the add then gives back too. Compiled code keeps such sizes 16-aligned, so
    there it changes nothing; of the 22 games' modules on hand only Paper Mario's main has the form"""
    start = rw.here()
    rw.emit(ADDI(n, n, 15)); rw.emit(0x927CEC00 | n << 5 | n)   # add xN, xN, #15; and xN, xN, #~15
    rw.emit(struct.unpack('<I', ins.bytes)[0]); rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start

def site_cond(rw, ins):
    w = struct.unpack('<I', ins.bytes)[0]
    S, T = pick(regs_in(ins))
    tgt = ins.operands[-1].imm
    start = rw.here()
    rw.emit(STP(S, T, 31, -16)); rw.emit_tp(T); rw.emit_slot_addr(T, S, 'K18'); rw.emit(LDRX(S, T))
    m = ins.mnemonic
    taken = rw.here() + 4 * 3
    off = (taken - rw.here()) >> 2
    nw = ((w & 0xFF000000) | ((off & 0x7FFFF) << 5) | S) if m in ('cbz', 'cbnz') else ((w & 0xFFF80000) | ((off & 0x3FFF) << 5) | S)
    pc = rw.here(); rw.emit(nw)
    dd = rw.dis(nw, pc); assert dd.mnemonic == m and dd.operands[-1].imm == taken
    rw.emit(LDP(S, T, 31, -16)); rw.emit(rw.bx(rw.here(), ins.address + 4))
    assert rw.here() == taken
    rw.emit(LDP(S, T, 31, -16)); rw.emit(rw.bx(rw.here(), tgt))
    return start

def site_pcrel(rw, ins):
    tgt = ins.operands[1].imm
    S, T = pick(set())
    start = rw.here()
    rw.emit(STP(S, T, 31, -16)); rw.emit_tp(T); rw.emit_slot_addr(T, S, 'K18')   # S first serves as a temporary for the key page offset; the next instruction then loads the target value
    pc = rw.here(); rw.emit(ADRP(S, pc, tgt))
    if ins.mnemonic == 'adr': rw.emit(ADDI(S, S, tgt & 0xFFF))
    rw.emit(STRX(S, T))
    rw.emit(LDP(S, T, 31, -16)); rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start

def site_br(rw, ins, base, count):
    """Jump table br x18: target = base + 4i. Stash x16 in the red zone → equally spaced landing pads → restore x16 → original target."""
    emit, here, BX = rw.emit, rw.here, rw.bx
    start = here()
    emit(STUR(16, 31, -16)); emit(STUR(17, 31, -24))   # x16 / x17 are temporary registers that can stay live within a function; save them to the red zone before borrowing
    rw.emit_tp(16); rw.emit_slot_addr(16, 17, 'K18'); emit(LDRX(16, 16)); emit(LDUR(17, 31, -24))
    padbase = start + 4 * 24
    delta = padbase - base
    op = ADDI if delta >= 0 else SUBI; dl = abs(delta)
    ops = []; hi, lo = dl >> 12, dl & 0xFFF
    while hi: h = min(hi, 0xFFF); ops.append(op(16, 16, h, 1)); hi -= h
    if lo: ops.append(op(16, 16, lo, 0))
    assert len(ops) <= 12
    for o in ops: emit(o)
    emit(BR(16))
    while here() < padbase: emit(NOP)
    tails = padbase + 4 * count
    for i in range(count): emit(BX(here(), tails + 8 * i))
    for i in range(count):
        emit(0xF85F0000 | (31 << 5) | 16)      # ldur x16,[sp,#-16]
        emit(BX(here(), base + 4 * i))
    return start

def site_br_tab(rw, ins, targets):
    """Offset-table br x18 (ldrsw x18,[xB,x18,lsl #2]; add x18,x18,xB): target = table base + signed entry; the table is constant, so all targets are read at rewrite time.
    x16 = guest x18, compared with each target in turn (adrp + add put the target address in x17); on a match restore x16 / x17 and jump to the original target; no match → brk (the original bounds check already stops out-of-range indices)"""
    emit, here, BX = rw.emit, rw.here, rw.bx
    start = here()
    emit(STUR(16, 31, -16)); emit(STUR(17, 31, -24))   # as in site_br: save x16 / x17 to the red zone before borrowing
    rw.emit_tp(16); rw.emit_slot_addr(16, 17, 'K18'); emit(LDRX(16, 16))
    uniq = sorted(set(targets))
    pads = here() + 4 * (4 * len(uniq) + 1)
    for k, t in enumerate(uniq):
        emit(ADRP(17, here(), t)); emit(ADDI(17, 17, t & 0xFFF)); emit(CMPR(16, 17)); emit(BEQ(here(), pads + 12 * k))
    emit(BRK(0x18))
    for t in uniq:
        emit(LDUR(16, 31, -16)); emit(LDUR(17, 31, -24)); emit(BX(here(), t))
    return start

def site_blr(rw, ins):
    """blr x18 (Engage main+0x9ff324): x16 = guest x18, x30 = the instruction after the original blr, br x16. At a call site x16 / x17 are intra-procedure-call temporaries under the calling convention, so they need no saving;
    the return address is the original one, so the callee returns straight there (IL2CPP's C++ exceptions look up unwind tables by return address and must not stop in the patch area)"""
    start = rw.here()
    rw.emit_tp(16); rw.emit_slot_addr(16, 17, 'K18'); rw.emit(LDRX(16, 16))
    ret = ins.address + 4
    rw.emit(ADRP(30, rw.here(), ret)); rw.emit(ADDI(30, 30, ret & 0xFFF)); rw.emit(BR(16))
    return start

def site_br_call(rw, ins):
    """br x18 as an indirect tail call (tail_call): x16 = guest x18, br x16. As at site_blr, x16 / x17 are intra-procedure-call temporaries at a call, and x30 keeps the caller's return address"""
    start = rw.here()
    rw.emit_tp(16); rw.emit_slot_addr(16, 17, 'K18'); rw.emit(LDRX(16, 16)); rw.emit(BR(16))
    return start
