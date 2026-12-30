"""Host calls and observation gates at registered sites and SDK or engine symbols."""
import struct

import version_gates
from nso_code import OBS_SEAD_RATE, sead_param
from nso_asm import BLR, LDP_POST, LDRX, NOP, STP_PRE
from rewrite_x18 import has18


def emit_gate_call(rw):
    """Common section of a gate block (right after stp x29,x30,[sp,#-16]! and before blr x30): x30 = the gate address in thread slot KGATE.
        Fetching the slot through the key page needs a second register to be borrowed; x29 is borrowed and then immediately restored from the stack: the x29 saved by _dm_gate must be
        the guest's original value, since the crash backtrace walks the x29 chain."""
    rw.emit_tp(30); rw.emit_slot_addr(30, 29, 'KGATE'); rw.emit(LDRX(30, 30)); rw.emit(LDRX(29, 31))

def emit_registered_gate(rw, kind, arg, off):
    """Call the host and continue in this stub. gates.tsv keys the call by the address of its ldp."""
    rw.emit(STP_PRE(29, 30, 31, -16))
    emit_gate_call(rw)
    rw.emit(BLR(30))
    ret = rw.here()
    rw.emit(LDP_POST(29, 30, 31, 16))
    rw.gates.append((ret, kind, arg, off))

def site_gate(rw, ins, kind, arg):
    """svc / mrs cntpct_el0 → host gate. The gate address is taken from thread slot KGATE."""
    start = rw.here()
    emit_registered_gate(rw, kind, arg, ins.address)
    rw.emit(rw.bx(rw.here(), ins.address + 4))
    return start

def site_obs(rw, off, oid, word):
    """Observation gate: original entry instruction → enter the host gate (arg = observation number) → restore x29/x30 → execute the original instruction → jump back to off+4.
        The first half of the gate block is word-for-word isomorphic with site_gate; dm_gate saves x0–x28 and the flags in its frame and restores them, so a register keeps its value unless the callback writes it
        (OBS_STDALLOC_INIT's x2, OBS_UE_REGION's size). Any instruction that can be relocated takes one"""
    ins = rw.dis(word, off)
    assert ins.mnemonic not in ('adr', 'adrp', 'b', 'bl', 'br', 'blr', 'ret', 'cbz', 'cbnz', 'tbz', 'tbnz') and not ins.mnemonic.startswith('b.') \
        and not (ins.mnemonic.startswith('ldr') and '[' not in ins.op_str) and not has18(ins), f'observation gate original instruction cannot be relocated {off:#x} {ins.mnemonic} {ins.op_str}'
    start = rw.here()
    rw.emit(STP_PRE(29, 30, 31, -16))
    emit_gate_call(rw)
    rw.emit(BLR(30))
    ret = rw.here()
    rw.emit(LDP_POST(29, 30, 31, 16))
    rw.emit(word)
    rw.emit(rw.bx(rw.here(), off + 4))
    rw.gates.append((ret, 'obs', oid, off))
    return start


# ---- Address regions (every module that defines the SDK's VammManager: sdk) ----
# Three observation gates, found by the SDK's own symbols in any build, let the host keep the table of address regions (hle_svc.c "Address regions"): the alias region space each takes,
# who asked for it and how much of it is used. They only read registers. VammManager::AllocateAddressRegion(this, uintptr_t *out, size_t size): at its entry the size (x2) and the caller's
# frames; at the one store of the region's address through out (copied from x1 in its prologue: str xA, [xB]) the address, A passed in the gate number's upper bits;
# VammManager::FreeAddressRegion(this, address): at its entry. A build where one of them is not found that way gets none of them (logged); the host then has no region table
OBS_UE_MALLOC, OBS_REGION_ASK, OBS_REGION_GOT, OBS_REGION_FREE, OBS_STDALLOC_INIT, OBS_UE_REGION = 21, 22, 23, 24, 25, 26   # runtime/base/dm.h


def region_gates(rw):
    IMG, TEXT_END, kinds, windows, md = rw.img, rw.text_end, rw.kinds, rw.windows, rw.md
    from nso_syms import defined
    sym = defined(IMG)
    ask, free = sym.get('_ZN2nn2os6detail11VammManager21AllocateAddressRegionEPmm'), sym.get('_ZN2nn2os6detail11VammManager17FreeAddressRegionEm')
    if not ask or not free: return [], None
    from nso_code import out_store
    try: got, reg = out_store(IMG, ask[0], ask[1], md)
    except ValueError as e: return [], str(e)
    sites = [(ask[0], OBS_REGION_ASK, 'VammManager::AllocateAddressRegion entry: the size in x2'),
             (got, OBS_REGION_GOT | reg << 8, f'VammManager::AllocateAddressRegion: the new region\'s address in x{reg}, stored through the out pointer'),
             (free[0], OBS_REGION_FREE, 'VammManager::FreeAddressRegion entry: the address in x1')]
    for off, _, _ in sites:
        if off >= TEXT_END or off in kinds or any(lo <= off < hi for wseg in windows for lo, hi in [(wseg[0].address, wseg[-1].address + 4)]):
            return [], f'no observation gate possible at {off:#x}'
    return [(off, oid, f'{struct.unpack_from("<I", IMG, off)[0]:08x}', why) for off, oid, why in sites], None


# nn::mem::StandardAllocator::Initialize(this, void *address, size_t size[, bool]): at its entry the host gives a region of virtual address memory (address null) no more address space
# than the alias region has room for (hle_svc.c "StandardAllocator's address space"): the SDK lays the region out from the size, so it holds all the way down. Both overloads (one may
# tail-call the other: the second sees the size already given). It writes x2, as the engine region's gate below writes its size


def stdalloc_gates(rw):
    IMG, TEXT_END, kinds, windows, NAME = rw.img, rw.text_end, rw.kinds, rw.windows, rw.name
    from nso_syms import defined
    sym = defined(IMG)
    out = []
    for name in ('_ZN2nn3mem17StandardAllocator10InitializeEPvm', '_ZN2nn3mem17StandardAllocator10InitializeEPvmb'):
        if name not in sym: continue
        off = sym[name][0]
        if off >= TEXT_END or off in kinds or any(lo <= off < hi for wseg in windows for lo, hi in [(wseg[0].address, wseg[-1].address + 4)]):
            print(f'{NAME}: no StandardAllocator gate at {off:#x}: a rewrite site'); continue
        out.append((off, OBS_STDALLOC_INIT, f'{struct.unpack_from("<I", IMG, off)[0]:08x}', f'StandardAllocator::Initialize(void *, size_t{", bool" if name.endswith("b") else ""}) entry: the size in x2, capped when the address in x1 is null'))
    return out


def place_gates(rw):
    IMG, TEXT_END, kinds, windows = rw.img, rw.text_end, rw.kinds, rw.windows
    NAME, TARGET, BUILD_ID = rw.name, rw.target, rw.build_id
    # Without the games' own patches, a build named in version_gates.py still gets its gates for the choices only it has (the picture's shape, a smaller scene, no lost glyphs at half
    # rate). They do nothing until the player picks one, so a gate that has no room leaves all of them out instead of stopping the rewrite
    def gate_room(off, ow):
        return (off < TEXT_END and f'{struct.unpack_from("<I", IMG, off)[0]:08x}' == ow and off not in kinds
                and not any(lo <= off < hi for wseg in windows for lo, hi in [(wseg[0].address, wseg[-1].address + 4)]))
    obs, VERSION_GATES = list(rw.patches['OBS'].get(BUILD_ID, [])), 0
    if rw.shared_only and TARGET == 'android' and (own_gates := version_gates.GATES.get(BUILD_ID)):
        if bad := [hex(g[0]) for g in own_gates if not gate_room(g[0], g[2])]: print(f'{NAME}: no room for the gates of this build\'s own choices at {", ".join(bad)}: left out')
        else: obs, VERSION_GATES = list(own_gates), 1; print(f'{NAME}: {len(obs)} gates of this build\'s own choices (version_gates.py)')
    for off, oid, ow, why in obs:
        w = struct.unpack_from('<I', IMG, off)[0]
        assert f'{w:08x}' == ow, f'observation gate original instruction mismatch {off:#x}: {w:08x}'
        # Any instruction site_obs can relocate: the gate frame saves x0–x28 and the flags and restores them (runtime/guest/entry.S), so the code around it sees its registers as they were
        # unless the callback writes one
        assert off < TEXT_END and off not in kinds and not any(lo <= off < hi for wseg in windows for lo, hi in [(wseg[0].address, wseg[-1].address + 4)]), f'observation gate conflicts with a rewrite site {off:#x}'
        rw.use_area(off); rw.put_branch(off, site_obs(rw, off, oid, w)); rw.stat('obs')

    region_obs, why_not = region_gates(rw)
    if NAME == 'sdk' and not region_obs and not why_not: why_not = 'VammManager::AllocateAddressRegion or FreeAddressRegion is not among its symbols'
    if why_not: print(f'{NAME}: no address region gates: {why_not}')
    stdalloc_obs = stdalloc_gates(rw)
    if NAME == 'sdk' and not stdalloc_obs: print(f'{NAME}: no StandardAllocator gates: Initialize(void *, size_t) is not among its symbols or is a rewrite site')
    region_obs += stdalloc_obs
    # Unreal's FMallocBinned3 (above): the gate on each cut constructor call, a nop now; x0 is the object (the gate number's upper bits name the register, 0)
    for _c in rw.ue_calls or ():
        assert _c not in kinds and not any(lo <= _c < hi for wseg in windows for lo, hi in [(wseg[0].address, wseg[-1].address + 4)]), f'FMallocBinned3 gate conflicts with a rewrite site {_c:#x}'
        region_obs.append((_c, OBS_UE_MALLOC, f'{NOP:08x}', 'FMallocBinned3 constructor call (cut): the object in x0; the host puts its allocator\'s vtable in (hle_uemalloc.c)'))
    # Unreal's engine region (above): the gate on the store of its size, which the callback changes in that register and x1, the size the call asks for
    if rw.ue_region is not None:
        assert rw.ue_region_reg is not None, 'engine region gate has no size register'
        assert rw.ue_region not in kinds and not any(lo <= rw.ue_region < hi for wseg in windows for lo, hi in [(wseg[0].address, wseg[-1].address + 4)]), f'engine region gate conflicts with a rewrite site {rw.ue_region:#x}'
        region_obs.append((rw.ue_region, OBS_UE_REGION | rw.ue_region_reg << 8, f'{struct.unpack_from("<I", IMG, rw.ue_region)[0]:08x}',
                           f'Unreal\'s engine region: its size in x{rw.ue_region_reg}, stored before nninitStartup reserves it; the host gives what the alias region has room for (hle_svc.c)'))
        if rw.ue_region_x1 is not None:   # the request's size set again after the store (TRIANGLE STRATEGY): mov x1, xS, so it takes what the gate gave S
            assert rw.ue_region_x1 not in kinds and not any(lo <= rw.ue_region_x1 < hi for wseg in windows for lo, hi in [(wseg[0].address, wseg[-1].address + 4)]), f'engine region size conflicts with a rewrite site {rw.ue_region_x1:#x}'
            struct.pack_into('<I', IMG, rw.ue_region_x1, 0xAA0003E1 | rw.ue_region_reg << 16)
    # sead's frame-rate controller (above): the gate on its sdiv, the dividend, the divisor and the controller's registers in the gate number's upper bits
    if rw.sead_rate is not None:
        assert rw.sead_rate not in kinds and not any(lo <= rw.sead_rate < hi for wseg in windows for lo, hi in [(wseg[0].address, wseg[-1].address + 4)]), f'frame-rate controller gate conflicts with a rewrite site {rw.sead_rate:#x}'
        region_obs.append((rw.sead_rate, rw.sead_step[0] | rw.sead_step[1] << 8 if rw.sead_step is not None else OBS_SEAD_RATE | sead_param(rw.sead_regs) << 8, f'{struct.unpack_from("<I", IMG, rw.sead_rate)[0]:08x}',
                           f'sead\'s frame-rate controller: 60 / interval (w{rw.sead_regs[0]} / w{rw.sead_regs[1]}, the controller in x{rw.sead_regs[2]}); the host ' + ('may pick the interval (hle_fpslock.c sead_step)' if rw.sead_step is not None else 'makes it the measured rate (hle_fpslock.c sead_rate)')))
    # The picture's shape and the framework of whole steps, found by their code in any main (sead_view.py; the host's sead_wide.c and hle_fpslock.c). A main whose profile names its own
    # places for the picture's shape keeps those. A place that cannot take a gate is left out
    SEAD_LENS = STEPS_FRAME = 0
    if NAME == 'main' and TARGET == 'android':
        import sead_view
        OBS_SEAD_WIDE, OBS_STEPS, OWN_WIDE = 33, 44, {28, 29, 30, 31, 32, 38}   # runtime/base/dm.h
        def view_gate(off, oid, why):
            if off in kinds or any(o == off for o, *_ in obs + region_obs) or any(lo <= off < hi for wseg in windows for lo, hi in [(wseg[0].address, wseg[-1].address + 4)]): ok = False
            else:
                ins = rw.dis(struct.unpack_from('<I', IMG, off)[0], off)
                ok = not has18(ins) and not any(ins.group(g) for g in (1, 2, 3, 7)) and ins.mnemonic not in ('adr', 'adrp') and not (ins.mnemonic.startswith('ldr') and '[' not in ins.op_str)
            if not ok: print(f'{NAME}: no gate possible at {off:#x} ({why})'); return 0
            region_obs.append((off, oid, f'{struct.unpack_from("<I", IMG, off)[0]:08x}', why)); return 1
        if not any(oid & 0xff in OWN_WIDE for _, oid, _, _ in obs):
            orig = rw.orig_text
            for off, x, st, sa in sead_view.lens_sites(orig, TEXT_END):
                SEAD_LENS += view_gate(off, OBS_SEAD_WIDE | (4 << 5 | x | st << 8 | sa << 13) << 8, f'a sead::PerspectiveProjection (x{x}) whose tangent (s{st}) and aspect (s{sa}) its matrix is about to be made of')
            if SEAD_LENS:
                for off, kind in sead_view.ui_sites(orig, TEXT_END): view_gate(off, OBS_SEAD_WIDE | (('draw', 'text', 'rows').index(kind) + 1 << 5) << 8, f"nn::ui2d's projection, {kind}")
                print(f'{NAME}: {SEAD_LENS} matrix computations of sead\'s camera lenses: the cameras can follow the picture\'s shape')
        if (step := sead_view.step_site(rw.orig_text, TEXT_END)) is not None:
            STEPS_FRAME = view_gate(step[0], OBS_STEPS | (step[1] | step[2] // 4 << 5) << 8, f'a framework of whole steps (x{step[1]}) about to read its mode at +{step[2]:#x}')
            if STEPS_FRAME: print(f'{NAME}: a framework of whole steps a frame, its mode at +{step[2]:#x}: the frame rate cap can hold 60, 30 and 20 fps at full speed')
    for off, oid, ow, why in region_obs: rw.use_area(off); rw.put_branch(off, site_obs(rw, off, oid, int(ow, 16))); rw.stat('obs')
    obs += region_obs
    # The complete list excludes these sites from spin waits and supplies obs.tsv.
    rw.obs, rw.version_gates = obs, VERSION_GATES
    rw.sead_lens, rw.steps_frame = SEAD_LENS, STEPS_FRAME   # launcher choices
