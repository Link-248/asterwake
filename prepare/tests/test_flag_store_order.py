"""rewrite_memory.py's search for flag stores that need a barrier before a load-acquire (flag_store_sites), on hand-assembled words, without game files."""
from pathlib import Path
import sys
import struct
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
from rewrite_memory import flag_store_sites

NOP, DMB_ISH, BL, RET = 0xD503201F, 0xD5033BBF, 0x94000010, 0xD65F03C0
MOV1, STRB, LDAR, CMP2, BNE = 0x52800029, 0x39083109, 0x88DFFD28, 0x7100091F, 0x540000C1   # mov w9,#1; strb w9,[x8,#0x20c]; ldar w8,[x9]; cmp w8,#2; b.ne
# Trinity's completer (Pokémon Scarlet 1.0.0 main+0x28f872c): its strb is word 5
TRINITY = (0xA9BE7BFD, 0xA9014FF4, 0x910003FD, 0xF940F408, MOV1, STRB, 0x39483509, 0x340000C9, 0xF9400D14, 0x91145289, LDAR, CMP2, BNE)

def hits(*w, ranges=None):
    code = b''.join(struct.pack('<I', x) for x in w)
    return flag_store_sites(code, ranges or [(0, len(code))])

class Search(unittest.TestCase):
    def test_trinity_found_every_time(self):
        self.assertEqual(hits(NOP, *TRINITY, RET, *TRINITY), [24, 80])

    def test_other_registers_offsets_and_zero_found(self):
        self.assertEqual(hits(0x52800034, 0xB9001274, 0x91004275, 0x88DFFEB6, 0x35000056), [4])   # mov w20,#1; str w20,[x19,#0x10]; add x21,x19,#0x10; ldar w22,[x21]; cbnz w22
        self.assertEqual(hits(0xF900027F, 0xC8DFFD28, 0xB4000048), [0])                             # str xzr,[x19]; ldar x8,[x9]; cbz x8

    def test_other_shapes_left_alone(self):
        for name, w in (('value not constant', (0xF9400009, STRB, LDAR, CMP2, BNE)),                # ldr x9,[x0]
                        ('constant overwritten', (MOV1, 0xF9400009, STRB, LDAR, CMP2, BNE)),
                        ('stack store', (MOV1, 0x390023E9, LDAR, CMP2, BNE)),
                        ('barrier there', (MOV1, STRB, DMB_ISH, LDAR, CMP2, BNE)),
                        ('store-release between', (MOV1, STRB, 0x889FFD09, LDAR, CMP2, BNE)),        # stlr w9,[x8]
                        ('call between', (MOV1, STRB, BL, LDAR, CMP2, BNE)),
                        ('no branch', (MOV1, STRB, LDAR, NOP, NOP, NOP, NOP)),
                        ('atomic update', (MOV1, STRB, LDAR, 0x885FFD2A, CMP2, BNE)),                # ldaxr w10,[x9]
                        ('static guard', (MOV1, STRB, 0x08DFFD28, 0x36000048)),                      # ldarb w8,[x9]; tbz w8,#0
                        ('too far', (MOV1, STRB, *[NOP] * 10, LDAR, CMP2, BNE))):
            self.assertEqual(hits(*w), [], name)

    def test_range_is_respected(self):
        self.assertEqual(hits(*TRINITY, ranges=[(24, 52)]), [])

if __name__ == '__main__':
    unittest.main()
