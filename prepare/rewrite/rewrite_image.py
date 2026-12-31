"""One module's image, patch areas, thread slots and branches between them."""
import bisect
import os
import struct
import time

from nso_asm import ADDR, ADRP, B, LDRX, MRS_TPIDR, MRS_TPIDRRO

# Key page indices are fixed; the key page content is written by the loader as "actual key number × 8".
KEYS = {'K18': 508, 'KTLS': 509, 'KTLR': 510, 'KGATE': 511}
KEY_INDEX = {k: i for i, k in enumerate(('K18', 'KTLS', 'KTLR', 'KGATE'))}
REACH = (1 << 27) - 4


# Progress: "progress <done> 1000 <phase>" lines, the module's rewrite in thousandths, which pack_android.py --in-process (the phone's rewrite step) passes on to
# Prepare's bar. Each phase has a fixed share of the 1000 (PHASES: start, width), measured with one worker on large modules (docs/reference/packing.md
# "Prepare stays at 1 % while it rewrites the code"); a phase reports its own count inside its share. At most one line a second, plus each phase's start.
PHASES = {'load': (0, 30), 'x18': (30, 250), 'scan': (280, 80), 'functions': (360, 125), 'sites': (485, 15), 'spin': (500, 490), 'write': (990, 10)}


class Progress:
    def __init__(self):
        self.last = [0.0, -1]

    def __call__(self, phase, done=0, total=1):
        start, width = PHASES[phase]
        v = start + width * min(done, total) // max(total, 1)
        now = time.monotonic()
        if v == self.last[1] or (done and now - self.last[0] < 1.0): return
        self.last[:] = [now, v]
        print(f'progress {v} 1000 {phase}', flush=True)


class Rewrite:
    """One invocation. Scans read img, emitters append to the selected area and record loader metadata."""

    def __init__(self, name, outdir, target='apple', workers=1, progress=None):
        self.name, self.outdir, self.target, self.workers = name, outdir, target, workers
        self.progress = progress or Progress()
        self.shared_only = os.environ.get('DM_SHARED_PATCHES_ONLY') == '1'
        self.variant = os.environ.get('DM_PATCH_VARIANT', '')
        self.profile = os.path.basename(os.environ.get('DM_GAME', '').rstrip('/'))
        self.patch_front, self.patch_back = bytearray(), bytearray()
        self.patch = self.patch_front
        self.fix, self.gates, self.stats = [], [], {}   # key references, host returns and counts in emission order
        self._holes, self._hops = None, {}   # unused padding and branches already relayed through it

    def load(self, mod):
        self.mod = mod
        self.build_id = mod.build_id[:0x10].hex()
        bss = mod.bss
        # Every jump between the patch area and the code is a B (±128 MB). A patch area appended after the image (with bss) cannot reach the code when it would start beyond 112 MB (leaving 16 MB for the patch area): Metroid Dread's main has about 1.8 GB of bss (the engine's static heap); Engage's main starts its patch area at about 103 MB and keeps it after the image.
        # The patch area then sits FRONT bytes before the module base (PATCH_OFF is negative), and the output file holds only text + ro + data (FILE_IMAGE_LEN) followed by the patch area; the loader supplies zero pages for bss and the key page (IMAGE_SIZE is the whole image).
        # The key page stays after bss (the patch area reaches it through ADRP, ±4 GB). Modules below the limit produce output byte-identical to before
        NEAR_PATCH_OFF = ((((len(mod.image) + bss + 0x3FFF) & ~0x3FFF) + 0x4000 + 0xFFFF) & ~0xFFFF)   # where an appended patch area would start (as in the else branch below)
        FAR, FRONT = NEAR_PATCH_OFF > 0x7000000, 0x2000000
        # A text segment that ends within 32 MB of the ±128 MB reach (Monster Hunter Rise: 125.3 MB of text) puts the patch area right before the base instead. Its stubs follow the sites in address
        # order, so the last site's stub ends up about as far from it as the text is long. The first pass tries the gap that keeps every site in reach; when the patch area does not fit there
        # (Monster Hunter Rise: 3.6 MB), the rewriter runs again with exactly the size it needs (DM_PATCH_FRONT, set only by that rerun) and B() checks every branch
        BIG_TEXT = FAR and mod.text_end + FRONT > 0x8000000 - 0x10000
        # A text segment longer than the reach itself (EA SPORTS FC 27: 185.6 MB of text in main) leaves no gap before the base from which a B reaches its end, so the patch area is split in
        # two (TWO): the front area before the base takes the sites below SPLIT, the back area right after the image (after bss, the key page and the frame step page, at BACK_OFF) takes
        # the others. A site's stubs, and their branches back to it, stay in the area it belongs to; SPLIT keeps 1 MB of margin for a stub's exits past its site (a window's targets, a
        # switch's cases). The front area starts at 16 MB; when its sites need more, the rewriter runs again with exactly that size (DM_PATCH_FRONT), and B() checks every branch.
        # SPLIT is also no lower than the lowest site the back area reaches with the same margin (BACK_MIN): when ro, data and bss after the text are large (Hello Kitty Party Land: 151.8 MB
        # of text, 98 MB more before BACK_OFF), a 16 MB front area would hand the back area sites more than 128 MB below it, so the front area's first pass takes the gap up to BACK_MIN instead
        TWO = BIG_TEXT and mod.text_end > 0x8000000 - 0x10000
        # When BACK_MIN is beyond the front area's reach too (GAP: Resident Evil 4 v131072, 185 MB of text and 90 MB of ro, data and bss after it, so BACK_MIN is 148.5 MB), no split puts every site
        # in reach of its area: the front area keeps its 16 MB and its split, and the sites between the split and BACK_MIN take the back area, each branch that does not reach going through a hop
        # (reach_via(): one b in the alignment padding between two functions, within reach of both ends)
        BACK_MIN, GAP = 0, False   # TWO: BACK_OFF (set below) less the reach, plus the margin
        if TWO:
            BACK_MIN = ((((len(mod.image) + bss + 0x3FFF) & ~0x3FFF) + 0x8000 + 0xFFFF) & ~0xFFFF) - 0x8000000 + 0x100000
            GAP = BACK_MIN >= 0x8000000 - 0x200000
            FRONT = int(os.environ.get('DM_PATCH_FRONT', '0'), 0) or (0x1000000 if GAP else min(0x1000000, (0x8000000 - 0x100000 - BACK_MIN) & ~0xFFFF))
        elif BIG_TEXT: FRONT = int(os.environ.get('DM_PATCH_FRONT', '0'), 0) or (0x8000000 - 0x10000 - mod.text_end) & ~0xFFFF
        SPLIT = (0x8000000 - FRONT - 0x100000 if GAP else max(0x8000000 - FRONT - 0x100000, BACK_MIN)) if TWO else None
        IMG = mod.image
        ORIG_TEXT = bytes(IMG[:mod.text_end])   # the text as the file has it, before any cut or site: <name>.changed.tsv compares against it
        if not FAR: IMG.extend(bytes(bss))
        TEXT_END = mod.text_end
        RO_OFF, DATA_OFF = mod.segments[1][0], mod.segments[2][0]
        FILE_IMAGE_LEN = 0
        if FAR:
            FILE_IMAGE_LEN = (len(IMG) + 0x3FFF) & ~0x3FFF
            KEY_PAGE_OFF = (len(IMG) + bss + 0x3FFF) & ~0x3FFF
            IMAGE_SIZE, PATCH_OFF = KEY_PAGE_OFF + 0x4000, -FRONT
            BACK_OFF = (KEY_PAGE_OFF + 0x8000 + 0xFFFF) & ~0xFFFF if TWO else 0   # after the key page and the frame step page FRAME_STEP may take
            assert not TWO or BACK_OFF - 0x8000000 + 0x100000 == BACK_MIN, 'BACK_MIN and BACK_OFF disagree'
        else:
            KEY_PAGE_OFF = (len(IMG) + 0x3FFF) & ~0x3FFF
            IMG.extend(bytes(0x4000))
            PATCH_OFF = (len(IMG) + 0xFFFF) & ~0xFFFF
            IMAGE_SIZE = BACK_OFF = 0   # only the layout with the patch area before the base has them
        self.img, self.orig_text = IMG, ORIG_TEXT
        self.text_end, self.ro_off, self.data_off = TEXT_END, RO_OFF, DATA_OFF
        self.far, self.front, self.big_text, self.two, self.split = FAR, FRONT, BIG_TEXT, TWO, SPLIT
        self.file_image_len, self.image_size = FILE_IMAGE_LEN, IMAGE_SIZE
        self.key_page_off, self.patch_off, self.back_off = KEY_PAGE_OFF, PATCH_OFF, BACK_OFF
        self.patch_base = PATCH_OFF   # area emit writes into, changed by use_area

    def use_area(self, a):
        """Emit what follows into the patch area that reaches the code at offset a (TWO: the back area from SPLIT on)"""
        self.patch, self.patch_base = (self.patch_back, self.back_off) if self.two and a >= self.split else (self.patch_front, self.patch_off)

    def stat(self, k): self.stats[k] = self.stats.get(k, 0) + 1

    def here(self): return self.patch_base + len(self.patch)

    def emit(self, w, kind=None):
        if kind: self.fix.append((len(self.patch), kind))
        self.patch.extend(struct.pack('<I', w & 0xFFFFFFFF))

    def emit_key_addr(self, reg, kind):
        self.fix.append((len(self.patch), kind)); self.emit(ADRP(reg, self.here(), self.key_page_off)); self.emit(LDRX(reg, reg, KEY_INDEX[kind]))

    def emit_tp(self, reg):
        """reg = this thread's slot base (Targets in patch_nso.py): mrs tpidrro_el0, or on android mrs tpidr_el0; ldr reg,[reg,#0x10]"""
        if self.target == 'android': self.emit(MRS_TPIDR(reg)); self.emit(LDRX(reg, reg, 2))
        else: self.emit(MRS_TPIDRRO(reg))

    def emit_slot_addr(self, base, key_reg, kind):
        self.emit_key_addr(key_reg, kind); self.emit(ADDR(base, base, key_reg))

    def dis(self, w, addr):
        l = list(self.md.disasm(struct.pack('<I', w), addr)); assert len(l) == 1, hex(w)
        return l[0]

    # ---- Hops: branches beyond a b's reach (GAP above) ----
    # A branch between the code and a patch area that a b does not reach goes through a hop: a b written into a word of the text that no path runs, within reach of both ends, like a
    # linker's range extension thunk. Those words are alignment padding: the nop or zero words right before an unwind entry's start, after an instruction that ends every path through it
    # (b, br, ret, brk), and fewer bytes of them than the start's alignment, so they are only the padding that aligns it. One hop serves every branch to its target that it reaches.
    # Only a module with GAP needs one; any other module's branches all reach, so its output is unchanged

    def hop_holes(self):
        """The padding words that may hold a hop, in address order (the text as the file has it)"""
        out, data, orig = [], self.data_blocks, self.orig_text
        for s in self.starts:
            if s < 8 or s & 15: continue
            align, k = s & -s, s
            while k - 4 >= 0 and struct.unpack_from('<I', orig, k - 4)[0] in (0, 0xD503201F): k -= 4
            if k == s or s - k >= align or k < 4: continue
            p = struct.unpack_from('<I', orig, k - 4)[0]
            if not (p & 0xFC000000 == 0x14000000 or p & 0xFFFFFC1F in (0xD61F0000, 0xD65F0000) or p & 0xFFE0001F == 0xD4200000): continue
            if any(a < s and k < b for a, b in data): continue
            out.extend(range(k, s, 4))
        return out

    def reach_via(self, frm, to):
        """to when a b at frm reaches it, else a hop that does (and that reaches to)"""
        if -REACH - 4 <= to - frm <= REACH: return to
        for h in self._hops.get(to, ()):
            if abs(h - frm) <= REACH: return h
        if self._holes is None: self._holes = self.hop_holes()
        lo, hi = max(frm, to) - REACH, min(frm, to) + REACH
        i = bisect.bisect_left(self._holes, lo)
        if i == len(self._holes) or self._holes[i] > hi:   # none within reach of both ends: two hops, the first just past that stretch on frm's side (Minecraft: 16 MB without one)
            i -= frm < to; lo, hi = frm - REACH, frm + REACH
        assert 0 <= i < len(self._holes) and lo <= self._holes[i] <= hi, f'no padding word for a hop from {frm:#x} to {to:#x} (between {lo:#x} and {hi:#x})'
        h = self._holes.pop(i)
        assert self.img[h:h + 4] == self.orig_text[h:h + 4], f'hop {h:#x} was written by something else'
        struct.pack_into('<I', self.img, h, B(h, self.reach_via(h, to))); self._hops.setdefault(to, []).append(h); self.stat('hop')
        return h

    def bx(self, frm, to): return B(frm, self.reach_via(frm, to))

    def put_branch(self, at, to): struct.pack_into('<I', self.img, at, self.bx(at, to))
