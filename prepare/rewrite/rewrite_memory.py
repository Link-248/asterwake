"""Memory ordering, stack alignment and allocator fills identified by instruction words."""
import re
import struct


def exclusive_order_sites(img, ranges):
    """Offsets of the exclusive loads and stores without ordering: ldxr / ldxrb / ldxrh / ldxp and stxr / stxrb / stxrh / stxp, any size (each with its fixed fields exact; not CAS or CASP).
    Setting bit 15 makes each the same instruction with ordering: ldaxr* / ldaxp (acquire) and stlxr* / stlxp (release). Armv8 lets the accesses after an exclusive load without acquire
    be satisfied before it, and those before an exclusive store without release be seen after it. The games ran on the Switch's Cortex-A57 without that showing, Apple cores do both:
    a lock taken with ldxr / stxr let two threads take the same queue item (Breath of the Wild 1.6.0's job queue pop at main+0x13a0784), and on an Apple M6 a plain store published
    with stxr or stxp was read stale 12,858 and 10,961 times in 100 million rounds, never with stlxr or stlxp (docs/reference/threads.md). Every one is upgraded, with no shape list:
    ordering only removes outcomes, and an atomic increment cost the same with stlxr as with stxr there. Nintendo's own SDK atomics already use the ordered forms"""
    out = []
    for s, e in ranges:
        for m in re.finditer(rb'[\x08\x48\x88\xC8]', img[s:e]):   # the top byte of every form: size << 6 | 0x08
            o = s + m.start() - 3
            if o & 3 or o < s: continue
            w = struct.unpack_from('<I', img, o)[0]
            if (w & 0x3FFFFC00 == 0x085F7C00 or w & 0xBFFF8000 == 0x887F0000           # ldxr* (Rs and Rt2 all ones), ldxp (Rs all ones)
                    or w & 0x3FE0FC00 == 0x08007C00 or w & 0xBFE08000 == 0x88200000):   # stxr* (Rt2 all ones), stxp
                out.append(o)
    return out


def store_load_sites(img, ranges):
    """(offset, new word) of the plain loads right after a store-release that must see what another thread stored before it looked at that store: ldr* [Xn] → ldar* [Xn].
    Two threads that each set a flag and then read the other's (Dekker's handshake) both read the old value when the load completes before the store is visible, and both sleep.
    Armv8 allows that for stlr and a later plain ldr, not for stlr and ldar. The Switch's Cortex-A57 does not show it, Apple cores and the Thor's Cortex-X3 and A715 do: Unity's
    ThreadedStreamBuffer hangs there (docs/reference/threads.md). Found by shape in every module: the first zero-offset load of a general register within 8 instructions after a
    store-release, in a straight line (a condition's fall-through counts, a call, jump or return ends it), with nothing between that orders it already. Ordering only removes outcomes.
    ponytail: a load with an offset in the instruction has no ldar form and stays plain; engines read atomics through an address of their own. A cave with a dmb ish if one turns up"""
    out = {}
    for s, e in ranges:
        for m in re.finditer(rb'[\x08\x48\x88\xC8]', img[s:e]):   # the top byte of every stlr*: size << 6 | 0x08
            o = s + m.start() - 3
            if o & 3 or o < s or struct.unpack_from('<I', img, o)[0] & 0x3FFFFC00 != 0x089FFC00: continue
            for p in range(o + 4, min(o + 36, e - 3), 4):
                w = struct.unpack_from('<I', img, p)[0]
                if w & 0x7C000000 == 0x14000000 or w & 0xFE000000 == 0xD6000000: break                          # b, bl; br, blr, ret
                if w & 0xFFFFF3FF == 0xD50333BF or w & 0x3FFFFC00 in (0x08DFFC00, 0x085FFC00): break           # dmb of loads and stores; ldar*, ldaxr*
                if w & 0x3FFFFC00 == 0x39400000: out[p] = w & 0xC00003FF | 0x08DFFC00; break
    return sorted(out.items())


def odd_sp_frames(img, ranges, md):
    """(sub offset, add offset, size) of stack frames whose size is not a multiple of 16: sub sp, sp, #imm, then within 64 instructions add sp, sp, #imm with the same imm. Horizon leaves stack
    alignment checking off for user code, Apple's kernel does not, so the first sp-based access in such a frame faults (SIGBUS, addr=0). Civilization VII's main has four hand-written blocks
    (main+0x4e8a14, +0x556914, +0x57e914, +0x57ec18) that save x1–x17 in a 0x98-byte frame around an svc GetInfo; the first of them runs on the UI's second screen change. Rounding both
    immediates up to 16 leaves the code as it was only when nothing between them reaches past the frame, so a frame is taken only when every instruction between is: one that does not use sp,
    a call or an svc (no other branch: the add must close every path), or a load / store with sp as its only base, no writeback, at an offset whose bytes all lie inside the frame. Any
    other use of sp (a copy of it, another adjustment) leaves the frame alone. Compiled code keeps frames 16-aligned, so there it finds nothing"""
    from capstone import CS_GRP_CALL, CS_GRP_INT, CS_GRP_JUMP, CS_GRP_RET
    from capstone.arm64 import ARM64_OP_MEM, ARM64_OP_REG, ARM64_REG_SP
    WIN = 64
    NARROW = {'ldrb': 1, 'strb': 1, 'ldrsb': 1, 'ldurb': 1, 'sturb': 1, 'ldursb': 1, 'ldrh': 2, 'strh': 2, 'ldrsh': 2, 'ldurh': 2, 'sturh': 2, 'ldursh': 2, 'ldrsw': 4, 'ldursw': 4}
    REG_BYTES = {'x': 8, 'w': 4, 'q': 16, 'd': 8, 's': 4, 'h': 2, 'b': 1}
    def inside(ins, size):   # True when the instruction leaves sp alone, or reads the frame within its first size bytes
        if ins.group(CS_GRP_RET) or ins.group(CS_GRP_JUMP) and not ins.group(CS_GRP_CALL): return False
        if ins.group(CS_GRP_CALL) or ins.group(CS_GRP_INT): return True
        r, w = ins.regs_access()
        if ARM64_REG_SP not in r and ARM64_REG_SP not in w: return True
        mems = [op.mem for op in ins.operands if op.type == ARM64_OP_MEM]
        regs = [ins.reg_name(op.reg) for op in ins.operands if op.type == ARM64_OP_REG]
        if ARM64_REG_SP in w or ins.writeback or len(mems) != 1 or mems[0].base != ARM64_REG_SP or mems[0].index or not regs or len(regs) > 2: return False
        width = NARROW.get(ins.mnemonic) or REG_BYTES.get(regs[0][0])
        return width is not None and 0 <= mems[0].disp and mems[0].disp + width * len(regs) <= size
    out = []
    for s, e in ranges:
        for m in re.finditer(rb'\xD1', img[s:e]):   # the top byte of sub (immediate, 64-bit): a word-by-word walk took 2.7 s on a 134 MiB main
            o = s + m.start() - 3
            if o & 3 or o < s or o + 4 > e: continue
            w = struct.unpack_from('<I', img, o)[0]
            if w & 0xFFC003FF != 0xD10003FF or not w >> 10 & 15: continue   # sub sp, sp, #imm (64-bit, no shift), imm not a multiple of 16
            size = w >> 10 & 0xFFF
            add = 0x910003FF | size << 10
            for q in range(o + 4, min(e, o + 4 + 4 * WIN), 4):
                if struct.unpack_from('<I', img, q)[0] == add:
                    out.append((o, q, size)); break
                ins = next(md.disasm(bytes(img[q:q + 4]), q), None)
                if ins is None or not inside(ins, size): break
    return out


def sp_adjust(op, n):
    """sub (op 0xD10003FF) or add (op 0x910003FF) sp, sp, #n. The immediate is 12 bits, optionally shifted left by 12: a frame of 0xff1–0xfff rounds up to 0x1000, which
    only the shifted form holds (#1, lsl #12); written unshifted, its bit 12 would land in the shift bit and make the instruction sub sp, sp, #0, lsl #12, a frame of nothing"""
    if n <= 0xFFF: return op | n << 10
    assert not n & 0xFFF and n >> 12 <= 0xFFF, hex(n)
    return op | 1 << 22 | n >> 12 << 10


def flag_store_sites(img, ranges):
    """Offsets of the plain stores that set a flag another thread must see before this one looks at that thread's state: str* of a constant (a register just loaded by mov, or zr) through a
    general register, then ldar* within 10 instructions in a straight line (a condition's fall-through counts), whose value a branch tests. A load-acquire does not order an earlier plain
    store, so both threads can read the old value and one parks for good: Trinity's rendezvous completer does (Game Freak; Pokémon Scarlet 1.0.0 main+0x28f872c, GitHub issue #1250,
    docs/reference/threads.md). Each gets a dmb ish right after the store, in the patch area. Ordering only removes outcomes, so a site that needs none is harmless.
    Left alone: a store with a store-release after it (ordered already), a store to the stack, a static's guard (ldarb, then tbz / tbnz #0) and the first read of an atomic update (ldar, then ldaxr / ldxr)"""
    out, word = set(), lambda o: struct.unpack_from('<I', img, o)[0]
    def constant(rt, o, s):
        for q in range(o - 4, max(o - 52, s - 4), -4):
            v = word(q)
            if v & 0x7F80001F == 0x52800000 | rt or v & 0x7F8003FF == 0x320003E0 | rt: return True   # movz; mov (orr with zr)
            if v & 31 == rt and v & 0x3B000000 not in (0x39000000, 0x38000000) or v & 0x3B400000 in (0x39400000, 0x38400000) and v & 31 == rt: return False   # written by something else
        return False
    for s, e in ranges:
        for m in re.finditer(rb'[\x08\x48\x88\xC8]', img[s:e]):   # the top byte of every ldar*: size << 6 | 0x08
            o = s + m.start() - 3
            if o & 3 or o < s or word(o) & 0x3FFFFC00 != 0x08DFFC00: continue
            after = [word(p) for p in range(o + 4, min(o + 20, e - 3), 4)]
            if any(v & 0x3FFF7C00 == 0x085F7C00 for v in after): continue                                      # ldxr*, ldaxr*
            tests = [v for v in after if v & 0x7C000000 == 0x34000000 or v & 0xFF000010 == 0x54000000]         # cbz, cbnz, tbz, tbnz; b.cond
            if not tests or word(o) >> 30 == 0 and tests[0] & 0xFEF80000 == 0x36000000: continue
            for p in range(o - 4, max(o - 44, s - 4), -4):
                w = word(p)
                if w & 0x7C000000 == 0x14000000 or w & 0xFE000000 == 0xD6000000: break                          # b, bl; br, blr, ret
                if w & 0xFFFFF3FF == 0xD50333BF or w & 0x3FFFFC00 == 0x08DFFC00: break                          # dmb; another ldar*, a site of its own
                if w & 0x3FFFFC00 == 0x089FFC00: break                                                          # stlr*: orders the stores before it, and itself before the ldar*
                if (w & 0x3FC00000 == 0x39000000 or w & 0x3FE00C00 == 0x38000000) and w >> 5 & 31 not in (29, 31) and (w & 31 == 31 or constant(w & 31, p, s)):
                    out.add(p); break
    return sorted(out)


def ring_sites(img, ranges):
    """Offsets of the plain accesses of a task ring that need a barrier after them. The push stores an item at ring[tail & mask], then the tail plus one, both plain; the pop loads the tail,
    then the item at ring[head & mask]. Armv8 lets the new tail be seen before the item, and the item be read before the tail, so a worker takes an empty slot and the task never runs
    (Batman: Arkham Knight 1.0.5 main+0xc5ae28 and the tail's load before main+0xc5ab8c). The Switch's Cortex-A57 practically never shows it, newer cores do. Found by shape in every module:
      push: str x, [ring, i, lsl #3], i masked to its low bits, then within 6 instructions in a straight line the counter's store, a value plus one, to a place loaded just before
      pop:  ldr x, [ring, i, lsl #3], i masked from a counter [q, #h], after a load of the counter beside it ([q, #h +- 4]) within 20 instructions: the site is that load
    A list with a 16-bit count has the push's shape too; ordering only removes outcomes, so a site that needs none is harmless.
    ponytail: items of 8 bytes and 32-bit counters side by side only; other sizes when a game shows one"""
    out, word = set(), lambda o: struct.unpack_from('<I', img, o)[0]
    calls = lambda w: w & 0xFC000000 in (0x94000000, 0x14000000) or w & 0xFE000000 == 0xD6000000               # bl, b; br, blr, ret
    ordered = lambda w: w & 0xFFFFF0FF == 0xD50330BF or w & 0x3FFFFC00 in (0x089FFC00, 0x08DFFC00)               # dmb of any kind; stlr*, ldar*
    def loads(w):   # (base, offset, register) of each counter an ldr or ldp reads
        n = w >> 5 & 31
        if w & 0xFFC00000 == 0xB9400000: return [(n, (w >> 10 & 0xFFF) * 4, w & 31)]                             # ldr w, [n, #imm]
        if w & 0xFFC00000 == 0x29400000: return [(n, (at := (w >> 15 & 127 ^ 64) - 64) * 4, w & 31), (n, at * 4 + 4, w >> 10 & 31)]   # ldp w, w, [n, #imm]
        return []
    def masked(i, o, s):   # the offset and source of i's mask: and / ubfx to its low 2 to 24 bits, within 6 instructions before o
        for q in range(o - 4, max(o - 28, s - 4), -4):
            w = word(q)
            if calls(w): return None
            if w & 31 == i and w & 0xFFFF0000 in (0x12000000, 0x92400000, 0x53000000, 0xD3400000) and 1 <= w >> 10 & 63 <= 23: return q, w >> 5 & 31
        return None
    for s, e in ranges:
        for m in re.compile(rb'[\x58-\x5B\x78-\x7B][\x20-\x3F\x60-\x7F]\xF8').finditer(img, s, e):                # str / ldr x, [n, i, lsl #3 or uxtw #3]
            o = m.start() - 1
            if o & 3 or o < s or not (k := masked(word(o) >> 16 & 31, o, s)): continue
            if not word(o) & 0x400000:                                                                           # the push
                for p in range(o + 4, min(o + 28, e - 3), 4):
                    w = word(p)
                    if calls(w) or ordered(w): break
                    if w & 0xFFC00000 != 0xB9000000: continue                                                    # str w, [q, #imm]
                    back = [word(q) for q in range(p - 4, max(p - 68, s - 4), -4)]
                    if any(v & 0xFFFFFC1F == 0x11000400 | w & 31 for v in back[:8]) and any((w >> 5 & 31, (w >> 10 & 0xFFF) * 4) == l[:2] for v in back for l in loads(v)): out.add(o)
                    break
                continue
            head = next((l for q in range(k[0] - 4, max(k[0] - 52, s - 4), -4) for l in loads(word(q)) if l[2] == k[1]), None)
            if not head: continue
            tested = False
            for q in range(o - 4, max(o - 84, s - 4), -4):                                                       # the pop
                w = word(q); branch = w & 0x7C000000 == 0x34000000 or w & 0xFF000010 == 0x54000000               # cbz, cbnz, tbz, tbnz; b.cond
                if calls(w) or ordered(w): break
                tested |= branch
                if any(b == head[0] and abs(at - head[1]) == 4 for b, at, _ in loads(w)):
                    if tested: out.add(q)                                                                        # the empty test lies between
                    break
                if w & 31 == head[0] and not branch: break                                                       # the ring's address is made here: another object before
    return sorted(out)


def fill_sites(img, ranges):
    """(offset, new word) of the checks that let an allocator fill each new block with 0x7fbfffff (a signaling NaN: a float read before it is written shows). The check becomes its own branch
    past the fill, as if the game's no-fill byte were set. The fill touches every page: Kirby and the Forgotten Land writes 5.5 GB in the first second, which a 12 GB phone does not have.
    By shape: ldrb w, then cbnz w past a stretch with no call, no way out but its end and no store to the stack, that stores the constant or a vector made of it"""
    out, word = {}, lambda o: struct.unpack_from('<I', img, o)[0]
    def leaves(o, lo, hi):   # a branch at o that ends outside (lo, hi]
        w = word(o)
        if w & 0xFE000000 == 0xD6000000 or w & 0xFC000000 == 0x94000000 or w & 0xFF000000 == 0xD4000000: return True   # br, blr, ret; bl; svc, brk
        if w & 0xFC000000 == 0x14000000: d = (w & 0x3FFFFFF ^ 0x2000000) - 0x2000000
        elif w & 0x7E000000 == 0x34000000 or w & 0xFF000010 == 0x54000000: d = (w >> 5 & 0x7FFFF ^ 0x40000) - 0x40000
        elif w & 0x7E000000 == 0x36000000: d = (w >> 5 & 0x3FFF ^ 0x2000) - 0x2000
        else: return False
        return not lo < o + 4 * d <= hi
    for s, e in ranges:
        for m in re.compile(rb'[\x00-\x1F]\x08\xB0\x12').finditer(img, s, e):                                   # mov w, #0x7fbfffff
            c = m.start()
            if c & 3: continue
            r = word(c) & 31
            for o in range(min(c + 64, e - 4), max(c - 256, s - 4), -4):
                w = word(o)
                if w & 0xFF800000 != 0x35000000: continue                                                        # cbnz w, forward
                end = o + 4 * (w >> 5 & 0x7FFFF)
                if not max(o, c) < end <= min(o + 512, e): continue
                if not any(word(q) & 0xFFC0001F == 0x39400000 | w & 31 for q in range(o - 4, max(o - 36, s - 4), -4)): continue   # ldrb w, [n, #imm]
                span = range(o + 4, end, 4)
                if any(leaves(q, o, end) or word(q) & 0x0A000000 == 0x08000000 and not word(q) & 0x400000 and word(q) >> 5 & 31 == 31 for q in span): continue
                if any(word(q) & 0xFFFFFFE0 == 0x4E040C00 | r << 5 or word(q) & 0xFF80001F == 0xB9000000 | r or word(q) & 0xFFE0001F == 0xB8000000 | r for q in span):   # dup v.4s; str w
                    out[o] = 0x14000000 | end - o >> 2; break
    return sorted(out.items())


def patch_memory(rw):
    IMG, CODE_RANGES, md = rw.img, rw.code_ranges, rw.md
    stats, stat = rw.stats, rw.stat
    ORDERED = set(exclusive_order_sites(IMG, CODE_RANGES))   # changed_runs leaves these out: a cheat that writes over one runs its own instruction, which no site depends on
    for o in ORDERED:
        struct.pack_into('<I', IMG, o, struct.unpack_from('<I', IMG, o)[0] | 0x8000)   # ldxr → ldaxr, stxr → stlxr, ldxp → ldaxp, stxp → stlxp
    if ORDERED: stats['exclusive_ordered'] = len(ORDERED)
    for o, w in (found := store_load_sites(IMG, CODE_RANGES)): struct.pack_into('<I', IMG, o, w)
    if found: stats['store_load_ordered'] = len(found)
    for s, a, size in odd_sp_frames(IMG, CODE_RANGES, md):   # both immediates rounded up to 16 (odd_sp_frames)
        r = (size + 15) & ~15
        struct.pack_into('<I', IMG, s, sp_adjust(0xD10003FF, r)); struct.pack_into('<I', IMG, a, sp_adjust(0x910003FF, r))
        stat('sp_frame')
    for o, w in (found := fill_sites(IMG, CODE_RANGES)): struct.pack_into('<I', IMG, o, w)
    if found: stats['nan_fill_skipped'] = len(found)
    FLAG_STORES = sorted({*flag_store_sites(IMG, CODE_RANGES), *(rings := ring_sites(IMG, CODE_RANGES))})   # on the unchanged accesses; the barriers go in after the spin waits
    if rings: stats['ring_ordered'] = len(rings)
    rw.ordered = ORDERED   # changes to exclude from the cheat conflict table
    rw.flag_stores = FLAG_STORES   # insert barriers after spin copies have claimed their words
