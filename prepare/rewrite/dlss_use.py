#!/usr/bin/env python3
"""Does a module's code use the console's DLSS? For the pack's `dlss` row (prepare/pack/pack_android.py), so that a game without a profile has its upscaler's choices before its first start.

Every Switch 2 game's NVN loader fetches all of NVN by name, DLSS too, and keeps each pointer in a global, so the names say nothing. What counts is code elsewhere that loads one of
the pointers an evaluation cannot do without (its colour picture, its jitter). Read from the rewritten module: neither the loader nor these loads are sites the rewriter changes.
Red Dead Redemption: used. Mario Kart World, Kirby Air Riders and a third game whose loaders have all 58 names: not used. A game that reaches its pointers in another way is missed; the
launcher then learns it when the game first draws with DLSS (Profile.dlssSeen).

Usage: dlss_use.py <image>..."""
import re, struct, sys

NAMES = b'nvnDlssParametersSetInputColor', b'nvnDlssParametersSetJitterOffset'
LOADER = 0x3000   # a load this near the fetch is the loader's own, or a wrapper beside it that nothing need call
BACK = 600        # words between a page's adrp and its use


def _page(w, pc):   # adrp's page
    imm = (w >> 5 & 0x7ffff) << 2 | w >> 29 & 3
    return (pc & ~0xfff) + ((imm - (1 << 21) if imm >> 20 else imm) << 12)


def _base(word, i, reg):
    """The page the last adrp before word i gave the register, None when something else gave it its value or it is not in sight"""
    for k in range(i - 1, max(i - BACK, -1), -1):
        w = word(k)
        if w == 0xd65f03c0: return None
        if w & 31 != reg: continue
        if w & 0x9f000000 == 0x90000000: return _page(w, k * 4)
        if w & 0xffc00000 in (0xf9400000, 0x91000000) or w & 0xffe0ffe0 == 0xaa0003e0: return None
    return None


def _uses(img, word, at):
    """Every 64-bit load from the address, through a page set before it"""
    off = at & 0xfff
    if off & 7: return
    v = 0xf9400000 | off // 8 << 10
    b = v.to_bytes(4, 'little')
    for m in re.finditer(b'(?s)(?=.[%s]%s)' % (b''.join(b'\\x%02x' % (b[1] | r) for r in range(4)), re.escape(b[2:])), img):
        if m.start() & 3: continue
        i = m.start() // 4
        if _base(word, i, word(i) >> 5 & 31) == at & ~0xfff: yield i * 4


def _slot(word, i, n):
    """The global the pointer fetched by the call after word i goes to (or the GOT entry that names it): blr, then str x0 off a page or through a GOT entry"""
    call = next((k for k in range(i + 1, min(i + 8, n)) if word(k) & 0xfffffc1f == 0xd63f0000 or word(k) >> 26 == 0x25), None)
    if call is None: return None
    for k in range(call + 1, min(call + 12, n)):
        w = word(k)
        if w & 0xffc0001f != 0xf9000000: continue
        reg = w >> 5 & 31
        for j in range(k - 1, call, -1):
            x = word(j)
            if x & 0xffc0001f == 0xf9400000 | reg:   # ldr reg, [page, #GOT entry]
                page = _base(word, j, x >> 5 & 31)
                return None if page is None else page + (x >> 10 & 0xfff) * 8
        page = _base(word, k, reg)
        return None if page is None else page + (w >> 10 & 0xfff) * 8
    return None


def uses_dlss(img):
    img = bytes(img); n = len(img) // 4
    word = lambda k: struct.unpack_from('<I', img, k * 4)[0]
    for name in NAMES:
        s = img.find(b'\0' + name + b'\0') + 1
        while s:
            add = struct.pack('<I', 0x91000000 | (s & 0xfff) << 10 | 1 << 5 | 1)   # add x1, x1, #name
            a = img.find(add)
            while a >= 0:
                if not a & 3 and _base(word, a // 4, 1) == s & ~0xfff:
                    slot = _slot(word, a // 4, n)
                    if slot is not None and any(abs(u - a) > LOADER for u in _uses(img, word, slot)): return True
                a = img.find(add, a + 1)
            s = img.find(b'\0' + name + b'\0', s) + 1
    return False


if __name__ == '__main__':
    for f in sys.argv[1:]: print(f, 'uses DLSS' if uses_dlss(open(f, 'rb').read()) else 'does not use DLSS')
