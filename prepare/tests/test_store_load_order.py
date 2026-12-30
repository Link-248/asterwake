"""rewrite_memory.py's search for plain loads that must not pass a store-release (store_load_sites), on words assembled by hand, without game files."""
from pathlib import Path
import sys
import struct
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
from rewrite_memory import store_load_sites as find

NOP = 0xD503201F
STLR, ADD, LDR = 0x889FFD19, 0x91020268, 0xB9400108   # stlr w25,[x8]; add x8,x19,#0x80; ldr w8,[x8] (Pokemon Mystery Dungeon DX 1.0.0 main+0x1684438, a reader going to sleep)
LDAR = 0x88DFFD08                                      # ldar w8,[x8]
CMP, BEQ, CBZ = 0x6B08035F, 0x540001A0, 0x34000188
def sites(*w): return find(b''.join(struct.pack('<I', x) for x in w), [(0, 4 * len(w))])

class StoreLoadOrder(unittest.TestCase):
    def test_reader_going_to_sleep(self):
        self.assertEqual(sites(STLR, ADD, LDR, CMP, BEQ), [(8, LDAR)])

    def test_every_size_keeps_its_registers(self):
        for ldr, ldar in ((0x39400041, 0x08DFFC41), (0x79400041, 0x48DFFC41), (0xB9400041, 0x88DFFC41), (0xF9400041, 0xC8DFFC41)):   # ldrb, ldrh, ldr w1, ldr x1 of [x2]
            self.assertEqual(sites(STLR, ldr), [(4, ldar)])

    def test_a_forward_condition_does_not_end_the_search(self):   # the third load of the stream reader and writer: stlr; cmp; b.eq; ldr x8,[sp,#0x18]; ldr w8,[x8]
        self.assertEqual(sites(STLR, CMP, BEQ, 0xF9400FE8, LDR, CBZ), [(16, LDAR)])

    def test_only_the_first_load(self):   # the load-acquire keeps the later ones behind it
        self.assertEqual(sites(STLR, LDR, LDR), [(4, LDAR)])

    def test_what_orders_or_leaves_ends_the_search(self):
        for name, w in {'dmb ish': 0xD5033BBF, 'ldar': LDAR, 'ldaxr w10,[x9]': 0x885FFD2A, 'bl': 0x94000001, 'b': 0x14000001, 'blr x8': 0xD63F0100, 'ret': 0xD65F03C0}.items():
            self.assertEqual(sites(STLR, w, LDR), [], name)
        self.assertEqual(sites(STLR, 0xD5033ABF, LDR), [(8, LDAR)])   # dmb ishst orders stores only

    def test_left_alone(self):
        self.assertEqual(sites(NOP, LDR), [])                         # no store-release before it
        self.assertEqual(sites(STLR, 0xB9408268), [])                 # ldr w8,[x19,#0x80]: ldar takes no offset
        self.assertEqual(sites(STLR, 0xFD400041), [])                 # ldr d1,[x2]
        self.assertEqual(sites(STLR, *[NOP] * 8, LDR), [])            # too far away
        self.assertEqual(find(struct.pack('<3I', STLR, NOP, LDR), [(0, 4), (8, 12)]), [])   # data between two code ranges


if __name__ == '__main__':
    unittest.main()
