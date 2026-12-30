"""rewrite_memory.py's searches for task rings without barriers (ring_sites) and for allocators that fill new blocks with a test pattern (fill_sites), on hand-assembled words, without game files."""
from pathlib import Path
import sys
import struct
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
from rewrite_memory import ring_sites, fill_sites

NOP, BL, DMB_ISH = 0xD503201F, 0x94000010, 0xD5033BBF
le = lambda *hexes: tuple(struct.unpack('<I', bytes.fromhex(h))[0] for h in hexes)
# Batman: Arkham Knight 1.0.5 main+0xc5ae20: ldr w10,[x19,#0x18] (assumed); then the words of its patches.py; str w8,[x19,#0x18]
PUSH = (0xB9401A6A, *le('4a3d4092', '28792af8', '681a40b9', '08050011'), 0xB9001A68)
# main+0xc5ab7c on: ldr w9,[x19,#0x18]; ldr w8,[x19,#0x1c]; cmp w9,w8; b.eq (these four assumed); ldr x8,[x19]; nop (unknown); the words of its patches.py; ldr x8,[x8,x9,lsl #3]
POP = (0xB9401A69, 0xB9401E68, 0x6B08013F, 0x54000140, *le('680240f9'), NOP, *le('691e40b9', '293d4092'), 0xF8697908)
# ldrb w8,[x20,#9]; cbnz w8,+9; cbz x19,+8; mov w9,#0x7fbfffff; dup v0.4s,w9; str q0,[x10],#0x10; subs x11,x11,#1; b.ne -2; str w9,[x10]; nop; the end
FILL = (0x39402688, 0x35000128, 0xB4000113, 0x12B00809, 0x4E040D20, 0x3C810540, 0xF100056B, 0x54FFFFC1, 0xB9000149, NOP, NOP)

def run(find, w):
    code = b''.join(struct.pack('<I', x) for x in w)
    return find(code, [(0, len(code))])
def swap(w, i, *new): return (*w[:i], *new, *w[i + 1:])

class Rings(unittest.TestCase):
    def test_batman_push_and_pop_found(self):
        self.assertEqual(run(ring_sites, (NOP, *PUSH, NOP, *POP)), [12, 32])   # the item's store, the tail's load

    def test_other_shapes_left_alone(self):
        for name, w in (('push: index not masked', swap(PUSH, 1, NOP)), ('push: count from elsewhere', swap(swap(PUSH, 0, NOP), 3, NOP)), ('push: not plus one', swap(PUSH, 4, 0x11000908)),
                        ('push: barrier there', swap(PUSH, 3, DMB_ISH, PUSH[3])), ('push: call between', swap(PUSH, 3, BL, PUSH[3])),
                        ('pop: index not masked', swap(POP, 7, NOP)), ('pop: one counter', swap(POP, 0, NOP)), ('pop: no empty test', swap(POP, 3, NOP)),
                        ('pop: barrier there', swap(POP, 4, DMB_ISH, POP[4])), ('pop: another object', swap(POP, 5, 0xF9400013))):
            self.assertEqual(run(ring_sites, w), [], name)

class Fills(unittest.TestCase):
    def test_check_becomes_its_own_branch(self):
        self.assertEqual(run(fill_sites, (NOP, *FILL)), [(8, 0x14000009)])
        for old, new in (('a8050035', '2d000014'), ('28050035', '29000014'), ('68050035', '2b000014')):   # the five checks of Kirby and the Forgotten Land - Nintendo Switch 2 Edition 1.1.0
            c, b = le(old, new); n = c >> 5 & 0x7FFFF
            self.assertEqual(run(fill_sites, (FILL[0], c, *FILL[3:5], *[NOP] * n)), [(4, b)])

    def test_other_shapes_left_alone(self):
        for name, w in (('no byte tested', swap(FILL, 0, NOP)), ('another constant', swap(FILL, 3, 0x12B00829)), ('call inside', swap(FILL, 9, BL)), ('return inside', swap(FILL, 9, 0xD65F03C0)),
                        ('way out', swap(FILL, 2, 0xB4000213)), ('stack store', swap(FILL, 9, 0xF90003E9)), ('constant not stored', swap(swap(FILL, 4, NOP), 8, NOP))):
            self.assertEqual(run(fill_sites, w), [], name)

class Rewriter(unittest.TestCase):
    def test_whole_rewrite_counts_the_sites(self):
        from prepare.tests.test_exclusive_windows import ExclusiveWindows
        ret = 0xD65F03C0
        run, _ = ExclusiveWindows().rewrite({0x100: [*PUSH, ret], 0x200: [*POP, *[NOP] * 6, ret], 0x300: [*FILL, ret]})
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        for want in ("'nan_fill_skipped': 1", "'ring_ordered': 2", "'flag_store_ordered': 2"): self.assertIn(want, run.stdout)

if __name__ == '__main__':
    unittest.main()
