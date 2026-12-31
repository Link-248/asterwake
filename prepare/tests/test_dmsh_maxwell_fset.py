"""Maxwell scalar float comparisons with and without subnormal flushing."""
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
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_maxwell_video as video
import dmsh_sm50 as sm50
import test_dmsh_maxwell_iadd as add

fixture = video.fixture
OPS = {'Fset': {'R': 0x5800, 'I': 0x3000, 'C': 0x4800},
       'Fsetp': {'R': 0x5bb0, 'I': 0x36b0, 'C': 0x4bb0}}
FORMS = (('R', 5), ('I', 0x1000), ('C', (3, 4)))


def encode(op, form, b, ftz, mode=0, cond=1, a=4, d=None, *, sm=50):
    pred = op == 'Fsetp'
    if d is None:
        d = 1 if pred else 4
    if pred and (mode or not 0 <= d < 64):
        raise ValueError('expected two predicate destinations without BF')
    word = sm50.instruction(sm, OPS[op][form], d, a, sm50.PT)
    word |= sm50.field(cond, 48, 4) | sm50.field(ftz, 47 if pred else 55, 1)
    word |= sm50.field(mode, 52, 1)
    if form == 'I':
        if not 0 <= b < 1 << 32 or b & 0xfff:
            raise ValueError('expected float immediate with twelve trailing zero bits')
        word |= (b >> 12 & 0x7ffff) << 20 | (b >> 31) << 56
    else:
        if (form == 'C') != isinstance(b, tuple) or (form == 'C' and b[0] >= 18):
            raise ValueError('unexpected B operand')
        word |= sm50.operand_b(b)
    return word, op, form, b, ftz, mode, cond, d


def pixel(word, op, form, b, ftz, mode, cond, d):
    code = [fixture.maxwell_mov_c(i+4, 3, i) for i in range(2)] + [word]
    if op == 'Fsetp':
        assert d == 1
        # Encode P0 and P1 as bits zero and one of R0.
        code.extend([0x38a004000017ff00, 0x38a004800027ff01, 0x5c10000000170000])
    else:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return add.fragment(code)


def inputs():
    for mag in (0, 1, 0xfff, 0x1000, 0x7fefff, 0x7fffff, 0x800000, 0x800001,
                0x3f800000, 0x7f7fffff, 0x7f800000, 0x7fc00123, 0x7f800001):
        for sign in (0, 0x80000000):
            x = mag | sign
            yield x, 0, 0
            yield 0, x, 0
            yield x, x ^ 0x80000000, 0
    yield from sm50.integer_vectors(3, seed=330)[:18]


def ordered(bits, ftz):
    magnitude = bits & 0x7fffffff
    if magnitude > 0x7f800000:
        return None
    if ftz and magnitude < 0x800000:
        return 0
    return -magnitude if bits >> 31 else magnitude


def expected(words, word, op, form, b, ftz, mode, cond, d):
    y = b if form == 'I' else 0 if b == sm50.RZ else words[1]
    a, b = ordered(words[0], ftz), ordered(y, ftz)
    # The four truth bits select less, equal, greater and unordered.
    outcome = 8 if a is None or b is None else 1 if a < b else 2 if a == b else 4
    truth = bool(cond & outcome)
    if op == 'Fsetp':
        return 1 if truth else 2
    return (0x3f800000 if mode else 0xffffffff) if truth else 0


def cases(ftz):
    for op in OPS:
        for form, b in FORMS:
            for mode in ((0, 1) if op == 'Fset' else (0,)):
                yield encode(op, form, b, ftz, mode)
    for cond in (1, 4):
        yield encode('Fset', 'R', sm50.RZ, ftz, 1, cond)


class Encoding(unittest.TestCase):
    def test_words(self):
        for sm in (50, 52, 53, 60, 61, 62):
            for op, form, a, b, d, cond, mode, ftz, word in [
                ('Fset', 'I', 10, 0x3f800000, 36, 14, 0, 1, 0x308e03bf80070a24),
                ('Fset', 'R', 50, 23, 23, 4, 1, 1, 0x5894038001773217),
                ('Fset', 'C', 6, (2, 0), 7, 4, 0, 1, 0x4884038800070607),
                ('Fsetp', 'R', 0, 3, 7, 13, 0, 1, 0x5bbd838000370007),
                ('Fsetp', 'I', 4, 0x3f800000, 7, 13, 0, 0, 0x36bd03bf80070407),
                ('Fsetp', 'C', 255, (0, 320), 7, 13, 0, 0, 0x4bbd03800507ff07),
            ]:
                self.assertEqual(encode(op, form, b, ftz, mode, cond, a, d, sm=sm)[0], word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                encode('Fset', 'R', 4, 0, sm=sm)
        for form, b in (('I', 1), ('R', 256), ('C', (3, 2)), ('C', (18, 0))):
            with self.assertRaises(ValueError):
                encode('Fsetp', form, b, 0)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Fset(unittest.TestCase):
    def check(self, ftz):
        video.Video.batch(self, [(case, None) for case in cases(ftz)], pixel, expected,
                          list(inputs()), 'sm50', uint_output=True)

    def test_preserve(self):
        self.check(0)

    def test_flush(self):
        self.check(1)


if __name__ == '__main__':
    unittest.main()
