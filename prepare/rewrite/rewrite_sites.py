"""Apply exclusive windows first, then each remaining site in address order."""
import re
import struct

from nso_asm import LDP, LDRX, LDUR, STP, STRX, STUR
from rewrite_x18 import (pick, casp_pair18, site_plain, site_select, site_sp, site_casp,
                         site_sp_align, site_cond, site_pcrel, site_br, site_br_tab, site_blr, site_br_call)
from rewrite_exclusive import site_window, site_retry_window
from rewrite_gates import site_gate


def site_slot_copy(rw, ins, src, dst):
    """A system register access whose general-purpose register is x18: the guest's x18 is the thread slot K18, so the access becomes a copy from one thread slot to another
    (mrs x18, tpidr_el0: KTLS → K18; mrs x18, tpidrro_el0: KTLR → K18; msr tpidr_el0, x18: K18 → KTLS), or src is a word that puts the value in x15 (mrs x18, ctr_el0).
    The Apple kernel may change x18 at any instruction, so the value never passes through it: x15 carries it, and x16 / x17 form the slot addresses, all three saved in the red zone"""
    start = rw.here()
    rw.emit(STP(16, 17, 31, -16)); rw.emit(STUR(15, 31, -24))
    if isinstance(src, str): rw.emit_tp(16); rw.emit_slot_addr(16, 17, src); rw.emit(LDRX(15, 16))
    else: rw.emit(src)
    rw.emit_tp(16); rw.emit_slot_addr(16, 17, dst); rw.emit(STRX(15, 16))
    rw.emit(LDUR(15, 31, -24)); rw.emit(LDP(16, 17, 31, -16))
    rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start

def site_sysreg_read(rw, ins, kind):
    """mrs xN, tpidr_el0 / tpidrro_el0 → xN = thread slot value."""
    N = ins.bytes[0] & 31
    if N == 18: return site_slot_copy(rw, ins, kind, 'K18')
    tmp = 16 if N != 16 else 17
    start = rw.here()
    rw.emit(STUR(tmp, 31, -16)); rw.emit_tp(N); rw.emit_slot_addr(N, tmp, kind); rw.emit(LDRX(N, N)); rw.emit(LDUR(tmp, 31, -16))   # tmp is saved by borrowing the red zone
    rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start

def site_tpidr_write(rw, ins):
    N = struct.unpack('<I', ins.bytes)[0] & 31
    if N == 18: return site_slot_copy(rw, ins, 'K18', 'KTLS')
    (T,) = pick({N}, 1)
    start = rw.here()
    rw.emit(0xF81F0000 | (31 << 5) | T)           # stur xT,[sp,#-16]
    tmp = next(x for x in (16, 17) if x not in (N, T))
    rw.emit(STUR(tmp, 31, -24)); rw.emit_tp(T); rw.emit_slot_addr(T, tmp, 'KTLS'); rw.emit(STRX(N, T)); rw.emit(LDUR(tmp, 31, -24))
    rw.emit(0xF85F0000 | (31 << 5) | T)           # ldur xT,[sp,#-16]
    rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start


def patch_sites(rw):
    IMG, kinds, done = rw.img, rw.kinds, rw.done
    jumps, tabjumps, selects = rw.jumps, rw.tabjumps, rw.selects
    tailcalls, progress = rw.tailcalls, rw.progress
    use_area, put_branch, dis, stat = rw.use_area, rw.put_branch, rw.dis, rw.stat
    for wseg in rw.windows:
        use_area(wseg[0].address); st, lo, hi = site_window(rw, wseg); stat('window'); put_branch(lo, st)
    for parts in rw.retries:
        use_area(parts[0][0][0].address); st = site_retry_window(rw, parts); stat('retry_window'); put_branch(parts[0][0][0].address, st)
    progress('sites')
    for n_site, a in enumerate(sorted(kinds)):
        if not n_site & 0x3FFF: progress('sites', n_site, len(kinds))
        if a in done: continue
        use_area(a)
        k, arg = kinds[a]
        ins = dis(struct.unpack_from('<I', IMG, a)[0], a)
        if k == 'x18':
            m = ins.mnemonic
            if m == 'br' and a in tailcalls: st = site_br_call(rw, ins); stat('br_call')
            elif m == 'br': st = site_br_tab(rw, ins, tabjumps[a]) if a in tabjumps else site_br(rw, ins, *jumps[a]); stat('br')
            elif m in ('cbz', 'cbnz', 'tbz', 'tbnz'): st = site_cond(rw, ins); stat('cond')
            elif m in ('adr', 'adrp'): st = site_pcrel(rw, ins); stat('pcrel')
            elif m == 'blr': st = site_blr(rw, ins); stat('blr')
            elif re.match(r'(sp|wsp),', ins.op_str): st = site_sp(rw, ins); stat('sp')
            elif casp_pair18(ins): st = site_casp(rw, ins); stat('casp')
            elif a in selects: st = site_select(rw, ins, *selects[a]); stat('select')
            elif m in ('ret', 'b', 'bl') or (m == 'ldr' and '[' not in ins.op_str): raise RuntimeError(f'{a:x} {m} {ins.op_str}')
            else: st = site_plain(rw, ins); stat('plain')
        elif k == 'tpidr_r': st = site_sysreg_read(rw, ins, 'KTLS'); stat(k)
        elif k == 'tpidrro_r': st = site_sysreg_read(rw, ins, 'KTLR'); stat(k)
        elif k == 'tpidr_w': st = site_tpidr_write(rw, ins); stat(k)
        elif k == 'svc': st = site_gate(rw, ins, 'svc', arg); stat(k)
        elif k in ('cntpct', 'cntvct'): st = site_gate(rw, ins, k, arg); stat(k)
        elif k == 'sp_align': st = site_sp_align(rw, ins, arg); stat(k)
        elif k == 'ctr':   # a constant: DminLine = 4 (64-byte lines); movz xN, #4, lsl #16, in place, or into the slot K18 for x18
            if arg == 18: st = site_slot_copy(rw, ins, 0xD2A00080 | 15, 'K18'); stat(k)
            else: struct.pack_into('<I', IMG, a, 0xD2A00080 | arg); stat(k); continue
        put_branch(a, st)
