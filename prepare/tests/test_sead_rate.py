"""sead's frame-rate controller found without a build ID (prepare/rewrite/nso_code.py sead_find) on synthetic images, no game files: the controller's sdiv of 60 by its interval in the forms
the Switch 2 mains have (the quotient in the dividend's register, Donkey Kong Bananza; in another, The Legend of Zelda: Ocarina of Time and Splatoon Raiders), inside a function
the unwind table bounds that also has the clamp's ldp of the controller, 60.0f and an fcvtzs; anything less, or two of them, gates nothing."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import nso_code

RET, NOP = 0xd65f03c0, 0xd503201f
FN, FN2, TEXT = 0x1000, 0x2000, 0x4000


def unwind(text, functions, mod0=0xe00):
    """MOD0 and an .eh_frame_hdr in text describing the functions (as test_il2cpp_sym.unwind: a zR CIE, pcrel/sdata4 PCs)"""
    ehs, cie = mod0 + 0x40, mod0 + 0x100
    struct.pack_into('<I', text, 4, mod0)
    text[mod0:mod0 + 4] = b'MOD0'
    struct.pack_into('<ii', text, mod0 + 0x10, ehs - mod0, ehs + 12 + len(functions) * 8 - mod0)
    text[ehs:ehs + 4] = bytes((1, 0x1b, 3, 0x3b))
    struct.pack_into('<iI', text, ehs + 4, cie - (ehs + 4), len(functions))
    struct.pack_into('<II', text, cie, 16, 0)
    text[cie + 8:cie + 17] = b'\x01zR\0\x04\x78\x1e\x01\x1b'
    for i, (start, end) in enumerate(functions):
        fde = cie + 0x40 + i * 24
        struct.pack_into('<ii', text, ehs + 12 + i * 8, start - ehs, fde - ehs)
        struct.pack_into('<IIiI', text, fde, 16, fde + 4 - cie, start - (fde + 8), end - start)


def ldr_w(t, n, off): return 0xB9400000 | (off // 4) << 10 | n << 5 | t
def str_w(t, n, off): return 0xB9000000 | (off // 4) << 10 | n << 5 | t
def sdiv(d, n, m): return 0x1AC00C00 | m << 16 | n << 5 | d
def mov60(d): return 0x52800780 | d
def mov_w(d, s): return 0x2A0003E0 | s << 16 | d   # orr wd, wzr, ws
def b_lt(frm, to): return 0x54000000 | (((to - frm) // 4) & 0x7ffff) << 5 | 0xb


HEAD = [0x29402e88,   # ldp w8, w11, [x20]: the clamp's minimum and maximum
        0x52a84e08,   # mov w8, #0x42700000 (60.0f)
        0x1e380009]   # fcvtzs w9, s0
DKB = [mov60(8), ldr_w(9, 20, 0x24), str_w(21, 20, 0x40), sdiv(8, 8, 21), mov_w(1, 8), str_w(8, 20, 0x50), RET]   # the sdiv at word 3
OOT = [mov60(8), str_w(21, 20, 0x48), sdiv(1, 8, 21), ldr_w(8, 20, 0x2c), str_w(1, 20, 0x58), RET]   # the sdiv at word 2
SPLAT = [mov60(8), ldr_w(9, 0, 0x24), str_w(20, 0, 0x40), sdiv(2, 8, 20), str_w(2, 0, 0x50), mov_w(8, 2), RET]


def image(body, at=3, head=HEAD, second=None):
    img = bytearray(struct.pack('<I', NOP) * (TEXT // 4))
    words = head + body
    struct.pack_into(f'<{len(words)}I', img, FN, *words)
    fns = [(FN, FN + 4 * len(words))]
    if second:
        struct.pack_into(f'<{len(head) + len(second)}I', img, FN2, *(head + second)); fns.append((FN2, FN2 + 4 * (len(head) + len(second))))
    unwind(img, fns)
    return bytes(img), FN + 4 * (len(head) + at)


class SeadRate(unittest.TestCase):
    def test_forms(self):
        for body, at, regs, field in ((DKB, 3, (8, 21, 20), 0x40), (OOT, 2, (8, 21, 20), 0x48), (SPLAT, 3, (8, 20, 0), 0x40)):
            img, site = image(body, at, head=[0x29402c08] + HEAD[1:] if regs[2] == 0 else HEAD)   # ldp w8, w11, [x0] where the controller is in x0
            off, r, why = nso_code.sead_find(img, TEXT)
            self.assertEqual((off, r), (site, regs), why)
            self.assertEqual(nso_code.sead_check(img, TEXT, site), (regs, None))
            self.assertEqual(nso_code.sead_step_param(img, off, r), nso_code.sead_param(regs) | field // 4 << 15)
        self.assertEqual(nso_code.sead_param((8, 21, 20)), 8 | 21 << 5 | 20 << 10)

    # Ocarina of Time's controller (main v131072 +0x3b4ef8c on, its calls and branches out of the function left out): two early ways out and the sdiv's path meet at the mov x0, x20
    def joined(self, **edit):
        w = [0x39418008,           # ldrb w8, [x0, #0x60]
             0xaa0003f4,           # mov x20, x0
             0x37000000 | 8,       # tbnz w8, #0, join
             0xf100051f,           # cmp x8, #1
             0x5400000b,           # b.lt join
             ] + HEAD + [mov60(8), str_w(21, 20, 0x48), sdiv(1, 8, 21), ldr_w(8, 20, 0x2c), str_w(1, 20, 0x58),
             0x6b08003f,           # cmp w1, w8
             0x5400000b,           # b.lt side
             str_w(1, 20, 0x5c),
             0xaa1403e0,           # join: mov x0, x20
             NOP, NOP, ldr_w(1, 20, 0x48), RET,
             0xaa1403e0,           # side: mov x0, x20
             NOP, 0x2a0003e1,      # mov w1, w0
             0x14000000, RET, RET]   # b back
        join, side = 16, 21
        w[2] |= (join - 2) << 5; w[4] |= (join - 4) << 5; w[14] |= (side - 14) << 5; w[24] |= (15 - 24) & 0x3ffffff
        for k, v in edit.items(): w[int(k[1:])] = v
        img = bytearray(struct.pack('<I', NOP) * (TEXT // 4)); struct.pack_into(f'<{len(w)}I', img, FN, *w); unwind(img, [(FN, FN + 4 * len(w))])
        off, regs, why = nso_code.sead_find(bytes(img), TEXT); self.assertEqual((off, regs), (FN + 4 * 10, (8, 21, 20)), why)
        return nso_code.sead_join(bytes(img), TEXT, off, regs)

    def test_join(self):
        self.assertEqual(self.joined(), (FN + 4 * 16, 20 | 0x48 // 4 << 5 | 0x58 // 4 << 13))

    def test_no_join(self):
        for what, edit in {'the early ways out go to two places': {'w4': 0x5400000b | (15 - 4) << 5}, 'no early way out': {'w2': NOP, 'w4': NOP},
                           'another move there': {'w16': 0xaa1303e0}, 'the interval not read back': {'w19': NOP}, 'the controller register written on the way': {'w15': 0xaa0003f4},
                           'the side path does not come back': {'w24': NOP}, 'a call on the line': {'w15': 0x94000010}}.items():
            self.assertIsNone(self.joined(**edit), what)

    # Tears of the Kingdom's Switch 2 edition (main v0 +0x2c1e114 on, shortened the same way): the sdiv is followed by a branch, the rate goes on in its register, and the early way out
    # loads that register before it jumps to the meeting place
    def joined_reg(self, **edit):
        def b(frm, to): return 0x14000000 | (to - frm) & 0x3ffffff
        w = [0xaa0003f4, 0x5400000d | (22 - 1) << 5] + HEAD + [   # mov x20, x0; b.le early
             mov60(8), ldr_w(9, 20, 0x28), str_w(21, 20, 0x40), sdiv(2, 8, 21), str_w(2, 20, 0x50),   # 5-9
             0x6b09005f, 0x5400000b | (18 - 11) << 5, str_w(2, 20, 0x54),   # cmp w2, w9; b.lt side; 12
             ldr_w(8, 19, 0xe0), 0x6b02011f, ldr_w(20, 20, 0x40), str_w(20, 19, 0x88), RET,   # 13: the meeting place
             0xf9401e88, str_w(8, 20, 0x54), b(20, 13), NOP,   # 18 side: ldr x8, [x20, #0x38]
             ldr_w(2, 20, 0x50), b(23, 13)]   # 22 early
        for k, v in edit.items(): w[int(k[1:])] = v
        img = bytearray(struct.pack('<I', NOP) * (TEXT // 4)); struct.pack_into(f'<{len(w)}I', img, FN, *w); unwind(img, [(FN, FN + 4 * len(w))])
        off, regs, why = nso_code.sead_find(bytes(img), TEXT)
        if off is None: return None
        self.assertEqual((off, regs), (FN + 4 * 8, (8, 21, 20)), why); self.assertIsNone(nso_code.sead_join(bytes(img), TEXT, off, regs))
        at = nso_code.sead_meet(bytes(img), TEXT, off, regs); self.assertIn(at and at[1], (None, nso_code.OBS_SEAD_JOIN_REG))
        return at and (at[0], at[2])

    def test_join_with_the_rate_in_a_register(self):
        self.assertEqual(self.joined_reg(), (FN + 4 * 13, 20 | 0x40 // 4 << 5 | 0x50 // 4 << 10 | 2 << 15))
        for what, edit in {'the dividend read on the side path': {'w18': str_w(8, 20, 0x54)}, 'no early way out': {'w1': NOP}, 'the early way loads another field': {'w22': ldr_w(2, 20, 0x54)},
                           'the rate register written on the way': {'w12': mov_w(2, 9)}, 'the controller register written on the side path': {'w19': mov_w(20, 9)},
                           'a call on the line': {'w12': 0x94000010}, 'the interval not read back': {'w15': ldr_w(20, 20, 0x44)}}.items():
            self.assertIsNone(self.joined_reg(**edit), what)

    def test_field_too_far_for_the_gate_number(self):
        img, site = image([mov60(8), str_w(21, 20, 0x400), sdiv(8, 8, 21), str_w(8, 20, 0x50), RET], 2)
        self.assertEqual(nso_code.sead_find(img, TEXT)[0], site)
        self.assertIsNone(nso_code.sead_step_param(img, site, (8, 21, 20)))

    def test_not_the_controller(self):
        cases = {
            'no clamp of the controller': (DKB, [HEAD[1], HEAD[2]]),
            'no 60.0f': (DKB, [HEAD[0], HEAD[2]]),
            'the dividend read after the sdiv': ([mov60(8), str_w(21, 20, 0x48), sdiv(1, 8, 21), str_w(8, 20, 0x2c), str_w(1, 20, 0x58), RET], HEAD),
            'a branch before the dividend is dead': ([mov60(8), str_w(21, 20, 0x48), sdiv(1, 8, 21), str_w(1, 20, 0x58), b_lt(0, 0x40), RET], HEAD),
            'no interval store': ([mov60(8), ldr_w(9, 20, 0x24), sdiv(8, 8, 21), str_w(8, 20, 0x50), RET], HEAD),
            'the rate not stored': ([mov60(8), str_w(21, 20, 0x40), sdiv(8, 8, 21), mov_w(1, 8), RET], HEAD),
            'another base between': ([mov60(8), ldr_w(9, 19, 0x24), str_w(21, 20, 0x40), sdiv(8, 8, 21), str_w(8, 20, 0x50), RET], HEAD),
            'not 60': ([0x52800700 | 8, str_w(21, 20, 0x40), sdiv(8, 8, 21), str_w(8, 20, 0x50), RET], HEAD),
        }
        for what, (body, head) in cases.items():
            img, _ = image(body, head=head)
            self.assertEqual(nso_code.sead_find(img, TEXT), (None, None, ''), what)

    def test_two_controllers(self):
        img, _ = image(DKB, second=DKB)
        off, r, why = nso_code.sead_find(img, TEXT)
        self.assertIsNone(off); self.assertTrue(why.startswith('[RED] '), why)
        img, _ = image(DKB + DKB)
        off, r, why = nso_code.sead_find(img, TEXT)
        self.assertIsNone(off); self.assertTrue(why.startswith('[RED] '), why)

    def test_check_refuses_other_words(self):
        img, site = image(DKB)
        self.assertIsNone(nso_code.sead_check(img, TEXT, site + 4)[0])
        self.assertIsNone(nso_code.sead_check(img, TEXT, site + 2)[0])


class OptIn(unittest.TestCase):
    def test_rows_only_for_profiles_that_opt_in(self):   # an OBS row of the gate in a profile without fps_decouple sead would gate a game nobody checked
        games = Path(__file__).resolve().parents[2] / 'titles'
        for p in sorted(games.glob('*/patches.py')):
            src = p.read_text(encoding='utf-8')
            ns = {}; exec(compile(src, str(p), 'exec'), ns)
            rows = [oid for gates in ns.get('OBS', {}).values() for _, oid, _, _ in gates if oid & 0xff == nso_code.OBS_SEAD_RATE]
            tsv = (p.parent / 'game.tsv').read_text(encoding='utf-8').splitlines()
            if rows: self.assertIn('fps_decouple\tsead', [l.strip() for l in tsv], p)


if __name__ == '__main__':
    unittest.main()
