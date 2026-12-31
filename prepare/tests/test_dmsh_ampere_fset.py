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

"""SM86 FSET and FSETP, with exact FP32 input and output bits."""
import math
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_bindless as fragment

fixture = fragment.fixture
inst = fixture.ampere_inst


def compare(op, pred=False, *, form=1, a=4, b=5, d=0, ma=0, mb=0, ftz=True, logic=0,
            acc=7, invert=False, pd=0, nq=7, sm=86):
    if (sm != 86 or op not in range(1, 15) or form not in (1, 4, 5, 6) or
            ma not in range(4) or mb not in range(4) or logic not in range(3) or
            form == 4 and mb or form == 6 and b not in range(64)):
        raise ValueError
    if form == 5:
        bank, offset = b
        if offset % 4 or offset not in range(65536) or bank not in range(32):
            raise ValueError
        b = bank << 22 | offset << 6
    fields = [(32, 32, b), (72, 2, ma), (74, 2, logic), (76, 4, op), (80, 1, ftz),
              (87, 3, acc), (90, 1, invert), (91, 1, form == 6)]
    if form != 4:
        fields.extend(((62, 1, mb >> 1), (63, 1, mb & 1)))
    if pred:
        fields.extend(((81, 3, pd), (84, 3, nq)))
    return inst((form << 9) | (11 if pred else 10), 0 if pred else d, a, fields)


def pixel(word):
    u = int.from_bytes(word, 'little')
    pred, form = u & 511 == 11, u >> 9 & 7
    a, b, d, acc = u >> 24 & 255, u >> 32 & 255, u >> 16 & 255, u >> 87 & 7
    code = [fragment.pixel_header()]

    def load(reg, offset):
        if reg != 255:
            code.append(inst(0xa02, reg, 0, ((38, 16, offset), (54, 5, 3), (72, 4, 15))))

    load(a, 0)
    if form == 1 and b != a:
        load(b, 4)
    if form == 6 and b < 63:
        code.append(inst(0xab9, b, 0, ((38, 16, 4), (54, 5, 3), (73, 3, 4))))
    if acc != 7:
        load(9, 8)
        code.append(inst(0x804, 0, 9, ((32, 32, 1 << acc),)))
    code.append(word)
    if pred:
        mask = sum(1 << p for p in {u >> 81 & 7, u >> 84 & 7} if p < 7)
        code.append(inst(0x803, 0, 255, ((32, 32, mask),)))
    elif d:
        code.append(inst(0x202, 0, 0, ((32, 8, d), (72, 4, 15))))
    code.append(inst(0x94d, fields=((87, 3, 7),)))
    return b''.join(code)


def reference(row, op, pred=False, *, form=1, a=4, b=5, d=0, ma=0, mb=0, ftz=True, logic=0,
              acc=7, invert=False, pd=0, nq=7):
    def fp(bits, mod):
        value, = struct.unpack('<f', bits.to_bytes(4, 'little'))
        if ftz and abs(value) < 2 ** -126:
            value = math.copysign(0., value)
        if mod & 2:
            value = abs(value)
        return -value if mod & 1 else value

    left = 0 if a == 255 else row[0]
    right = row[1]
    if form == 1:
        right = 0 if b == 255 else left if a == b else right
    elif form == 4:
        right = b
    elif form == 5:
        assert tuple(b) == (3, 4)
    elif b == 63:
        right = 0
    x, y = fp(left, ma), fp(right, mb)
    if math.isnan(x) or math.isnan(y):
        result = op >= 8
    else:
        result = (False, x < y, x == y, x <= y, x > y, x != y, x >= y, True)[op % 8]
    guard = (acc == 7 or bool(row[2] & (1 << acc))) != invert

    def combine(v):
        return (v and guard, v or guard, v != guard)[logic]

    if not pred:
        return 0x3f800000 if combine(result) else 0
    return sum(1 << p for p, flag in ((pd, result), (nq, not result)) if p != 7 and combine(flag))


def execute(asm, row):
    """Evaluate straight-line comparisons in integer order, coalescing signed zero."""
    values = {}
    out = None

    def key(bits):
        return -(bits & 0x7fffffff) if bits >> 31 else bits

    for line in asm.splitlines():
        f = line.split()
        if f[:1] == ['OpStore']:
            values[f[1]] = values[f[2]]
        if f[1:2] != ['='] or len(f) < 4:
            continue
        name, _, op, ty, *args = f
        if op == 'OpConstant':
            if ty == '%float':
                v = float.fromhex(args[0]) if '0x' in args[0] else float(args[0])
                values[name] = int.from_bytes(struct.pack('<f', v), 'little')
            else:
                values[name] = int(args[0]) & 0xffffffff
        elif op in ('OpConstantTrue', 'OpConstantFalse'):
            values[name] = op == 'OpConstantTrue'
        elif op == 'OpAccessChain':
            if ty in ('%_ptr_Output_float', '%_ptr_Output_uint'):
                out = name
            else:
                assert args[0] == '%fp_c3' and all(values[a] == 0 for a in args[1:-1])
                values[name] = row[values[args[-1]]]
        elif op in ('OpLoad', 'OpBitcast', 'OpCopyObject'):
            values[name] = values[args[0]]
        elif op.startswith(('OpFOrd', 'OpFUnord')):
            x, y = (key(values[a]) for a in args)
            unordered = op.startswith('OpFUnord')
            if max(abs(x), abs(y)) > 0x7f800000:
                values[name] = unordered
            else:
                values[name] = {'LessThan': x < y, 'Equal': x == y, 'LessThanEqual': x <= y,
                                'GreaterThan': x > y, 'NotEqual': x != y, 'GreaterThanEqual': x >= y}[
                                    op[8 if unordered else 6:]]
        elif op == 'OpExtInst':
            assert args[1] == 'FAbs'
            values[name] = values[args[2]] & 0x7fffffff
        elif op == 'OpFNegate':
            values[name] = values[args[0]] ^ 0x80000000
        elif op == 'OpIsNan':
            values[name] = abs(key(values[args[0]])) > 0x7f800000
        elif op == 'OpLogicalNot':
            values[name] = not values[args[0]]
        elif op == 'OpSelect':
            values[name] = values[args[1] if values[args[0]] else args[2]]
        elif op.startswith(('OpBitwise', 'OpLogical')) or op in ('OpIEqual', 'OpINotEqual'):
            x, y = (values[a] for a in args)
            values[name] = {'OpBitwiseAnd': x & y, 'OpBitwiseOr': x | y, 'OpBitwiseXor': x ^ y,
                            'OpLogicalOr': x or y, 'OpLogicalAnd': x and y, 'OpLogicalEqual': x == y,
                            'OpLogicalNotEqual': x != y, 'OpIEqual': x == y, 'OpINotEqual': x != y}[op]
        elif op == 'OpLabel':
            continue
        elif not op.startswith(('OpType', 'OpVariable', 'OpExtInstImport', 'OpFunction')):
            raise AssertionError(line)
    return values[out]


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class FloatSet(unittest.TestCase):
    def check(self, **args):
        asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(compare(**args)), 'sm86')
        for a, b in ((1, 0), (0, 1), (1, 0x80000001), (0x807fffff, 0x007fffff), (0, 0x80000000),
                     (0x00800000, 0x007fffff), (0x807fffff, 0x80800000), (0xff800000, 0x7f800000),
                     (0x7f800001, 1), (0x80000001, 0xffc00000), (0x7fffffff, 0xffffffff)):
            for selector in (0, 127):
                row = a, b, selector
                self.assertEqual(execute(asm, row), reference(row, **args), (args, row))

    def test_fields(self):
        mask = (1 << 105) - 1
        for word, expected in (
                (compare(13, True, a=19, b=20, mb=1), 0x0000000003f1d000800000141300720b),
                (compare(2, a=52, b=41, d=52), 0x0000000003812000000000293434720a),
                (compare(12, True, form=4, a=0, ma=2, b=0x7f800000), 0x0000000003f1c2007f8000000000780b),
                (compare(13, True, form=5, a=255, b=(0, 0x1e8)), 0x0000000003f1d00000007a00ff007a0b)):
            self.assertEqual(int.from_bytes(word, 'little') & mask, expected)
        for invalid in (dict(sm=75), dict(form=7), dict(form=4, mb=1), dict(form=5, b=(3, 1)),
                        dict(form=6, b=64), dict(logic=3)):
            with self.assertRaises(ValueError):
                compare(2, **invalid)

    def test_recorded_predicate(self):
        self.check(op=13, pred=True, a=19, b=20, mb=1)

    def test_numeric(self):
        self.check(op=2, a=52, b=41, d=52)
        self.check(op=1, a=29, b=255, d=30)

    def test_relations(self):
        for pred in (False, True):
            for op in range(1, 15):
                with self.subTest(pred=pred, op=op):
                    self.check(op=op, pred=pred)

    def test_operands(self):
        for pred in (False, True):
            for form, b in ((1, 255), (4, 0x807fffff), (5, (3, 4)), (6, 6), (6, 63)):
                self.check(op=2, pred=pred, form=form, b=b, ma=2)

    def test_accumulator_alias(self):
        for logic in range(3):
            self.check(op=6, pred=True, acc=0, pd=0, nq=1, logic=logic, invert=True, ma=3, mb=1)

    def test_ordinary(self):
        self.check(op=13, pred=True, ftz=False, mb=1)
        self.check(op=2, ftz=False)

    def test_buffer_named_by_a_handle_flushes_too(self):
        # bit 91 in form 5: UR4 and UR5 hold the buffer's handle, the offset stays at 38
        handle = inst(0xab9, 4, 0, ((54, 5, 3), (73, 3, 5)))
        for pred in (False, True):
            for ftz in (False, True):
                word = compare(4, pred, form=5, b=(0, 8), ftz=ftz)
                bindless = (int.from_bytes(word, 'little') | 1 << 91 | 4 << 32).to_bytes(16, 'little')
                code = pixel(word)
                self.assertEqual(code.count(word), 1)
                asm = fixture.IndexedFragmentInterpolation.translate(self, code.replace(word, handle + bindless), 'sm86')
                self.assertIn('OpConvertUToPtr', asm)
                self.assertEqual(f' {0x7f800000}\n' in asm, ftz, (pred, ftz))
