#!/usr/bin/env python3
"""The movie library's enhancement network (nn::ndve, linked into a game's main): patch_nso.py --target android makes its pack support no film size, so a game shows the decoded picture.
The Vulkan replay leaves the network's compute shaders out (vka_draw.c vka_is_ndve_key: 318 ms of the GPU a frame on an AYN Thor), but the network writes the picture the game then
draws, so its films were black. A game first asks the library for the film sizes a pack supports (the function reads the pack's magic, version and record count, writes a size a record
and returns the count) and plays a film of any other size as it is decoded. So that function returns no size, after its own checks of the pack.
Found by its code, without a build ID: the pack's magic 'NDVE' as a constant, the count's load from the pack's +0x14, cbz on it to the end, and the end's mov w0, count. The library's
other reader of the header, which makes the network, does not return the count. It fails closed: the magic with no such place, or several, is a [RED] reason and no cut.
Usage on its own: movie_network.py <module>... (what it finds in each)"""
import struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)

MAGIC_LO = struct.pack('<I', 0x528889C0)[1:]   # movz wD, #0x444e ('ND'), without the byte that holds D
MAGIC_HI = 0x72A8AAC0                          # movk wD, #0x4556, lsl #16 ('VE')
WINDOW = 4 * 48                                # the function's checks and its cbz lie this close behind the magic (26 instructions in SDK 22)

def places(img, text_end):
    """(offsets of the magic, [(cbz, end, the count's register)])"""
    word = lambda a: struct.unpack_from('<I', img, a)[0]
    magics, out = [], set()
    at = img.find(MAGIC_LO, 0, text_end)
    while at >= 0:
        o, at = at - 1, img.find(MAGIC_LO, at + 1, text_end)
        if o & 3 or word(o) & ~31 != 0x528889C0: continue
        d = word(o) & 31
        if not any(word(p) == MAGIC_HI | d for p in range(o + 4, min(o + 20, text_end - 3), 4)): continue
        magics.append(o)
        counts = set()
        for p in range(o + 4, min(o + WINDOW, text_end - 3), 4):
            w = word(p)
            if w & 0xFFFFFC00 == 0xB9401400: counts.add(w & 31); continue          # ldr wN, [xM, #0x14]
            if w & 0xFF800000 != 0x34000000 or w & 31 not in counts: continue      # cbz wN, forwards
            end = p + ((w >> 5 & 0x7FFFF) << 2)
            hit = [q for q in range(end, min(end + 16, text_end - 3), 4) if word(q) == 0x2A0003E0 | (w & 31) << 16]   # mov w0, wN
            if hit: out.add((p, end, hit[0], w & 31))   # (a set: two readers side by side both reach it)
    return magics, sorted(out)

def find(img, text_end):
    """([(offset, original bytes hex, new bytes hex, reason)], reason); the reason starts '[RED] ' when the library is there but its size list is not"""
    magics, found = places(img, text_end)
    if not magics: return [], 'no film enhancement network'
    if len(found) != 1: return [], f'[RED] film enhancement network at {", ".join(hex(m) for m in magics)}: {len(found)} places return its film sizes, not one'
    cbz, end, ret, n = found[0]
    why = 'film enhancement network: its pack supports no film size, the game shows the decoded picture (movie_network.py)'
    return [(cbz, struct.pack('<I', struct.unpack_from('<I', img, cbz)[0]).hex(), struct.pack('<I', 0x14000000 | (end - cbz) >> 2).hex(), why),
            (ret, struct.pack('<I', 0x2A0003E0 | n << 16).hex(), struct.pack('<I', 0x2A1F03E0).hex(), why)], f'{why}: {cbz:#x}, {ret:#x}'

if __name__ == '__main__':
    import nso
    for path in sys.argv[1:]:
        m = nso.cli_read(path)
        cuts, why = find(bytes(m.image), m.text_end)
        print(f'{path}: {why}'); [print(f'  {o:#x} {a} -> {b}') for o, a, b, _ in cuts]
