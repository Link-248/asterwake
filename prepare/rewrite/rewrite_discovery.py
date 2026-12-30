"""Unwind starts, code ranges, and linear scans for rewrite sites and short backward branches."""
import re
import struct

import nso_code
from rewrite_workers import in_parallel

R18 = re.compile(r'\b[xw]18\b')
# Spin wait candidates (see rewrite_spin.py): backward direct branches (b, b.cond, cbz / cbnz, tbz / tbnz) at most SPIN_WIN bytes back, by target
SPIN_WIN, SPIN_TOPS = 512, {0x16, 0x17, 0x54, 0x34, 0x35, 0xB4, 0xB5, 0x36, 0x37, 0xB6, 0xB7}


def find_code(rw):
    import capstone
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
    IMG, TEXT_END = rw.img, rw.text_end
    NAME, WORKERS = rw.name, rw.workers
    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM); md.detail = True
    # ---- Function boundaries (eh_frame_hdr) ----
    m0 = struct.unpack_from('<I', IMG, 4)[0]
    assert IMG[m0:m0 + 4] == b'MOD0'
    ehs = m0 + struct.unpack_from('<i', IMG, m0 + 16)[0]
    def rd(o, enc):
        fmt, app = enc & 0xF, enc & 0x70
        v, sz = {0x3: (struct.unpack_from('<I', IMG, o)[0], 4), 0xB: (struct.unpack_from('<i', IMG, o)[0], 4),
                 0x4: (struct.unpack_from('<Q', IMG, o)[0], 8)}[fmt]
        if app == 0x10: v += o
        if app == 0x30: v += ehs
        return v, sz
    starts = set()
    # A module without the table (MOD0's eh_frame_hdr start and end are the same offset: a subsdk built outside Nintendo's SDK without one, as a code mod's subsdk1 for
    # Pokémon Brilliant Diamond) has no function starts to read; the bytes at ehs are then MOD0 itself, and reading them as a table stopped the rewrite (KeyError: 15).
    # func_range() works without starts
    if struct.unpack_from('<i', IMG, m0 + 16)[0] != struct.unpack_from('<i', IMG, m0 + 20)[0]:
        _, penc, cenc, tenc = IMG[ehs:ehs + 4]
        o = ehs + 4
        _, s = rd(o, penc); o += s
        nfde, s = rd(o, cenc); o += s
        for _ in range(nfde):
            a, s = rd(o, tenc); o += s
            _, s = rd(o, tenc); o += s
            starts.add(a)
    starts = sorted(x for x in starts if x < TEXT_END)

    # ---- Linear scan to find all rewrite points (not relying on register read/write reports) ----
    # Data blocks in the text (nso_code.py: Absolum's main starts with 1.7 MB of them) are not code: words there that read as rewrite sites are left alone
    def native_scanner():
        try:
            import rewrite_scan
            return rewrite_scan.load(IMG, WORKERS)
        except (OSError, ImportError, AttributeError, capstone.CsError) as exc:
            print(f'{NAME}: using Python scan: {exc}', flush=True)
            return None

    native = native_scanner()
    if native: print(f'{NAME}: native scan enabled ({native.workers} lanes)', flush=True)
    DATA_BLOCKS = nso_code.data_blocks(IMG, TEXT_END, md, native.undecodable if native else None)
    CODE_RANGES = list(zip([0] + [e for _, e in DATA_BLOCKS], [s for s, _ in DATA_BLOCKS] + [TEXT_END]))
    rw.starts, rw.data_blocks = starts, DATA_BLOCKS   # unwind boundaries and gaps for function analysis and hops
    rw.md, rw.native, rw.code_ranges = md, native, CODE_RANGES   # decoder and scan inputs for this image


class X18Scan:
    def __init__(self, img):
        from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
        self.img = img
        self.md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)   # no details: the x18 scan reads only the operand text

    def __reduce__(self):
        # Spawn opens its own Capstone handle. Fork inherits the read-only image.
        return X18Scan, (self.img,)

    def __call__(self, lo, hi):
        """offsets in [lo, hi) of the instructions whose operands name x18 / w18 (as has18). Decoded 16 KB at a time without details, going on after a word capstone cannot decode:
        a third of the time of decoding one word at a time with details (Paper Mario: The Thousand-Year Door main, 437 sites in 300,000 words either way)"""
        IMG, md_lite = self.img, self.md
        search = R18.search
        out, a = set(), lo
        while a < hi:
            end = min(hi, a + 0x4000); last = a - 4
            for addr, size, mn, op in md_lite.disasm_lite(bytes(IMG[a:end]), a):
                last = addr
                if search(op): out.add(addr)
            a = last + 4 if last + 4 >= end else last + 8   # the chunk is done, or the word after the last decoded one is no instruction
        return out


def find_x18_words(rw):
    """Scan all the code, in 1 MB pieces"""
    pieces = []
    for start, end in rw.code_ranges:
        for lo in range(start, end, 0x100000):
            pieces.append((lo, min(lo + 0x100000, end)))
    words = set()
    for found in in_parallel(X18Scan(rw.img), pieces, 'x18', workers=rw.workers, progress=rw.progress):
        words |= found
    return words


def find_sites(rw):
    IMG, native, CODE_RANGES, progress = rw.img, rw.native, rw.code_ranges, rw.progress
    progress('x18')
    if native:
        x18, scan_sites = native.words(CODE_RANGES, progress)
    else:
        x18 = find_x18_words(rw)
        scan_sites = (o for s, e in CODE_RANGES for o in range(s, e, 4))
    kinds = {}
    spin_cand = {}
    unpack_from, spin_tops, spin_win = struct.unpack_from, SPIN_TOPS, SPIN_WIN
    progress('scan')
    SCAN_WORDS = sum(e - s for s, e in CODE_RANGES) // 4 or 1
    for n_scan, o in enumerate(scan_sites):
        if not n_scan & 0xFFFFF: progress('scan', n_scan, SCAN_WORDS)
        w = unpack_from('<I', IMG, o)[0]
        if w >> 24 in spin_tops:
            t = w >> 24
            if t in (0x16, 0x17): d = ((w & 0x3FFFFFF) - (1 << 26)) * 4
            elif t & 0x7E == 0x36: d = (((w >> 5) & 0x3FFF) - (1 << 14)) * 4 if w & 0x40000 else 4
            elif t == 0x54: d = (((w >> 5) & 0x7FFFF) - (1 << 19)) * 4 if w & 0x800000 and not w & 0x10 else 4
            else: d = (((w >> 5) & 0x7FFFF) - (1 << 19)) * 4 if w & 0x800000 else 4
            if -spin_win <= d <= 0: spin_cand.setdefault(o + d, []).append(o)
        if w & 0xFFE0001F == 0xD4000001: kinds[o] = ('svc', (w >> 5) & 0xFFFF); continue
        if w & 0xFFFFFFE0 == 0xD53BD040: kinds[o] = ('tpidr_r', None); continue
        if w & 0xFFFFFFE0 == 0xD51BD040: kinds[o] = ('tpidr_w', None); continue
        if w & 0xFFFFFFE0 == 0xD53BD060: kinds[o] = ('tpidrro_r', None); continue
        if w & 0xFFFFFFE0 == 0xD53BE020: kinds[o] = ('cntpct', w & 31); continue
        if w & 0xFFFFFFE0 == 0xD53BE040: kinds[o] = ('cntvct', w & 31); continue
        # mrs xN, ctr_el0 (cache type): the Apple kernel does not expose it to user mode (SIGILL); SDK 16's nn::os::FlushDataCache reads it for the cache line size
        if w & 0xFFFFFFE0 == 0xD53B0020: kinds[o] = ('ctr', w & 31); continue
        # sub sp, sp, xN (extended register, LSL #0): sp may end up misaligned, which Horizon allows and Apple's kernel does not (site_sp_align); with x18 it is an x18 site (site_sp)
        if w & 0xFFE0FFFF == 0xCB2063FF and (w >> 16) & 31 != 18: kinds[o] = ('sp_align', (w >> 16) & 31); continue
        if o in x18: kinds[o] = ('x18', None)

    rw.kinds = kinds   # offset to (site kind, operand), in scan order
    rw.spin_cand = spin_cand   # potential spin heads and their back-edges, checked after stubs
