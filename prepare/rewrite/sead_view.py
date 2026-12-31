#!/usr/bin/env python3
"""Places in main of games made with Nintendo's own engine libraries (sead, nn::ui2d), found by their code, without a build ID or a title. patch_nso.py puts observation gates on them.

lens_sites: every matrix computation of a sead::PerspectiveProjection. The object holds near and far at +0x98 / +0x9c, the angle, its half's sine, cosine and tangent at +0xa0..+0xac, the aspect
at +0xb0 and the offset at +0xb4 / +0xb8 (the same in every game seen). A site is the pair load of tangent and aspect (ldp sT, sA, [xN, #0xac]) with near, far and the offset of
the same object loaded within WINDOW instructions on the same path, no load of that object across a field's edge, and a division after it. The gate goes on the next instruction: the callback
(runtime/extras/sead_wide.c) changes the two registers and the object, so the 3D cameras follow the picture's shape.
Found, each checked by disassembly (2026-12-25): The Legend of Zelda: Ocarina of Time v131072, exactly the four computations its profile names by address; Mario Kart World 1.8.0,
three; Kirby Air Riders, Red Dead Redemption and Super Mario Galaxy (other engines), none.
ui_sites: nn::ui2d's copies of a layout's projection, for panes that cover the whole canvas: the draw and the text setup before their call of the matrix getter, and the product made
on the CPU. SDK code, the same words in Mario Kart World and Mario Tennis Fever.
step_site: the frame function of the framework that runs whole 1/60 s steps (hle_fpslock.c steps_tick): it loads its mode, takes the count that follows it as a float when the mode
is 0, against 60.0f, and stores it again. Found: Mario Kart World 1.8.0 (main+0x69cc54), none in the others.
Usage on its own: sead_view.py <decompressed image .bin> [text end]"""
import re
import struct

WINDOW = 40
LDP_AC = re.compile(rb'[\x00-\xff][\x80-\xff]\x55\x2d', re.S)   # ldp st, st2, [xn, #0xac]
MOV_60F = re.compile(rb'[\x00-\x1f]\x4e\xa8\x52', re.S)         # movz wd, #0x4270, lsl #16 (60.0f)
LENS = {0x98, 0x9c, 0xac, 0xb0, 0xb4}   # (the second offset may already be in a register: a camera moved by part of a pixel each frame)
EDGES = ((0x94, 0x98), (0x9c, 0xa0), (0xa8, 0xac), (0xb0, 0xb4), (0xb8, 0xbc))   # a pair load across one reads another kind of object
GETTER = struct.pack('<5I', 0xad408400, 0xad418c02, 0xad000420, 0xad010c22, 0xd65f03c0)   # nn::ui2d::DrawInfo's projection, +0x10..+0x4f, copied to [x1]
UI_DRAW, UI_TEXT = 0xbd00df20, 0xa90d22c8   # str s0, [x25, #0xdc] / stp x8, x8, [x22, #0xd0]: the words before the two calls
UI_ROWS = struct.pack('<2I', 0xad4092a0, 0x4f809027)   # ldp q0, q4, [x21, #0x10]; fmul v7.4s, v1.4s, v0.s[0]


def _words(img, lo, hi): return struct.unpack_from(f'<{hi - lo}I', img, lo * 4)


def _find(pat, img, end):
    """Word offsets of a pattern (a compiled one or bytes) in the text"""
    if isinstance(pat, bytes): pat = re.compile(re.escape(pat), re.S)
    at = 0
    while (m := pat.search(img, at, end)):
        if m.start() % 4 == 0: yield m.start()
        at = m.start() + 1


def _s_load(u):
    """(base, {offset: register}) of a load of one or two s registers"""
    if u & 0xffc00000 == 0x2d400000:
        o = ((u >> 15 & 0x7f ^ 0x40) - 0x40) * 4
        return u >> 5 & 31, {o: u & 31, o + 4: u >> 10 & 31}
    if u & 0xffc00000 == 0xbd400000: return u >> 5 & 31, {(u >> 10 & 0xfff) * 4: u & 31}
    return 31, {}


def _leaves(u): return u >> 26 == 5 or u & 0xfe1f0000 == 0xd61f0000   # b, br, ret (with and without authentication): the code after it is another path's


def lens_sites(img, text_end):
    """[(offset of the gate, object register, tangent's and aspect's s registers)]"""
    out = []
    for off in _find(LDP_AC, img, text_end):
        i = off // 4
        lo, hi = max(0, i - WINDOW), min(text_end // 4, i + WINDOW + 1)
        w = _words(img, lo, hi)
        base, regs = _s_load(w[i - lo])
        if base > 28 or i + 1 >= hi: continue
        a = next((k + 1 for k in range(i - lo - 1, -1, -1) if _leaves(w[k])), 0)
        z = next((k for k in range(i - lo + 1, len(w)) if _leaves(w[k])), len(w))
        got, clash = set(), False
        for u in w[a:z]:
            b, f = _s_load(u)
            if b == base:
                got |= set(f); clash |= tuple(sorted(f)) in EDGES
        if clash or not LENS <= got or not any(u & 0xffe0fc00 == 0x1e201800 for u in w[i - lo + 1:z]): continue
        out.append((off + 4, base, regs[0xac], regs[0xb0]))
    return out


def ui_sites(img, text_end):
    """[(offset of the gate, 'draw' | 'text' | 'rows')]; none unless the getter is there once and each kind at most once"""
    getters = list(_find(GETTER, img, text_end))
    if len(getters) != 1: return []
    out = []
    for word, kind in ((UI_DRAW, 'draw'), (UI_TEXT, 'text')):
        for off in _find(struct.pack('<I', word), img, text_end - 4):
            bl, = struct.unpack_from('<I', img, off + 4)
            if bl >> 26 == 0x25 and off + 4 + ((bl & 0x3ffffff ^ 0x2000000) - 0x2000000) * 4 == getters[0]: out.append((off, kind))
    out += [(off + 4, 'rows') for off in _find(UI_ROWS, img, text_end)]
    kinds = [k for _, k in out]
    return out if len(kinds) == len(set(kinds)) else []


def step_site(img, text_end):
    """(offset of the load of the mode, the framework's register, the mode's offset; the count follows it), or None: not exactly one"""
    hits = set()
    for off in _find(MOV_60F, img, text_end):
        i = off // 4
        lo, hi = max(0, i - 8), min(text_end // 4, i + 48)
        w = _words(img, lo, hi)
        for k in range(1, i - lo):
            u = w[k]
            if u >> 24 != 0x35 or w[k - 1] & 0xffc00000 != 0xb9400000 or w[k - 1] & 31 != u & 31: continue   # ldr wM, [xC, #mode]; cbnz wM
            c, mode = w[k - 1] >> 5 & 31, (w[k - 1] >> 10 & 0xfff) * 4
            count = (mode // 4 + 1) << 10 | c << 5
            loads = [n for n in range(k + 1, i - lo) if w[n] & ~31 == 0xbd400000 | count]                    # ldr sN, [xC, #mode + 4], and scvtf of it
            if c > 28 or len(loads) != 1: continue
            s = w[loads[0]] & 31
            if not any(x & ~31 == 0x5e21d800 | s << 5 for x in w[loads[0] + 1:]): continue
            if sum(x & ~31 == 0xb9000000 | count for x in w[loads[0] + 1:]) < 2: continue                   # str wN, [xC, #mode + 4]: the pick, and 1 when it is out of range
            hits.add(((lo + k - 1) * 4, c, mode))
    return hits.pop() if len(hits) == 1 else None


if __name__ == '__main__':
    import sys
    data = open(sys.argv[1], 'rb').read()
    end = int(sys.argv[2], 0) if len(sys.argv) > 2 else len(data)
    print('lens', [(hex(o), *r) for o, *r in lens_sites(data, end)])
    print('ui', [(hex(o), k) for o, k in ui_sites(data, end)])
    print('steps', step_site(data, end))
