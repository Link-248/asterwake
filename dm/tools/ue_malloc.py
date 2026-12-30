#!/usr/bin/env python3
"""Unreal Engine 4 / 5's FMallocBinned3 in any module, found by what the engine itself holds, without a build ID: patch_nso.py cuts the calls of its constructor and puts observation
gate OBS_UE_MALLOC on each, and the host gives the object its own allocator's vtable there (dm/host/hle_uemalloc.c). The constructor reserves 37 GB of address space for its
pools (74 of 512 MB), which an iPhone cannot give.

The chain, each link unique or nothing is cut:
- the allocator's name, the UTF-16 string "Binned3" (TEXT("Binned3"); it starts a string), in ro;
- its getter, GetDescriptiveName: adrp x0 + add x0 of the string, then ret;
- the one data word holding the getter (the module's relative relocations applied), a slot of the primary vtable: the offset to top is zero, and RTTI is absent or names FMallocBinned3. The getter's
  slot number names the slot layout: 19 for Unreal Engine 4.26 and 4.27, 22 for UE 5, 26 for UE 5.6 (hle_uemalloc.c); any other stops the chain with a [RED] line;
- the constructor: the one function other than the vtable's two destructors that stores the vtable's address (adrp + add, then str to [xN]);
- its call sites, each a bl (no b to it): x0 there is the object, already made (GCreateMalloc mallocs it, or a bss object in nninitStartup). DRAGON BALL Sparking! ZERO (UE 5.1) has two,
  one lazy construction inlined twice (in nninitStartup and in a getter): if the global is null, malloc 0x1c38 bytes, construct, store; a b to it (a tail call) stops the chain, as a nop there
  would fall through into the next function.
- optional fixed-location globals in the constructor: UE 5.6 builds with a fixed malloc pointer write `this` into a static `FMallocBinned3*` global (and optionally its address into
  `GFixedMallocLocationPtr`) before returning. Because the constructor call is cut, `patch_nso.py` records them as `UE_MALLOC_PTR` / `UE_MALLOC_FIXED` so the host sets them at `OBS_UE_MALLOC`.
Checked on the five Unreal 4 / 5 mains on the game drive (OCTOPATH TRAVELER 0 and II, DRAGON QUEST VII Reimagined, Pikmin 4, FINAL FANTASY RESONANCE), which gave the call sites of their
registered cuts. Unreal Engine 3 (Batman: Arkham Knight) inlines the constructor; its cut stays its build's (its patches.py).
Usage on its own: ue_malloc.py <module>... (what the chain finds in each)"""
import re, struct, sys, os

LAYOUTS = {19: ('Unreal Engine 4.26 / 4.27', 21), 22: ('Unreal Engine 5', 26), 26: ('Unreal Engine 5.6', 32)}   # getter slot → name and number of slots copied by the host
NAME = 'Binned3'.encode('utf-16-le') + b'\0\0'
RET, RETAA, RETAB, NOP = 0xD65F03C0, 0xD65F0FFF, 0xD65F0BFF, 0xD503201F
CTOR_SCAN_MAX = 0x4000   # cap for scanning the constructor body for fixed-location pointer stores

def relocated(img):
    """{offset: value} of the image's relative relocations (RELA R_AARCH64_RELATIVE and RELR, whose addend is in place); a word not in it holds its value in place"""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from loader_census import got_values
    return got_values(img)

def adrp_page(w, pc):
    imm = ((((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3)) << 12
    if imm & (1 << 32): imm -= 1 << 33
    return (pc & ~0xFFF) + imm
def is_adrp(w, rd=None): return (w & 0x9F000000) == 0x90000000 and (rd is None or w & 31 == rd)

def _sext(val, bits):
    sign = 1 << (bits - 1)
    return (val ^ sign) - sign

def _kill_written(w, regs):
    """Drop any tracked register overwritten by an ARM64 instruction not handled by the address tracker."""
    if (w & 0xFC000000) == 0x94000000 or (w & 0xFFFFFC1F) == 0xD63F0000:   # bl, blr: caller-saved x0..x18 and x30
        for r in (*range(19), 30): regs.pop(r, None)
        return
    if (w & 0xFC000000) == 0x14000000:   # b: next instruction is another block, keep only callee-saved x19..x28
        for r in (*range(19), 29, 30): regs.pop(r, None)
        return
    if (w & 0x0A000000) == 0x08000000:   # loads and stores
        if (w & 0x3F000000) == 0x08000000:   # exclusive / ordered / CAS / atomic: may write rt and rs
            regs.pop(w & 31, None); regs.pop((w >> 16) & 31, None)
        elif (w & 0x3A000000) == 0x28000000:   # load / store pair
            if (w >> 22) & 1 and not ((w >> 26) & 1):   # general-register load pair
                regs.pop(w & 31, None); regs.pop((w >> 10) & 31, None)
            if ((w >> 23) & 3) in (1, 3): regs.pop((w >> 5) & 31, None)   # post / pre-index writeback
        else:
            if (w & 0x3B000000) == 0x39000000: load = ((w >> 22) & 3) != 0
            else:
                load = ((w >> 22) & 3) != 0 or (w & 0x3F000000) in (0x18000000, 0x58000000, 0x98000000)
                if (w & 0x3B200400) == 0x38000400: regs.pop((w >> 5) & 31, None)   # pre / post-index writeback
            if load and not ((w >> 26) & 1): regs.pop(w & 31, None)
        return
    if (w & 0x1C000000) == 0x14000000 and (w & 0xFFF00000) != 0xD5300000: return   # branches, compares, system (except mrs)
    if (w & 0x0E000000) == 0x0E000000:   # SIMD / FP: only GP-dest moves & converts write an X/W register
        gp = (((w & 0x5F20FC00) == 0x1E200000 and ((w >> 16) & 7) not in (2, 3, 7))
              or (w & 0x5F3E0000) == 0x1E180000 or (w & 0xBFE0EC00) == 0x0E002C00)
        if not gp: return
    regs.pop(w & 31, None)

def find_fixed_ptrs(img, text_end, data_off, ctor, limit, rel):
    """Find optional fixed-location globals written by FMallocBinned3's constructor: (ptr, fixed, why not).
    Several candidates give none and a reason: the constructor is cut all the same, as its pools would take the address space.
    ptr is the global FMalloc* receiving `this` (x0); fixed is the global FMalloc** (GFixedMallocLocationPtr) receiving &ptr."""
    word = lambda a: struct.unpack_from('<I', img, a)[0]
    end = min(text_end, limit, ctor + CTOR_SCAN_MAX)
    regs = {0: ('this',)}   # x0 is `this` on entry; entries: ('this',) | ('page', page) | ('addr', va)
    reach = ctor
    ptr_stores = set()
    addr_stores = []   # (dst_va, src_va) for stores of a global address into a global slot
    for pc in range(ctor, end, 4):
        w = word(pc)
        if w in (RET, RETAA, RETAB) or w == 0:
            if pc >= reach: break
            for r in (*range(19), 29, 30): regs.pop(r, None)   # early return: next block is reached from before it, callee-saved x19..x28 stay live
            continue
        # Track furthest intra-function forward branch target so an early return does not truncate the scan.
        t = None
        if (w & 0xFF000010) == 0x54000000 or (w & 0x7E000000) == 0x34000000:   # b.cc, cbz, cbnz
            t = pc + _sext((w >> 5) & 0x7FFFF, 19) * 4
        elif (w & 0x7E000000) == 0x36000000:   # tbz, tbnz
            t = pc + _sext((w >> 5) & 0x3FFF, 14) * 4
        elif (w & 0xFC000000) == 0x14000000:   # b
            t = pc + _sext(w & 0x3FFFFFF, 26) * 4
        if t is not None and ctor < t < end: reach = max(reach, t)

        if is_adrp(w):
            rd = w & 31
            if rd != 31: regs[rd] = ('page', adrp_page(w, pc))
            continue
        if (w & 0xFFE0FFE0) == 0xAA0003E0:   # mov xD, xM (orr xD, xzr, xM)
            rd, rm = w & 31, (w >> 16) & 31
            if rd != 31:
                if rm != 31 and rm in regs: regs[rd] = regs[rm]
                else: regs.pop(rd, None)
            continue
        if (w & 0xFFC00000) == 0x91000000:   # add xD, xN, #imm12 (unshifted)
            rd, rn, imm = w & 31, (w >> 5) & 31, (w >> 10) & 0xFFF
            if rd != 31:
                base = regs.get(rn) if rn != 31 else None
                if base and base[0] == 'page': regs[rd] = ('addr', base[1] + imm)
                else: regs.pop(rd, None)
            continue
        if (w & 0xFFC00000) == 0xF9400000:   # ldr xD, [xN, #imm12*8] (GOT load)
            rd, rn, off = w & 31, (w >> 5) & 31, ((w >> 10) & 0xFFF) * 8
            if rd != 31:
                base = regs.get(rn) if rn != 31 else None
                slot = (base[1] + off) if (base and base[0] == 'page') else (base[1] if (base and base[0] == 'addr' and off == 0) else None)
                tgt = rel.get(slot) if slot is not None else None
                if tgt is not None and tgt >= data_off and tgt % 8 == 0: regs[rd] = ('addr', tgt)
                else: regs.pop(rd, None)
            continue
        if (w & 0xFFC00000) == 0xF9000000 or (w & 0xFFFFFC00) == 0xC89FFC00:   # str xT, [xN, #imm12*8] or stlr xT, [xN]
            rt, rn = w & 31, (w >> 5) & 31
            off = ((w >> 10) & 0xFFF) * 8 if (w & 0xFFC00000) == 0xF9000000 else 0
            base = regs.get(rn) if rn != 31 else None
            val = regs.get(rt) if rt != 31 else None
            dst = (base[1] + off) if (base and base[0] == 'page') else (base[1] if (base and base[0] == 'addr' and off == 0) else None)
            if dst is not None and dst >= data_off and dst % 8 == 0 and val is not None:
                if val[0] == 'this': ptr_stores.add(dst)
                elif val[0] == 'addr' and val[1] >= data_off and val[1] % 8 == 0: addr_stores.append((dst, val[1]))
            continue
        _kill_written(w, regs)

    if not ptr_stores: return None, None, None
    if len(ptr_stores) > 1:
        return None, None, f'no global set: the constructor stores `this` to {len(ptr_stores)} globals (' + ', '.join(f'{x:#x}' for x in sorted(ptr_stores)) + ')'
    ptr = ptr_stores.pop()
    fixed_stores = {dst for dst, src in addr_stores if src == ptr and dst != ptr}
    if len(fixed_stores) > 1:
        return ptr, None, f'its address not set: the constructor stores it to {len(fixed_stores)} globals (' + ', '.join(f'{x:#x}' for x in sorted(fixed_stores)) + ')'
    return ptr, (fixed_stores.pop() if fixed_stores else None), None

def find(img, text_end, ro_off, data_off):
    """(call sites, vtable, the getter's slot, global ptr or None, fixed ptr or None, reason) when the chain holds; (None, None, None, None, None, why not) otherwise,
    with why starting '[RED] ' when the allocator is there but cannot be replaced (its pools would take the address space)"""
    fail = lambda why: (None, None, None, None, None, why)
    word = lambda a: struct.unpack_from('<I', img, a)[0]
    s = -1; names = []
    while True:
        s = img.find(NAME, s + 1, data_off)
        if s < 0: break
        if s >= ro_off and s % 2 == 0 and (s == ro_off or img[s - 2:s] == b'\0\0'): names.append(s)
    if not names: return fail('no FMallocBinned3 name')
    if len(names) > 1: return fail(f'[RED] {len(names)} FMallocBinned3 names: ' + ', '.join(f'{x:#x}' for x in names))
    s = names[0]
    tail = struct.pack('<II', 0x91000000 | (s & 0xFFF) << 10, RET)   # add x0, x0, #lo; ret
    getters, a = [], -1
    while True:
        a = img.find(tail, a + 1, text_end)
        if a < 0: break
        if a % 4 == 0 and a >= 4 and is_adrp(word(a - 4), 0) and adrp_page(word(a - 4), a - 4) == s & ~0xFFF: getters.append(a - 4)
    if len(getters) != 1: return fail(f'[RED] FMallocBinned3 name at {s:#x}: {len(getters)} getters')
    g = getters[0]
    rel = relocated(img)
    value = lambda a: rel.get(a, struct.unpack_from('<Q', img, a)[0])
    slots = [o for o, v in rel.items() if v == g and o >= data_off]
    a = data_off - 8
    while True:   # values in place (a module without relative relocations, or RELR)
        a = img.find(struct.pack('<Q', g), a + 8)
        if a < 0: break
        if a % 8 == 0 and a not in slots: slots.append(a)
    if len(slots) != 1: return fail(f'[RED] FMallocBinned3 getter at {g:#x}: {len(slots)} vtable slots')
    is_code = lambda v: 0 < v < text_end and v % 4 == 0
    vt = slots[0]
    if vt % 8 or vt > len(img) - 8: return fail(f'[RED] FMallocBinned3 getter slot at {vt:#x} is not an image word')
    while vt - 8 >= data_off and is_code(value(vt - 8)): vt -= 8
    slot = (slots[0] - vt) // 8
    if vt < 16 or value(vt - 16) != 0: return fail(f'[RED] FMallocBinned3 vtable at {vt:#x}: non-primary vtable')
    rtti = value(vt - 8)
    if rtti:
        # Both pointers must survive loading: the header points to type_info in data, whose second word points to its exact Itanium name in ro.
        type_name = rel.get(rtti + 8)
        if (vt - 16 < data_off or vt - 16 in rel or vt - 8 not in rel or rtti % 8 or not data_off <= rtti <= len(img) - 16
                or type_name is None or type_name < ro_off or not img.startswith(b'14FMallocBinned3\0', type_name, data_off)):
            return fail(f'[RED] FMallocBinned3 vtable at {vt:#x}: unverified FMallocBinned3 RTTI')
    if slot not in LAYOUTS: return fail(f'[RED] FMallocBinned3 vtable at {vt:#x}: the name getter is slot {slot}, a slot layout the host does not know')
    layout, count = LAYOUTS[slot]
    if vt + 8 * count > len(img): return fail(f'[RED] FMallocBinned3 vtable at {vt:#x}: truncated {count}-slot layout')
    dtors = {value(vt), value(vt + 8)}
    # Direct calls and jumps in the text: bl (top bits 100101) and b (000101), by target
    bl, b = {}, {}
    for m in re.finditer(rb'[\x94-\x97\x14-\x17]', img[:text_end]):
        a = m.start() - 3
        if a % 4: continue
        w = word(a); t = a + (((w & 0x3FFFFFF) ^ 0x2000000) - 0x2000000) * 4
        (bl if w >> 26 == 0x25 else b).setdefault(t, []).append(a)
    # Stores of the vtable's address: add xD, xN, #lo (after an adrp xN of its page), then str xD, [xM]
    lo = vt & 0xFFF
    pat = re.compile(rb'(?=(?s:..)' + re.escape(bytes([lo >> 6])) + rb'\x91)')   # a lookahead: an unaligned match must not hide an aligned one
    ctors = set()
    for m in pat.finditer(img[:text_end]):
        a = m.start()
        if a % 4: continue
        w = word(a)
        if (w >> 10) & 0xFFF != lo: continue
        n, d = (w >> 5) & 31, w & 31
        if not any(is_adrp(word(p), n) and adrp_page(word(p), p) == vt & ~0xFFF for p in range(max(0, a - 32), a, 4)): continue
        if not any((word(q) & 0xFFFFFC1F) == 0xF9000000 | d for q in range(a + 4, min(text_end, a + 48), 4)): continue   # str xD, [xM]
        start = max((t for t in list(bl) + list(b) + list(dtors) if t <= a), default=None)
        if start is None or any(word(q) == RET for q in range(start, a, 4)): return fail(f'[RED] FMallocBinned3 vtable at {vt:#x}: no function start for its store at {a:#x}')
        if start not in dtors: ctors.add(start)
    if len(ctors) != 1: return fail(f'[RED] FMallocBinned3 vtable at {vt:#x}: {len(ctors)} constructors (' + ', '.join(f'{x:#x}' for x in sorted(ctors)) + ')')
    c = ctors.pop()
    calls = sorted(bl.get(c, []))
    if not calls or b.get(c): return fail(f'[RED] FMallocBinned3 constructor at {c:#x}: {len(calls)} calls and {len(b.get(c, []))} jumps, not calls alone')
    limit = min((t for t in set(bl) | dtors if t > c), default=text_end)
    ptr, fixed, err = find_fixed_ptrs(img, text_end, data_off, c, limit, rel)
    extra = f'; global ptr {ptr:#x}' if ptr is not None else ''
    if fixed is not None: extra += f', fixed {fixed:#x}'
    if err: extra += f'; {err}'
    return tuple(calls), vt, slot, ptr, fixed, f'FMallocBinned3 ({layout}): its constructor at {c:#x}, called at {", ".join(f"{x:#x}" for x in calls)}; its vtable {vt:#x}, the name getter slot {slot}{extra}'

if __name__ == '__main__':
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import nso
    for path in sys.argv[1:]:
        try: m = nso.read(path)
        except nso.Error as e: print(f'{path}\t-\t{e}'); continue
        call, vt, slot, ptr, fixed, why = find(bytes(m.image), m.text_end, m.segments[1][0], m.segments[2][0])
        print(f'{path}\t{m.build_id[:16].hex()}\t{why}')
