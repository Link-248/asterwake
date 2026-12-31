"""Options of Maxwell integer instructions that were read past: carries between words, condition codes, wide minimum and maximum, plus one; the unknown ones are noted."""
# MIT License
#
# Copyright © 2022 Collabora, Ltd.
# Copyright © 2023 Collabora, Ltd.
#
# Permission is hereby granted, free of charge, to any person obtaining a
# copy of this software and associated documentation files (the "Software"),
# to deal in the Software without restriction, including without limitation
# the rights to use, copy, modify, merge, publish, distribute, sublicense,
# and/or sell copies of the Software, and to permit persons to whom the
# Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
# FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.
# SPDX-License-Identifier: MIT
from pathlib import Path
import itertools
import json
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_sm50 import integer_vectors
from test_dmsh_maxwell_rules import Checks, PT, RZ, i20, signed, word
from test_dmsh_maxwell_run import EXIT, fixture, load_c3, sts
from test_dmsh_maxwell_video import MASK

EDGES = (0, 1, 0x7fffffff, 0x80000000, MASK)
WORDS = integer_vectors(4, seed=0x5bd0)[:24] + list(itertools.product((0, 1, MASK), repeat=4)) + [(a, b, b, a) for a in EDGES for b in EDGES]
CC, WIDE = (47, 1, 1), 1 << 64
wide = lambda low, high: low | high << 32
flag = lambda cc: word(0x5098, 0, cc, (39, 3, PT))   # CSET: all ones where the condition holds
Z, S, C, O = 10, 21, 22, 23
CARRY = word(0x5c10, 0, RZ, (20, 8, RZ), (43, 1, 1))   # IADD.X R0 = RZ + RZ + C


class Halves(Checks):
    def test_f2f_directions(self):
        """F2F.F16.F32 to the nearest, down, up and towards zero, from a register and a constant"""
        bits = lambda v: struct.unpack('<I', struct.pack('<f', v))[0]

        def half(w, mode, form):
            v = struct.unpack('<f', struct.pack('<I', w[0]))[0]
            near = struct.unpack('<H', struct.pack('<e', v))[0]
            back = struct.unpack('<e', struct.pack('<H', near))[0]
            up, down = back < v, back > v   # which way the nearest one has to move to stand on the other side
            if mode == 0 or not (up and (mode == 2 or mode == 3 and v < 0) or down and (mode == 1 or mode == 3 and v > 0)): return near
            return near + (1 if (up and v > 0) or (down and v < 0) else -1)

        values = [s * v for s in (1.0, -1.0) for v in (1.0, 1.0001, 1.0009, 1.00048828125, 1.00146484375, 0.1, 3.14159, 1000.3, 65503.0, 6.2e-5, 3e-6)]
        forms = {'R': (0x5ca8, (20, 8, 4)), 'C': (0x4ca8, (20, 14, 0), (34, 5, 3))}
        cases = [([word(b, 0, 0, *src, (8, 2, 1), (10, 2, 2), (39, 2, mode))], (mode, form)) for form, (b, *src) in forms.items() for mode in range(4)]
        self.check(cases, half, [(bits(v), 0, 0, 0) for v in values])

    def test_hfma2_32i(self):
        """HFMA2_32I Rd = A * the immediate + Rd: A's halves as they are, the low or the high one twice, and Rd negated"""
        two = lambda w: struct.unpack('<2e', struct.pack('<I', w))
        pack = lambda low, high: struct.unpack('<I', struct.pack('<2e', low, high))[0]
        imm = pack(2.0, -0.5)

        def want(w, swizzle, neg):
            a, k, c = two(w[0]), two(imm), two(w[1])
            a = (a[swizzle & 1],) * 2 if swizzle else a
            return pack(*(x * y + (-z if neg else z) for x, y, z in zip(a, k, c)))

        cases = [([word(0x2800, 5, 4, (20, 32, imm), (52, 1, neg), (53, 2, swizzle)), word(0x5c98, 0, 0, (20, 8, 5), (39, 4, 15))], (swizzle, neg)) for swizzle in (0, 2, 3) for neg in (0, 1)]
        self.check(cases, want, [(pack(a, b), pack(c, d), 0, 0) for a, b, c, d in ((1.0, 3.0, 0.25, 8.0), (-1.5, 0.75, 4.0, -2.0), (100.0, -7.0, 0.5, 0.5))])


class Carries(Checks):
    def test_lea(self):
        """LEA.CC then LEA.HI.X: (R5:R4 << n) + R7:R6, or R7:R6 minus it, over 64 bits."""
        def pair(n, neg, form):
            low = word(0x5bd0, 8, 4, (20, 8, 6), (39, 5, n), (45, 1, neg), CC, (48, 3, PT))
            if form == 'C':
                return [low, word(0x1800, 0, 4, (20, 14, 3), (34, 5, 3), (39, 8, 5), (48, 3, PT), (51, 5, n), (56, 1, neg), (57, 1, 1), CC)]
            return [low, word(0x5bd8, 0, 4, (20, 8, 7), (28, 5, n), (37, 1, neg), (38, 1, 1), (39, 8, 5), CC, (48, 3, PT))]

        def total(w, n, neg):
            a, b = wide(w[0], w[1]) << n & WIDE - 1, wide(w[2], w[3])
            return b - a if neg else a + b

        combos = list(itertools.product((0, 1, 2, 31), (0, 1)))
        self.check([(pair(n, neg, form), (n, neg)) for n, neg in combos for form in 'RC'], lambda w, n, neg: total(w, n, neg) >> 32, WORDS)
        self.check([(pair(n, neg, 'R') + [CARRY], (n, neg)) for n, neg in combos], lambda w, n, neg: total(w, n, neg) >= (0 if neg else WIDE), WORDS)
        self.check([(pair(n, neg, 'R') + [flag(cc)], (n, neg, cc)) for n, neg in combos for cc in (Z, S)],
                   lambda w, n, neg, cc: MASK if (total(w, n, neg) % WIDE == 0 if cc == Z else total(w, n, neg) >> 63 & 1) else 0, WORDS)

    def test_iadd3(self):
        """IADD3.CC and .X with one input zero, in every place: a 64-bit sum. A negated input is not carried: no source says how the chip does it."""
        cases = []
        for zero in range(3):
            def add(d, x, y, *more):
                regs = [x, y]; regs.insert(zero, RZ)
                return word(0x5cc0, d, regs[0], (20, 8, regs[1]), (39, 8, regs[2]), *more)
            cases.append(([add(8, 4, 6, CC), add(0, 5, 7, (48, 1, 1))], ()))
        self.check(cases, lambda w: wide(w[0], w[1]) + wide(w[2], w[3]) >> 32, WORDS)
        # only the carry is added: IADD3.X R0 = RZ + R7 + RZ
        self.check([([word(0x5c10, 8, 4, (20, 8, 6), CC), word(0x5cc0, 0, RZ, (20, 8, 7), (39, 8, RZ), (48, 1, 1))], ())], lambda w: w[3] + (w[0] + w[2] >> 32), WORDS)

    def test_imad(self):
        """IMAD.LO.CC then IMAD.HI.X: R4 * R5 + R7:R6 (PTX mad.lo.cc and madc.hi)."""
        cases = [([word(0x5a00, 8, 4, (20, 8, 5), (39, 8, 6), CC),
                   word(0x5a00, 0, 4, (20, 8, 5), (39, 8, 7), (48, 1, s), (49, 1, 1), (53, 1, s), (54, 1, 1))], (s,)) for s in (0, 1)]
        def reference(w, s):
            p, c = signed(w[0]) * signed(w[1]) if s else w[0] * w[1], wide(w[2], w[3])
            return p + c >> 32
        self.check(cases, reference, WORDS)

    def test_plus_one(self):
        """.PO adds one: IADD in its forms, IMAD's sum."""
        po = lambda op, bit, *b: word(op, 0, 4, *b, (bit, 2, 3))
        self.check([([po(0x5c10, 48, (20, 8, 5))], (None,)), ([po(0x4c10, 48, (20, 14, 1), (34, 5, 3))], (None,)), ([po(0x3810, 48, *i20(-1))], (-1,)),
                    ([po(0x1c00, 55, (20, 32, 0x7fffffff))], (0x7fffffff,))], lambda w, b: w[0] + (w[1] if b is None else b) + 1, WORDS)
        self.check([([word(0x5c10, 8, 4, (20, 8, 5), (48, 2, 3), CC), CARRY], ())], lambda w: w[0] + w[1] + 1 >> 32, WORDS)
        self.check([([word(0x5c10, 8, 4, (20, 8, 5), (48, 2, 3), CC), flag(O)], ())],
                   lambda w: 0 if -(1 << 31) <= signed(w[0]) + signed(w[1]) + 1 < 1 << 31 else MASK, WORDS)
        self.check([([word(0x5a00, 0, 4, (20, 8, 5), (39, 8, 6), (51, 2, 3))], ())], lambda w: w[0] * w[1] + w[2] + 1, WORDS)

    def test_wide_minmax(self):
        """IMNMX.XHI.CC, .XLO: minimum and maximum of 64 bits, R5:R4 and R7:R6 (Mesa, nv50_ir_lowering_helper.cpp handleMAXMIN)."""
        def program(parts, out, pred_inv, s):
            return [word(0x5c20, 0 if i == out else 8 + i, a, (20, 8, b), (39, 3, PT), (42, 1, pred_inv), (43, 2, m), (47, 1, int(m != 1)), (48, 1, s))
                    for i, ((a, b), m) in enumerate(zip(parts, (3, 1)))]

        shapes = [((5, 7), (4, 6))]
        def reference(w, parts, out, inv, s):
            a, b = (sum(w[p[side] - 4] << 32 * (len(parts) - 1 - i) for i, p in enumerate(parts)) for side in (0, 1))
            key = lambda v: signed(v, 32 * len(parts)) if s else v
            return (max if inv else min)(a, b, key=key) >> 32 * (len(parts) - 1 - out)

        cases = [(program(p, out, inv, s), (p, out, inv, s)) for p in shapes for out in range(len(p)) for inv in (0, 1) for s in (0, 1)]
        self.check(cases, reference, WORDS)

    def test_codes(self):
        """Z and S of the result: BFE, BFI, FLO and IADD3 of three words."""
        b = (20, 8, 5)
        field = word(0x3840, 5, 5, *i20(0x0707))                                      # R5 &= 0x707: a bit field
        forms = {'bfe': ([field, word(0x5c00, 0, 4, b, CC)]), 'bfes': ([field, word(0x5c00, 0, 4, b, (48, 1, 1), CC)]), 'bfi': ([field, word(0x5bf0, 0, 4, b, (39, 8, 6), CC)]),
                 'flo': ([word(0x5c30, 0, RZ, b, CC)]), 'iadd3': ([word(0x5cc0, 0, 4, b, (39, 8, 6), CC)])}
        def reference(w, name, cc):
            a, pos, size = w[0], w[1] & 7, w[1] >> 8 & 7
            mask = (1 << size) - 1
            r = {'bfe': lambda: a >> pos & mask, 'bfes': lambda: signed(a >> pos & mask, size) if size else 0, 'bfi': lambda: w[2] & ~(mask << pos) | (a & mask) << pos,
                 'flo': lambda: w[1].bit_length() - 1, 'iadd3': lambda: a + w[1] + w[2]}[name]() & MASK
            return MASK if (r == 0 if cc == Z else r >> 31) else 0
        self.check([(code + [flag(cc)], (name, cc)) for name, code in forms.items() for cc in (Z, S)], reference, WORDS)

    def test_notes(self):
        """What has no rule is said in the build's notes, and ordinary code says nothing."""
        known = [word(0x5bd0, 0, 4, (20, 8, 5), (48, 3, PT), CC), word(0xefa0, 0, 4, (44, 3, PT))]
        unknown = {'Imad carry of a negated side is not implemented': word(0x5a00, 0, 4, (20, 8, 5), (39, 8, 6), (51, 2, 1), CC),
                   'Imnmx middle word is not implemented': word(0x5c20, 0, 4, (20, 8, 5), (39, 3, PT), (43, 2, 2)),
                   'Lea predicate result is not implemented': word(0x5bd0, 0, 4, (20, 8, 5), (48, 3, 0)),
                   'LeaHi predicate result is not implemented': word(0x5bd8, 0, 4, (20, 8, 5), (39, 8, 6), (48, 3, 0)),
                   'Iadd3 carry of three words or a negated one is not implemented': word(0x5cc0, 0, 4, (20, 8, 5), (39, 8, 6), (48, 1, 1)),
                   'Iadd extended addition plus one is not implemented': word(0x5c10, 0, 4, (20, 8, 5), (43, 1, 1), (48, 2, 3)),
                   'Csetp condition code result is not implemented': word(0x50a0, 7, 15, (39, 3, PT), CC),
                   'Al2p predicate result left out': word(0xefa0, 0, 4, (44, 3, 1)),
                   'Invalid instruction at': word(0xeec8, 0, 4)}
        def notes(code):
            with tempfile.TemporaryDirectory() as directory:
                p = Path(directory); (p/'k.bin').write_bytes(fixture.maxwell_pack(load_c3() + [code, sts(0, 0), EXIT]))
                (p/'jobs.json').write_text(json.dumps([dict(key='k', stage='cs', code=str(p/'k.bin'), local=[1, 1, 1], shared=256, ssbo_align=64, tex={}, img={}, attr={}, fout={}, debug=False)]))
                subprocess.run([fixture.XLATE, str(p/'jobs.json'), directory], capture_output=True, check=True)
                return ' '.join(json.loads((p/'k.res.json').read_text())['notes'])

        for code in known:
            self.assertNotRegex(notes(code), 'not implemented|left out|Invalid', hex(code))
        for text, code in unknown.items():
            with self.subTest(text): self.assertIn(text, notes(code))


if __name__ == '__main__':
    unittest.main()
