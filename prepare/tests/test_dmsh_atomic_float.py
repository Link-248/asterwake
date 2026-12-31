# MIT License
#
# Copyright © 2022, 2023 Collabora, Ltd.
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

"""Word-preserving seeds and retries for floating-point atomic addition."""
from functools import lru_cache
from itertools import product
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_dmsh_shared_store import matrix, maxwell_mov_c, maxwell_pack, store_job
from test_dmsh_maxwell_cas import mov as immediate
from test_dmsh_ampere_atoms import STRIDE, atoms, compute, program
from test_dmsh_ampere_atoms_cas import isolated
from test_dmsh_ampere_global_retry import FORMS, counter, shader

GLOBAL = ('atom', 'red', *FORMS)
SHARED = 0x38c
CASES = [*product(GLOBAL, (False, True)), (SHARED, False)]


def code(form, raw=False, *, rd=8, size=3, offset=0):
    """PT, global pair, X1, zero uniform address. 0x38c is a legacy control."""
    if (form not in (*GLOBAL, SHARED) or size not in (0, 1, 3) or rd not in (4, 5, 6, 8, 255)
            or (form in ('red', 0x98e) and rd != 8) or not -(1 << 19) <= offset < 1 << 19
            or (form == SHARED and raw)):
        raise ValueError((form, raw, rd, size, offset))
    if form == SHARED:
        word = atoms(0, ur=0, rd=rd, rb=6, offset=offset) & ~(1 << 91) & ~0xfff
        return isolated(word | SHARED | size << 73)
    if form in FORMS:
        # Reuse the SM86 global address and control fields with ADD (0) and the requested type.
        word = counter(form, 3, rd=None if form == 0x98e else rd, pair=True, offset=offset)
        word = (word & ~(7 << 87)) | size << 73
        return shader(word, raw=(128, 9) if raw else None)
    address = [immediate(4, 128), immediate(5, 9)] if raw else [
        maxwell_mov_c(4, 0, 0x44), maxwell_mov_c(5, 0, 0x45)]
    word = (0xebf9000000070406 | size << 20 if form == 'red' else
            0xed01000000670400 | size << 49 | rd)
    ops = [*address, maxwell_mov_c(6, 3, 2), word | (offset & 0xfffff) << 28]
    if form == 'atom':
        ops.append(0xef5400000007ff00 | rd)
    return maxwell_pack([*ops, 0xe30000000007000f])


def job(form, key, path):
    return store_job('maxwell' if form in ('atom', 'red') else 'sm86', key, path)


@lru_cache(None)
def compile_add(form, raw=False, **opts):
    with tempfile.TemporaryDirectory() as d:
        path = Path(d)/'s.bin'
        path.write_bytes(code(form, raw, **opts))
        jobs = path.with_suffix('.json')
        jobs.write_text(json.dumps([job(form, 's', path)]))
        subprocess.run([matrix.XLATE, str(jobs), d], check=True, capture_output=True)
        spv = path.with_suffix('.spv')
        subprocess.run([matrix.VAL, '--target-env', 'vulkan1.1', str(spv)], check=True)
        return subprocess.check_output([matrix.DIS, '--raw-id', str(spv)], text=True)


RETRIES = [(0, 0x80000000, (0x80000000,), 0x80000000),
           (0x80000000, 0x80000000, (0,), 0),
           (0x7fc00011, 0x3f800000, (0x7fc00022,), None),
           (0x7fa00011, 0x3f800000, (), None),
           (0x3f800001, 0x33800000, (), 0x3f800002),
           (0x3f800000, 0x33800000, (), 0x3f800000),
           (0x3f800000, 0xbf800000, (0, 0x40000000, 0x3f800000), 0)]


def shared_add(**opts):
    return atoms(0, **opts) | 3 << 73


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class AtomicFloat(unittest.TestCase):
    def test_shared(self):
        run = program(matrix.translate(compute(shared_add()), 1, 32))
        subnormals = [(1, 1, (), 2), (0x7fffff, 1, (), 0x800000),
                      (0x800000, 0x80800001, (), 0x80000001)]
        for initial, value, collisions, final in RETRIES + subnormals + [(0x7f800000, 0xff800000, (), None)]:
            with self.subTest(initial=initial, value=value):
                (dst, got), events = run([24, 104, value, initial, 999, 0, 0], collisions)
                self.assertEqual(dst, collisions[-1] if collisions else initial)
                if final is None:
                    self.assertGreater(got & 0x7fffffff, 0x7f800000)
                else:
                    self.assertEqual(got, final)
                self.assertEqual(events, ['Seed', 'CompareExchange'] * (len(collisions) + 1))

    def test_shared_address(self):
        one, two, three = 0x3f800000, 0x40000000, 0x40400000
        for stride, offset in product(STRIDE, (-0x800000, -4, 0, 0x7ffffc)):
            word = shared_add(stride=stride, offset=offset, rd=4)
            execute = program(matrix.translate(compute(word), 1, 32))
            for a in (0, 4, 0x80000004, 0xfffffffc):
                base = (128 - a*stride - offset) & 0xffffffff
                self.assertEqual(execute([a, base, one, 0], (two,))[0], [two, three])
        for opts, want in [
            (dict(rd=5), [two, three]), (dict(rd=255), [0, three]),
            (dict(rb=255), [two, two]), (dict(ur=63, offset=112), [two, three]),
            (dict(ur=0), [two, three]), (dict(ur=62), [two, three]),
            (dict(ra=255, offset=16), [two, three]),
            (dict(ra=255, ur=63, offset=128), [two, three]),
        ]:
            run = program(matrix.translate(compute(shared_add(**opts)), 1, 32))
            self.assertEqual(run([16, 112, one, 0], (two,))[0], want)
        for pred in (0, 8):
            run = program(matrix.translate(compute(shared_add(guard=pred)), 1, 32))
            for limit in (one-1, one, one+1):
                got, events = run([24, 104, one, two, 999, 0, limit])
                enabled = (one >= limit) != bool(pred)
                self.assertEqual(got, [two, three] if enabled else [999, two])
                self.assertEqual(events, ['Seed', 'CompareExchange'] if enabled else [])

    def test_shared_controls(self):
        for sm in (70, 73, 75, 80, 89, 90, 100):
            with self.assertRaises(ValueError):
                shared_add(sm=sm)
        for opts in [dict(ur=64), dict(offset=0x800000), dict(offset=-0x800001), dict(stride=2)]:
            with self.assertRaises(ValueError):
                shared_add(**opts)

    def test_seed(self):
        for form, raw in CASES:
            with self.subTest(form=form, raw=raw):
                asm = compile_add(form, raw)
                lines = [s.split() for s in asm.splitlines() if s.strip()]
                self.assertEqual(asm.count('OpFAdd'), 1)
                if raw:
                    ptrs = {t[0] for t in lines if 'OpConvertUToPtr' in t}
                    calls = [t for t in lines if 'OpFunctionCall' in t]
                    self.assertEqual(len(calls), 2)
                    self.assertEqual(calls[0][4], calls[1][4])
                else:
                    if form == SHARED:
                        target, = [t[0] for t in lines if 'OpVariable' in t and 'Workgroup' in t]
                    else:
                        target, = [t[1] for t in lines if t[0] == 'OpName' and t[2] == '"cp_s0"']
                    ptrs = {t[0] for t in lines if 'OpAccessChain' in t and t[4] == target}
                uses = [t[2] for t in lines if ptrs.intersection(t[1:])]
                self.assertEqual(uses, ['OpAtomicCompareExchange'] * (1 if raw else 2))

    def test_retry(self):
        # Compare the prior bits even when two zeros compare equal or one NaN compares unequal to itself.
        for form in FORMS:
            for rd in ([8] if form == 0x98e else [4, 5, 6, 8, 255]):
                run = program(compile_add(form, rd=rd), storage_word=4)
                for initial, value, collisions, final in RETRIES:
                    with self.subTest(form=form, rd=rd, initial=initial, value=value):
                        (dst, got), events = run([80, 0, value, 99], collisions, initial=initial)
                        old = collisions[-1] if collisions else initial
                        self.assertEqual(dst, 99 if form == 0x98e else 0 if rd == 255 else old)
                        if final is None:
                            self.assertGreater(got & 0x7fffffff, 0x7f800000)
                        else:
                            self.assertEqual(got, final)
                        self.assertEqual(events, ['Seed', 'CompareExchange'] * (len(collisions) + 1))

    def test_controls(self):
        for form in GLOBAL:
            for size in (0, 1):
                asm = compile_add(form, size=size)
                self.assertEqual(asm.count('OpAtomicIAdd'), 1)
                self.assertNotIn('OpAtomicCompareExchange', asm)
                self.assertNotIn('OpFAdd', asm)
        for args in [(0x98c, False), (0x9a3, False), (SHARED, True)]:
            with self.assertRaises(ValueError):
                code(*args)
        with self.assertRaisesRegex(AssertionError, 'ATOMS uniform address form'):
            matrix.translate(isolated(atoms(1) | 3 << 73), 32, 32)


if __name__ == '__main__':
    unittest.main()
