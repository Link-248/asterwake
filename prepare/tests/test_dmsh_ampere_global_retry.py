# MIT License
#
# Copyright © 2022 Collabora, Ltd.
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

"""SM86 global word counters, direct descriptors and physical address helpers."""
from itertools import product
import unittest
from test_dmsh_ampere_atoms import program
from test_dmsh_ampere_atoms_cas import EXIT, AMPERE_CTL, ampere_inst, matrix, mov, store
from test_dmsh_ampere_atoms_retry import MASK, limit_step

FORMS = (0x3a8, 0x9a8, 0x98e)


def counter(form, op, *, ra=4, rb=6, rd=None, offset=0, pair=False, ur=None, desc=False, guard=7, sm=86):
    """Strong GPU scope, normal eviction, U32, byte displacement, PT output if present."""
    red = form == 0x98e
    uniform = form != 0x3a8
    if sm != 86 or form not in FORMS or op not in (3, 4) or (red and rd is not None):
        raise ValueError((sm, form, op, rd))
    if not -(1 << 23) <= offset < 1 << 23 or (not uniform and ur is not None):
        raise ValueError((offset, ur))
    if pair and ra == 255:
        raise ValueError((ra, pair))
    if desc and (not pair or ur is None or ur & 1):
        raise ValueError((desc, pair, ur))
    if rd is None:
        rd = 0 if red else 8
    fields = [(guard, 12, 4), (rd, 16, 8), (ra, 24, 8), (rb, 32, 8),
              (offset & 0xffffff, 40, 24), (7, 77, 4), (0 if red else 7, 81, 3),
              (1, 84, 3), (op, 87, 3), (uniform, 91, 1)]
    if uniform:
        fields.extend(((63 if ur is None else ur, 64, 6), (pair, 90 if red else 70, 1),
                       (desc, 71, 1), (desc or ur in (None, 63), 72, 1), (desc, 101, 1)))
    else:
        fields.append((pair, 72, 1))
    word = AMPERE_CTL | form
    for value, bit, width in fields:
        if not 0 <= value < 1 << width:
            raise ValueError((bit, value))
        word |= value << bit
    return word


def shader(word, *, raw=None):
    # c3 = base low, base high, limit, untouched register, UR, spare, guard threshold.
    rd = word >> 16 & 255
    code = [mov(0, 12), mov(8, 12), mov(6, 8)]
    if raw is None:
        code.extend((mov(4, 0), mov(5, 4)))
    else:
        code.extend(ampere_inst(0x802, rd=4+i, fields=((32, 32, v), (72, 4, 15)))
                    for i, v in enumerate(raw))
    if word >> 91 & 1 and word >> 64 & 63 != 63:
        code.append(ampere_inst(0xab9, rd=word >> 64 & 63,
                                fields=((38, 16, 16), (54, 5, 3), (73, 3, 4))))
    if word >> 12 & 7 == 0:
        code.append(0x000fda0003f0607000c0060006007a0c.to_bytes(16, 'little'))
    return b''.join([*code, word.to_bytes(16, 'little'), store(rd, 0), EXIT])


def direct(form, op, **kwargs):
    return matrix.translate(shader(counter(form, op, **kwargs)), 32, 32)


class GlobalRetry(unittest.TestCase):
    def test_atomic_only(self):
        for form, op in product(FORMS, (3, 4)):
            with self.subTest(form=hex(form), op=op):
                asm = direct(form, op)
                lines = [x.split() for x in asm.splitlines() if x.strip()]
                target = next(t[1] for t in lines if t[0] == 'OpName' and t[2] == '"cp_s0"')
                addresses = {t[0] for t in lines if 'OpAccessChain' in t and t[4] == target}
                uses = [t for t in lines if addresses.intersection(t[1:])]
                self.assertEqual([t[2] for t in uses], ['OpAtomicCompareExchange'] * 2)
                self.assertEqual(asm.count('OpLoopMerge'), 1)
                self.assertNotIn('OpControlBarrier', asm)

    def test_words(self):
        # Schedule-normalized SM86 forms, including descriptors and UR-only addresses.
        records = [
            (0x000fea200d90e184, 0x000014130200798e),
            (0x000fea200e10e184, 0x000018150200798e),
            (0x000fea20099ee1c4, 0x00000007020279a8),
            (0x000fea200a1ee1c8, 0x000000ff021779a8),
            (0x000fea00021ee000, 0x000000ff000d73a8),
            (0x000fea00019ee000, 0x000000ff000d73a8),
            (0x000fea000a1ee004, 0x000000ffff0579a8),
            (0x000fea00099ee004, 0x000000ffff0579a8),
        ]
        generated = [
            counter(0x98e, 3, offset=20, ra=2, rb=19, pair=True, ur=4, desc=True),
            counter(0x98e, 4, offset=24, ra=2, rb=21, pair=True, ur=4, desc=True),
            counter(0x9a8, 3, rd=2, ra=2, rb=7, pair=True, ur=4, desc=True),
            counter(0x9a8, 4, rd=23, ra=2, rb=255, pair=True, ur=8, desc=True),
            counter(0x3a8, 4, rd=13, ra=0, rb=255),
            counter(0x3a8, 3, rd=13, ra=0, rb=255),
            counter(0x9a8, 4, rd=5, ra=255, rb=255, ur=4),
            counter(0x9a8, 3, rd=5, ra=255, rb=255, ur=4),
        ]
        for word, (upper, lower) in zip(generated, records, strict=True):
            self.assertEqual(word, upper << 64 | lower)
            asm = matrix.translate(shader(word), 32, 32)
            self.assertIn('OpAtomicCompareExchange', asm)
            self.assertNotIn('OpAtomicIAdd', asm)

    def test_retries(self):
        schedules = [(), (0,), (3,), (MASK,), (0, 1), (0, 4, 0), (1, 2, 1, MASK, 0)]
        for form, op in product(FORMS, (3, 4)):
            for rd in ([None] if form == 0x98e else [4, 5, 6, 8, 255]):
                invoke = program(direct(form, op, rd=rd, pair=True), storage_word=4)
                for limit, schedule in product((0, 3, 0x80000000, MASK), schedules):
                    with self.subTest(form=hex(form), op=op, rd=rd, limit=limit, schedule=schedule):
                        old = schedule[-1] if schedule else 2
                        result, events = invoke([80, 7, limit, 99], schedule, initial=2)
                        want = 99 if rd is None else 0 if rd == 255 else old
                        self.assertEqual(result, [want, limit_step(op, old, limit)])
                        self.assertEqual(events, ['Seed', 'CompareExchange'] * (1 + len(schedule)))

    def test_boundary(self):
        ends = (0, 1, 2, 0x7fffffff, 0x80000000, MASK-1, MASK)
        for form, op in product(FORMS, (3, 4)):
            invoke = program(direct(form, op), storage_word=4)
            for old, limit in list(product(ends, repeat=2)) + list(matrix.input_rows(2)):
                result, events = invoke([80, 7, limit, 99], initial=old)
                self.assertEqual(result, [99 if form == 0x98e else old, limit_step(op, old, limit)])
                self.assertEqual(events, ['Seed', 'CompareExchange'])

    def test_mapped_addresses(self):
        for form, op in product(FORMS, (3, 4)):
            cases = [(dict(offset=-12), 1, 3), (dict(offset=12), 7, 3),
                     (dict(rb=4), 4, 80), (dict(rb=255), 4, 0)]
            if form != 0x3a8:
                cases += [(dict(ur=4, ra=255), 2, 3), (dict(ur=4), 6, 3),
                          (dict(pair=True, desc=True, ur=4), 4, 3)]
            for args, index, b in cases:
                invoke = program(direct(form, op, **args), storage_word=index)
                got = invoke([80, 7, 3, 99, 8], (8, 1), initial=2)[0]
                self.assertEqual(got, [99 if form == 0x98e else 1, limit_step(op, 1, b)])

    def test_raw_addresses(self):
        for form, op, (a, offset) in product(FORMS, (3, 4), [
                (0, -4), (8, -4), (MASK-3, 4), (0, -0x800000), (16, 0x7ffffc)]):
            opts = dict(pair=True, offset=offset)
            if form != 0x3a8:
                opts.update(desc=True, ur=4)
            if form != 0x98e:
                opts.update(rd=4)
            word = counter(form, op, **opts)
            asm = matrix.translate(shader(word, raw=(a, 9)), 32, 32)
            main, helper = asm.split('OpFunctionEnd', 1)
            terms = [s.split() for s in main.splitlines() if s.strip()]
            constants = {t[0]: int(t[4]) & MASK for t in terms if 'OpConstant' in t}
            calls = [t for t in terms if 'OpFunctionCall' in t]
            self.assertEqual(len(calls), 2)
            self.assertEqual(calls[0][4], calls[1][4])
            address = (9 << 32) + a + offset
            for i, call in enumerate(calls):
                self.assertEqual(len(set(call[5:])), 4)
                stores = {s[1]: s[2] for s in terms[:terms.index(call)] if s[0] == 'OpStore'}
                self.assertEqual([constants[stores[x]] for x in call[5:7]],
                                 [address & MASK, address >> 32])
                if not i:
                    self.assertEqual([constants[stores[x]] for x in call[7:]], [0, 0])
            lines = [s.split() for s in helper.splitlines() if s.strip()]
            physical, = [t[0] for t in lines if 'OpConvertUToPtr' in t]
            accesses = [t for t in lines if physical in t[1:]]
            self.assertEqual([t[2] for t in accesses], ['OpAtomicCompareExchange'])
            self.assertEqual([constants[x] for x in accesses[0][5:8]], [1, 0, 0])

    def test_predication(self):
        for form, op, guard in product(FORMS, (3, 4), (0, 8)):
            invoke = program(direct(form, op, guard=guard), storage_word=4)
            for threshold in (2, 3, 4):
                result, events = invoke([80, 7, 3, 99, 8, 0, threshold], (1,), initial=8)
                if (3 >= threshold) != bool(guard):
                    self.assertEqual(result, [99 if form == 0x98e else 1, limit_step(op, 1, 3)])
                    self.assertEqual(events, ['Seed', 'CompareExchange'] * 2)
                else:
                    self.assertEqual((result, events), ([99, 8], []))

    def test_controls(self):
        for form in (0x9a8, 0x98e):
            self.assertEqual(counter(form, 3) >> 64 & 0x1ff, 0x13f)
        for form, op in product(FORMS, (3, 4)):
            invalid = [dict(sm=sm) for sm in (70, 73, 75, 80, 89, 90, 100)]
            invalid += [dict(offset=-0x800001), dict(offset=0x800000), dict(rb=256),
                        dict(desc=True), dict(pair=True, desc=True, ur=3), dict(pair=True, ra=255)]
            if form == 0x98e:
                invalid.append(dict(rd=0))
            if form == 0x3a8:
                invalid.append(dict(ur=0))
            for args in invalid:
                with self.assertRaises(ValueError):
                    counter(form, op, **args)


if __name__ == '__main__':
    unittest.main()
