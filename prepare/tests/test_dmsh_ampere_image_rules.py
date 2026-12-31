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

"""Ampere (SM86) texture, pixel, local and shared memory rules, run on values: each program is translated and its SPIR-V interpreted, with the image instructions' operands recorded."""
import functools
import itertools
from pathlib import Path
import random
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_rules import EXIT, F, alu, cbuf, inst, load, fixture, spirv
from test_dmsh_maxwell_rules import MASK, PT, RZ, signed
import test_dmsh_maxwell_run as run
from spv_caps import wide_image_atomics
from test_dmsh_maxwell_run import HANDLE, HANDLE_WORD, OFFSETS, TEXEL, c3, to_half

BACKGROUND = 0xaaaaaaaa
TEXTURE = (40, 14, 8), (54, 5, 2)    # c2[0x20], texture 0's handle
NO_FAULT = (81, 3, PT)
#         dimension's code, coordinates, whether an array
DIMS = {'1d': (0, 1, 0), '1darray': (4, 1, 1), '2d': (1, 2, 0), '2darray': (5, 2, 1), '3d': (2, 3, 0), 'cube': (3, 3, 0), 'cubearray': (7, 3, 1)}


def mov32(d, value): return inst(0x802, d, 0, [(32, 32, value), (72, 4, 15)])


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Texture(run.PixelRunner):
    def program(self, code):
        header = bytearray(0x80)
        struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
        header[0x18] = header[0x19] = 0b11111111
        header[0x48] = 15
        return bytes(header) + b''.join(code) + EXIT

    def sample(self, op, words, kind, *fields, bound=True, b=8, second=2, after=(), resident=True):
        """R0..R3 and the image instructions of one texture instruction: Ra = R4.. = words[:4], Rb = R8.. = words[4:]; the results go to R0, R1 and R[second].."""
        calls = []
        start = [inst(0xa02, 4 + i, 0, [*cbuf(HANDLE_WORD, 2), (72, 4, 15)]) if w == HANDLE else mov32(4 + i, w) if w in OFFSETS else inst(0xa02, 4 + i, 0, [*cbuf(i), (72, 4, 15)]) for i, w in enumerate(words)] + [mov32(i, BACKGROUND) for i in range(4)]
        start.append(inst(0xab9, 4, 0, [(38, 16, 4 * HANDLE_WORD), (54, 5, 2), (73, 3, 4)]))   # UR4 = the handle too
        code = inst(op, 0, 4, [(32, 8, b), (64, 8, second), *(TEXTURE if bound else ()), *(() if any(f[0] == 81 for f in fields) else (NO_FAULT,)), *fields])
        (got,), log = self.run_pixels([start + [code, *after]], c3(words), calls=calls, resident=resident, tex={'0': kind}, arch='sm86')
        self.assertNotRegex(log, 'nvalid|not implemented')
        return got, calls

    def test_tex(self):
        for kind, (dim, n, array) in DIMS.items():
            for lod, compare, offset, mask in ((0, 0, 0, 15), (0, 0, 1, 5), (1, 0, 0, 10), (2, 0, 0, 7), (3, 0, 1, 8), (0, 1, 0, 1), (1, 1, 1, 1), (3, 0, 0, 3)):
                if kind == '3d' and compare or 'cube' in kind and offset: continue
                a = [3] * array + [F(0.25), F(0.5), F(0.75)][:n]
                b = [F(2.0)] * (lod > 1) + [0x3e2] * offset + [F(0.125)] * compare
                with self.subTest(kind=kind, lod=lod, compare=compare, offset=offset):
                    got, calls = self.sample(0xb60, (a + [0] * 4)[:4] + (b + [0] * 4)[:4], kind, (61, 3, dim), (72, 4, mask), (76, 1, offset), (78, 1, compare), (87, 3, lod))
                    self.assertEqual(got, self.results(mask, (TEXEL[0],) * 4 if compare else TEXEL))
                    (op, coord, reference, operands), = calls
                    self.assertEqual([spirv.b2f(x) for x in coord], [0.25, 0.5, 0.75][:n] + [0.0] * (n == 1) + [3.0] * array)
                    self.assertEqual(reference, F(0.125) if compare else None)
                    want = {1: {'Lod': [0]}, 2: {'Bias': [F(2.0)]}, 3: {'Lod': [F(2.0)]}}.get(lod, {})
                    if offset: want['Offset'] = [v & MASK for v in (2, -2, 3)[:n]] + [0] * (n == 1)
                    self.assertEqual(operands, want)

    def test_tex_least_level(self):
        # Modes 4 (clamp) and 5 (bias, clamp): the array index's register has the least level in its high half, 8.8 fixed point, and is there without an array too
        for kind, (dim, n, array) in DIMS.items():
            for lod in (4, 5):
                a = [0x01800000 | 3 * array, F(0.25), F(0.5), F(0.75)][:n + 1]
                with self.subTest(kind=kind, lod=lod):
                    got, calls = self.sample(0xb60, (a + [0] * 4)[:4] + [F(2.0), 0, 0, 0], kind, (61, 3, dim), (72, 4, 15), (87, 3, lod))
                    (op, coord, _, operands), = calls
                    self.assertEqual((got, [spirv.b2f(x) for x in coord]), (self.results(15), [0.25, 0.5, 0.75][:n] + [0.0] * (n == 1) + [3.0] * array))
                    self.assertEqual(operands, {**({'Bias': [F(2.0)]} if lod == 5 else {}), 'MinLod': [F(1.5)]})

    def test_residency(self):
        # The predicate at 81..84: a texel read is not resident. R2 = the predicate, by SEL
        xy, grad = [F(0.25), F(0.5), 0, 0], [F(v) for v in (1.0, 2.0, 3.0, 4.0)]
        cases = [('tex', 0xb60, xy, [0] * 4, ((87, 3, 0),)), ('level', 0xb60, xy, [F(2.0), 0, 0, 0], ((87, 3, 3),)), ('compare', 0xb60, xy, [F(0.5), 0, 0, 0], ((87, 3, 0), (78, 1, 1))),
                 ('compare level', 0xb60, xy, [F(2.0), F(0.5), 0, 0], ((87, 3, 3), (78, 1, 1))), ('tld', 0xb66, [1, 2, 0, 0], [0] * 4, ((87, 3, 1),)), ('tld4', 0xb63, xy, [0] * 4, ((87, 2, 1),)),
                 ('tld4 compare', 0xb63, xy, [F(0.5), 0, 0, 0], ((78, 1, 1),)), ('txd', 0xb6c, xy, grad, ())]
        select = alu(0x007, 2, RZ, 0xffffffff, RZ, (87, 3, 3), (90, 1, 1), form=4)
        for name, op, a, b, fields in cases:
            for resident in (True, False):
                with self.subTest(case=name, resident=resident):
                    got, calls = self.sample(op, a + b, '2d', (61, 3, 1), (72, 4, 1), (81, 3, 3), *fields, after=[select], resident=resident, second=RZ)
                    self.assertEqual(len(calls), 2)
                    self.assertEqual(calls[0][1:], calls[1][1:])
                    self.assertEqual({'Sparse' in c[0] for c in calls}, {True, False})
                    self.assertEqual(got[2], 0 if resident else MASK)

    def test_packed_sources_and_half_results(self):
        # .SCR (60): all sources across Ra, Ra + 1 and Rb; .F16 (79): two halves a register
        f16 = [to_half(v) for v in TEXEL]
        got, calls = self.sample(0xb60, [F(0.25), F(0.5), 0, 0, F(2.0), 0, 0, 0], '2d', (61, 3, 1), (72, 4, 15), (87, 3, 3), (60, 1, 1), (79, 1, 1), second=RZ)
        self.assertEqual(got[:3], [f16[0] | f16[1] << 16, f16[2] | f16[3] << 16, BACKGROUND])
        self.assertEqual(calls[0][1:], ([F(0.25), F(0.5)], None, {'Lod': [F(2.0)]}))

    def test_tld(self):
        for kind, ms in (('1d', 0), ('2d', 0), ('2darray', 0), ('3d', 0), ('2dms', 1), ('2dmsarray', 1)):
            dim, n, array = DIMS[kind.replace('ms', '')]
            for lod, offset, mask in ((1, 0, 15), (3, 0, 6), (3, 1, 9)):
                if ms and (lod == 3 or offset): continue
                a = [6] * array + [11, 12, 13][:n]
                b = [2] * (lod == 3) + [0x3e2] * offset + [5] * ms
                with self.subTest(kind=kind, lod=lod, offset=offset):
                    got, calls = self.sample(0xb66, (a + [0] * 4)[:4] + (b + [0] * 4)[:4], kind, (61, 3, dim), (72, 4, mask), (76, 1, offset), (78, 1, ms), (87, 3, lod))
                    self.assertEqual(got, self.results(mask))
                    op, coord, _, operands = calls[-1]
                    self.assertEqual(coord, [11, 12, 13][:n] + [0] * (n == 1) + [6] * array)
                    want = {'Sample': [5]} if ms else {'Lod': [2 * (lod == 3)]}
                    if offset: want['Offset'] = [v & MASK for v in (2, -2, 3)[:n]] + [0] * (n == 1)
                    self.assertEqual(operands, want)

    def test_tld4(self):
        for kind in ('2d', '2darray', 'cube', 'cubearray'):
            dim, n, array = DIMS[kind]
            for component, compare, offset, mask in ((0, 0, 0, 15), (2, 0, 0, 6), (0, 1, 0, 15), (3, 0, 1, 15), (0, 1, 1, 3), (1, 0, 2, 15)):
                if 'cube' in kind and offset: continue
                a = [3] * array + [F(0.25), F(0.5), F(0.75)][:n]
                b = [[], [0x3c05], [0x04030201, 0x3c3d3e3f]][offset] + [F(0.125)] * compare
                with self.subTest(kind=kind, component=component, compare=compare, offset=offset):
                    got, calls = self.sample(0xb63, (a + [0] * 4)[:4] + (b + [0] * 4)[:4], kind, (61, 3, dim), (72, 4, mask), (76, 2, offset), (78, 1, compare), (87, 2, component))
                    for op, coord, extra, operands in calls:
                        self.assertEqual([spirv.b2f(x) for x in coord], [0.25, 0.5, 0.75][:n] + [3.0] * array)
                        self.assertEqual(extra, F(0.125) if compare else component)
                    offsets = [signed(x, 32) for call in calls for x in call[3].get('Offset', call[3].get('Offsets', []))]
                    self.assertEqual(offsets, [[], [5, -4], [1, 2, 3, 4, -1, -2, -3, -4]][offset])
                    if offset != 2: self.assertEqual(got, self.results(mask))

    def test_txd(self):
        gradients = [F(v) for v in (1.0, 2.0, 3.0, 4.0)]
        for kind in ('1d', '2d', '2darray'):
            dim, n, array = DIMS[kind]
            for offset, mask in ((0, 15), (1, 5)):
                a = ([F(0.25), F(0.5)][:n] + [0xe2 << 16 | 3 * array, 0, 0])[:4]
                with self.subTest(kind=kind, offset=offset):
                    got, calls = self.sample(0xb6c, a + gradients, kind, (61, 3, dim), (72, 4, mask), (76, 1, offset))
                    self.assertEqual(got, self.results(mask))
                    (_, coord, _, operands), = calls
                    self.assertEqual([spirv.b2f(x) for x in coord], [0.25, 0.5][:n] + [0.0] * (n == 1) + [3.0] * array)
                    # Rb: d/dx and d/dy of each coordinate in turn
                    self.assertEqual(operands['Grad'], [gradients[0], 0, gradients[1], 0] if n == 1 else [gradients[0], gradients[2], gradients[1], gradients[3]])
                    self.assertEqual(operands.get('Offset'), [2, MASK - 1][:n] + [0] * (n == 1) if offset else None)

    def test_handles_in_registers(self):
        # The .B forms take the handle first in Rb (TXD and TXQ: in Ra), the 0xf6x forms in a uniform register (40..45)
        xy, grad = [F(0.25), F(0.5)], [F(v) for v in (1.0, 2.0, 3.0, 4.0)]
        level = {'Lod': [F(2.0)]}
        cases = [('tex', 0x361, 0xf60, xy, [F(2.0)], (87, 3, 3), (xy, None, level)), ('tld', 0x367, 0xf66, [11, 12], [2], (87, 3, 3), ([11, 12], None, {'Lod': [2]})),
                 ('tld4', 0x364, 0xf63, xy, [], (87, 2, 2), (xy, 2, {})), ('txd', 0x36d, 0xf6c, xy, grad, (90, 1, 0), (xy, None, {'Grad': [grad[0], grad[2], grad[1], grad[3]]}))]
        for name, register, uniform, a, b, field, want in cases:
            for op in (register, uniform):
                with self.subTest(case=name, op=hex(op)):
                    lead = [HANDLE] * (op == register)
                    words = ((lead + a if name == 'txd' else a) + [0] * 4)[:4] + ((b if name == 'txd' else lead + b) + [0] * 4)[:4]
                    form = ((59, 1, 1),) if op == register else ((40, 6, 4), (91, 1, 1))
                    got, calls = self.sample(op, words, '2d', *form, (61, 3, 1), (72, 4, 15), field, bound=False)
                    self.assertEqual((got, calls[-1][1:]), (list(TEXEL), want))
        for op, words, form in ((0xb69, xy, None), (0x36a, xy + [0, 0, HANDLE], ((59, 1, 1),)), (0xf69, xy, ((40, 6, 4), (91, 1, 1)))):
            with self.subTest(case='tmml', op=hex(op)):
                got, calls = self.sample(op, (words + [0] * 8)[:8], '2d', *(form or ()), (61, 3, 1), (72, 4, 3), bound=form is None)
                self.assertEqual({tuple(c[1][0]) if isinstance(c[1][0], list) else tuple(c[1]) for c in calls}, {tuple(xy)})
                self.assertEqual(sorted(got[:2]), [2560, 5120])
        for op, words, form in ((0x370, [HANDLE, 1], ((59, 1, 1),)), (0xf6f, [1], ((40, 6, 4), (91, 1, 1)))):
            with self.subTest(case='txq', op=hex(op)):
                got, _ = self.sample(op, (words + [0] * 8)[:8], '2d', *form, (72, 4, 3), bound=False)
                self.assertEqual(got[:2], list(TEXEL[:2]))

    def test_queries(self):
        for query, mask, kind, want in ((0, 11, '2d', [TEXEL[0], TEXEL[1], 5]), (1, 7, '2dms', [0, 0, 8]), (1, 4, '2dms', [8])):
            with self.subTest(query=query, mask=mask):
                got, calls = self.sample(0xb6f, [1] * 8, kind, (62, 2, query), (72, 4, mask))
                self.assertEqual(got, want + [BACKGROUND] * (4 - len(want)))

    def test_fswzadd_and_covered(self):
        code = [load() + [inst(0x822, 0, 4, [(64, 8, 5), (32, 8, 0b11100100)])]]
        for lane, want in enumerate((2.0, -1.0, 1.0, 5.0)):   # the first lane's two bits are the highest
            (got,), _ = self.run_pixels(code, c3([F(3.0), F(2.0)]), lane=lane, arch='sm86')
            self.assertEqual(spirv.b2f(got[0]), want, lane)
        for helper in (False, True):
            (got,), _ = self.run_pixels([[inst(0x925, 0, 0, [(78, 3, 1), NO_FAULT])]], {}, helper, arch='sm86')
            self.assertEqual(got[0], 0 if helper else self.COVERAGE)

    def test_centroid(self):
        read = lambda location, centroid: inst(0x326, location + 2 * centroid, 0, [(64, 8, 0x20 + 4 * location), (32, 8, RZ), (76, 2, centroid), NO_FAULT])
        run.Pixel.check_centroid(self, [[read(0, 1), read(1, 0)], [read(0, 1), read(1, 0), read(1, 1)], [read(0, 0), read(1, 1)]], arch='sm86')

    def test_words_of_the_vertices(self):
        # LDTRAM: an attribute's word as the triangle's vertices hold it: vertices 0 and 1, or (72) vertex 2. An input of its own for each
        reads = {0: ['dm_pv1_0', 'dm_pv1_1'], 1: ['dm_pv1_2']}
        modules, _ = run.translate([self.program([inst(0x3ad, 0, 0, [(64, 8, (0x90 + 8) // 4), (72, 1, third)])]) for third in reads], 'ps', arch='sm86', fout={'0': 'uint'})
        for (third, names), (mod, asm) in zip(reads.items(), modules):
            with self.subTest(third=third): self.assertEqual(sorted(n for n in mod.names.values() if n.startswith('dm_pv')), names)

    def test_interpolation(self):
        for at in (0, 0x100, 0x800, 0x07000000, 0x0f000f00):
            x, y = signed(at >> 8, 4) / 16, signed(at >> 24, 4) / 16
            code = load() + [inst(0x326, 0, 0, [(64, 8, 0x20), (32, 8, 4), (76, 2, 2), NO_FAULT]), inst(0x326, 1, 0, [(64, 8, 0x20), (32, 8, RZ), NO_FAULT])]
            (got,), _ = self.run_pixels([code], c3([at]), arch='sm86')
            self.assertEqual([spirv.b2f(v) for v in got[:2]], [self.ATTRIBUTE + self.DX * x + self.DY * y, self.ATTRIBUTE])


def shared_store(r, index, size=4): return inst(0x388, 0, RZ, [(32, 8, r), (40, 24, 4 * index), (73, 3, size)])


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Surfaces(run.Surfaces):
    PREDICATED = None
    """The image rules with the handle in c2 and in a register (R12)"""
    JOB = dict(arch='sm86')

    def surface(self, ops, bound, *fields): return inst(ops[not bound], 0, 4, [(32, 8, 8), NO_FAULT, *(((40, 14, run.IMAGE), (54, 5, 2)) if bound else ((64, 8, 12),)), *fields])
    def load_raw(self, dim, size, bound): return self.surface((0xb99, 0x99a), bound, (61, 3, dim), (73, 3, size))
    def store_raw(self, dim, size, bound): return self.surface((0xb9d, 0x99e), bound, (61, 3, dim), (73, 3, size))
    def load_formatted(self, dim, mask, bound): return self.surface((0xb97, 0x998), bound, (61, 3, dim), (72, 4, mask))
    def store_formatted(self, dim, mask, bound): return self.surface((0xb9b, 0x99c), bound, (61, 3, dim), (72, 4, mask))
    def atomic(self, dim, op, size, bound): return self.surface((0x593, 0x394), bound, (61, 3, dim), (73, 3, size), (87, 4, op))
    def swap(self, dim, bound): return self.surface((0x595, 0x396), bound, (61, 3, dim), (73, 3, 0))

    def reduce(self, dim, op, bound):
        return inst(0x59f if bound else 0x3a0, 0, 4, [(32, 8, 8), (77, 3, 7), (84, 1, 1), *(((40, 14, run.IMAGE), (54, 5, 2)) if bound else ((64, 8, 12),)), (61, 3, dim), (87, 4, op)])

    def program(self, code):
        return b''.join([*load(8), inst(0xa02, 12, 0, [*cbuf(run.IMAGE, 2), (72, 4, 15)]), *(mov32(i, BACKGROUND) for i in range(4)), *code, *(shared_store(i, run.SINK + i) for i in range(4)), EXIT])


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Memory(unittest.TestCase):
    """Compute programs; the results are stored to shared words from SINK"""
    def test_local_and_shared(self):
        forms = [(0x983, 0x387, (), ()), (0x984, 0x388, (), ()), (0x983, 0x987, (), ((64, 6, 63), (91, 1, 1))), (0x984, 0x988, (), ((64, 6, 63), (91, 1, 1)))]   # local, shared; [Ra + offset], stores also with a uniform register
        cases = []
        for (ld, st, lf, sf), (size, (n, sign)) in itertools.product(forms, run.Memory.SIZES.items()):
            for offset in (0, 32) + ((n, -n) if n < 16 else ()):
                code = load() + [mov32(16, 64), mov32(17, 0xa5b6c7d8)] + [inst(st, 0, RZ, [(32, 8, 17), (40, 24, 32 + 4 * i), (73, 3, 4), *sf]) for i in range(20)]
                code += [inst(st, 0, 16, [(32, 8, 4), (40, 24, offset), (73, 3, size), *sf]), inst(ld, 20, 16, [(40, 24, offset), (73, 3, size)])]
                code += [shared_store(20 + i, run.SINK + i) for i in range(max(1, n // 4))]
                code += [inst(ld, 8, RZ, [(40, 24, 64 + offset & ~3), (73, 3, 4)]), shared_store(8, run.SINK + 4), EXIT]
                cases.append((size, n, sign, offset, b''.join(code)))
        modules, _ = run.translate([c[-1] for c in cases], arch='sm86')
        words = (0x8182f384, 0x01020304, 0xfffefdfc, 0x7f008000)
        for (size, n, sign, offset, _), (mod, _) in zip(cases, modules):
            with self.subTest(size=size, offset=offset):
                shared, *_ = run.execute(mod, c3(words))
                data = struct.pack('<4I', *words)[:n]
                want = [int.from_bytes(data, 'little', signed=sign) & MASK] if n < 4 else struct.unpack(f'<{n // 4}I', data)
                self.assertEqual([shared[run.SINK + i] for i in range(len(want))], list(want))
                memory = bytearray(struct.pack('<I', 0xa5b6c7d8))
                memory[offset % 4:offset % 4 + min(n, 4)] = data[:4]
                self.assertEqual(shared[run.SINK + 4], int.from_bytes(memory, 'little'))

    def test_global(self):
        # LDG and STG through c0's storage buffer 0 (its address is run.STORAGE), in the register form and the form with a uniform register (91; a pair where 90 is set)
        address = [inst(0xa02, 2 + i, 0, [*cbuf(0x44 + i, 0), (72, 4, 15)]) for i in range(2)]
        cases = []
        for (ld, st, form), (size, (n, sign)) in itertools.product(((0x381, 0x386, ((72, 1, 1),)), (0x981, 0x986, ((90, 1, 1), (91, 1, 1), (76, 1, 1)))), run.Memory.SIZES.items()):
            if n < 4: continue
            for offset in (0, 16, -16):
                extra = ((64, 3, 0),) if ld == 0x981 else ()
                ur = ((64, 6, 63),) if st == 0x986 else ()
                cases.append((size, n, offset, 'load', address + [inst(ld, 0, 2, [(40, 24, offset), (73, 3, size), (32, 6, 63) if ld == 0x981 else (32, 6, 0), NO_FAULT, *form, *extra])] + [shared_store(i, run.SINK + i) for i in range(n // 4)]))
                cases.append((size, n, offset, 'store', address + load() + [inst(st, 0, 2, [(32, 8, 4), (40, 24, offset), (73, 3, size), *form, *ur])]))
        cases.append((4, 4, 0, 'cas', address + load() + [inst(0x3a9, 0, 2, [(32, 8, 4), (64, 8, 5), (40, 24, 0), (72, 1, 1), NO_FAULT]), shared_store(0, run.SINK)]))
        modules, _ = run.translate([b''.join(c[-1]) + EXIT for c in cases], arch='sm86')
        words = (0x8182f384, 0x01020304, 0xfffefdfc, 0x7f008000)
        memory = {i: 0x1000 + i for i in range(16)}
        for (size, n, offset, kind, _), (mod, _) in zip(cases, modules):
            with self.subTest(size=size, offset=offset, kind=kind):
                at = 4 + offset // 4
                before = memory | ({at: words[0]} if kind == 'cas' else {})
                shared, storage, _ = run.execute(mod, c3(words) | {('c0', 0x44): run.STORAGE}, before)
                if kind == 'load': self.assertEqual([shared[run.SINK + i] for i in range(n // 4)], [memory[at + i] for i in range(n // 4)])
                elif kind == 'store': self.assertEqual(storage, memory | {at + i: words[i] for i in range(n // 4)})
                else: self.assertEqual((shared[run.SINK], storage), (words[0], before | {at: words[1]}))

    def test_push_blocks(self):
        # Compute's c0: 4 bytes of block 0, 8 of block 1, 8 of block 2 and 20 of block 7, each from a 16-byte boundary, then one uniform slot. Block k is c24 + 0x100 k
        layout = dict(nvn2_cs=[1, 0, 0, 0x70, 4, 0, 0, 8], push_blocks=[8, 0, 0, 0, 0, 20])
        read = {0x10: ('c24', 0), 0x24: ('c24', 0x104 // 4), 0x34: ('c24', 0x204 // 4), 0x40: ('c24', 0x700 // 4), 0x50: ('c24', 0x710 // 4), 0x60: ('c0', 0x210 // 4)}
        code = b''.join(inst(0xa02, i, 0, [*cbuf(at // 4, 0), (72, 4, 15)]) + shared_store(i, run.SINK + i) for i, at in enumerate(read)) + EXIT
        ((mod, _),), _ = run.translate([code], arch='sm86', **layout)
        shared, *_ = run.execute(mod, {word: 100 + i for i, word in enumerate(read.values())})
        self.assertEqual([shared[run.SINK + i] for i in range(len(read))], [100 + i for i in range(len(read))])

    def test_wide_image_maximum_through_a_register(self):
        # SURED.D.MAX.U64 with its handle in a register that a constant fills: the same image as with the handle in the instruction
        load_handle = inst(0xa02, 12, 0, [*cbuf(run.IMAGE, 2), (72, 4, 15)])
        code = b''.join([*load(8), load_handle, inst(0x3a0, 0, 4, [(32, 8, 8), (64, 8, 12), (77, 3, 7), (84, 1, 1), (61, 3, 3), (73, 3, 2), (87, 4, 2)]), EXIT])
        ((_, asm),), _ = run.translate_jobs([(code, 'cs', dict(arch='sm86'))], rewrite=wide_image_atomics)
        self.assertRegex(asm, r'OpTypeImage %\d+ 2D .*R64ui')
        self.assertEqual(asm.count('OpAtomicUMax'), 1)

    def test_uniform_global(self):
        # LDCG: one or two uniform registers from the address in a uniform pair plus a signed offset, and 0 where the uniform predicate says to skip it
        address = [inst(0xab9, 12, 0, [(38, 16, 4 * 0x44), (73, 3, 5)]), inst(0xab9, 20, 0, [(38, 16, 0), (54, 5, 3), (73, 3, 4)]),
                   inst(0x28c, 0, 20, [(32, 6, 63), (68, 3, PT), (76, 3, 5), (81, 3, 2), (84, 3, PT), (87, 3, PT), (91, 1, 1)])]   # UP2 = c3[0] != 0
        cases = [(size, offset, up) for size in range(6) for offset in (0, 16, -16) for up in (PT, 2)]
        out = [x for i in range(2) for x in (inst(0xc02, i, 0, [(32, 6, 8 + i), (72, 4, 15), (91, 1, 1)]), shared_store(i, run.SINK + i))] + [EXIT]
        modules, _ = run.translate([b''.join(address + [inst(0x8b8, 8, 12, [(38, 32, offset), (73, 3, size), (87, 3, up), (90, 1, up == PT), (91, 1, 1)])] + out) for size, offset, up in cases], arch='sm86')
        memory = {i: 0x9181f1e0 + i for i in range(16)}
        for (size, offset, up), (mod, _) in zip(cases, modules):
            n, sign = run.Memory.SIZES[size]
            data = b''.join(struct.pack('<I', memory[4 + offset // 4 + i]) for i in range(2))[:n]
            loaded = [int.from_bytes(data, 'little', signed=sign) & MASK] if n < 8 else list(struct.unpack('<2I', data))
            for skip in ((0, 1) if up != PT else (0,)):
                with self.subTest(size=size, offset=offset, predicate=up, skip=skip):
                    shared, _, _ = run.execute(mod, c3([skip]) | {('c0', 0x44): run.STORAGE}, memory)
                    self.assertEqual([shared[run.SINK + i] for i in range(len(loaded))], [0] * len(loaded) if skip else loaded)

    def test_atomics(self):
        # ATOMG and RED on storage buffer 0, ATOMS on a shared word; other invocations' stores between the read and the swap are kept
        address = [inst(0xa02, 2 + i, 0, [*cbuf(0x44 + i, 0), (72, 4, 15)]) for i in range(2)]
        cases = []
        for name, sizes in {**{op: (run.U32, run.S32) for op in run.OPS}, 'fadd': (run.F32, run.F16X2), 'fmin': (run.F32, run.F16X2), 'fmax': (run.F32, run.F16X2)}.items():
            for size in sizes:
                op = name[1:] if name[0] == 'f' else name
                field = run.OPS.index(op)
                cases.append(('atomg', op, size, address + load() + [inst(0x9a8, 0, 2, [(32, 8, 5), (64, 6, 63), (70, 1, 1), (73, 3, size), NO_FAULT, (87, 4, field), (91, 1, 1)]), shared_store(0, run.SINK)]))
                if op != 'exchange': cases.append(('red', op, size, address + load() + [inst(0x98e, 0, 2, [(32, 8, 5), (64, 6, 63), (73, 3, size), NO_FAULT, (87, 3, field), (90, 1, 1), (91, 1, 1)])]))
                if size in (run.U32, run.S32) and not (op in ('inc', 'dec') and size == run.S32):
                    cases.append(('atoms', op, size, load() + [shared_store(4, 3), inst(0x38c, 0, RZ, [(32, 8, 5), (40, 24, 12), (73, 3, size), (87, 4, field)]), shared_store(0, run.SINK)]))
        modules, _ = run.translate([b''.join(c[-1]) + EXIT for c in cases], arch='sm86')
        for (name, op, size, _), (mod, asm) in zip(cases, modules):
            for old, b in {run.F32: run.FLOATS, run.F16X2: run.HALVES}.get(size, run.INTEGERS):
                for between in ((), (6,)):
                    if between and (name == 'atoms' or 'OpAtomicCompareExchange' not in asm): continue
                    with self.subTest(form=name, op=op, size=size, old=hex(old), b=hex(b), between=between):
                        shared, storage, seen = run.execute(mod, c3([old, b]) | {('c0', 0x44): run.STORAGE}, {4: old}, between)
                        seen = old if seen is None else seen
                        self.assertEqual(shared[3] if name == 'atoms' else storage[4], run.result(op, size, seen, b))
                        if name != 'red': self.assertEqual(shared[run.SINK], seen)

    def test_barrier_moves_and_cache_control(self):
        # They only order threads or caches, so the words around them stay as they are. BAR.SYNC (0xb1d, and 0x31d with barrier RZ) is the workgroup's barrier.
        # So do MEMBAR and ERRBAR; the two other NOPs do nothing.
        quiet = [inst(0x992), inst(0x9ab), inst(0x357), inst(0x957), inst(0x355, 20, 0, [(24, 4, 3)]), inst(0x355, RZ, 0, [(24, 4, 3), (84, 1, 1)]), inst(0x356, 0, 0, [(24, 4, 3), (32, 8, 20)]), inst(0x98f, 0, RZ, [(87, 4, 4)]),
                 alu(0x15d, 0, 0, 10, RZ, (87, 3, PT), form=4)]
        modules, _ = run.translate([b''.join(load() + quiet + [bar, shared_store(4, run.SINK), EXIT]) for bar in (inst(0xb1d), inst(0x31d, 0, RZ, [(32, 8, RZ), (87, 3, PT)]))], arch='sm86', local=[4, 1, 1])
        for mod, asm in modules:
            self.assertEqual(asm.count('OpControlBarrier'), 1)
            self.assertEqual(run.execute(mod, c3([77, 0, 0, 0]))[0], {run.SINK: 77})

    def test_program_address(self):
        # LEPC: its own place in the program, the second word 0
        ((mod, _),), _ = run.translate([b''.join([inst(0x357)] * 3 + [inst(0x34e, 0)] + [shared_store(i, run.SINK + i) for i in range(2)] + [EXIT])], arch='sm86')
        self.assertEqual(run.execute(mod, {})[0], {run.SINK: 48, run.SINK + 1: 0})

    def test_system_registers(self):
        registers = {0x20: 2 | 1 << 16, 0x21: 2, 0x22: 1, 0x23: 0, 0x25: 3, 0x26: 5, 0x27: 7}
        cases = [(op, sr) for op in (0x919, 0x9c3, 0x805) for sr in registers]
        read = lambda op, sr: [inst(op, 0, 0, [(72, 8, sr)]), *([inst(0xc02, 0, 0, [(32, 6, 0), (72, 4, 15), (91, 1, 1)])] if op == 0x9c3 else [])]
        modules, _ = run.translate([b''.join(read(op, sr) + [shared_store(0, run.SINK), EXIT]) for op, sr in cases], arch='sm86', local=[4, 2, 1])

        class Placed(run.Lane):
            def load(self, p, tid):
                v = {'WorkgroupId': (3, 5, 7), 'LocalInvocationId': (2, 1, 0)}.get(self.mod.builtin.get(p.key)) if p.mem == 'in' else None
                return super().load(p, tid) if v is None else spirv.getpath(v, p.path)

        for (op, sr), (mod, _) in zip(cases, modules):
            with self.subTest(op=hex(op), register=hex(sr)):
                env = run.Env(mod, {})
                for _ in Placed(env, 0).run(): pass
                self.assertEqual(next(iter(env.shared.values())), registers[sr])

    def test_warp(self):
        # A warp of 32 lanes with a different word each: R4 = the word, R5 = its group of four lanes' word, R6 = the same everywhere
        values = [(0x9e3779b9 * (i + 1)) & MASK for i in range(32)]
        operations = {0: lambda a, b: a & b, 1: lambda a, b: a | b, 2: lambda a, b: a ^ b, 3: lambda a, b: a + b & MASK, 4: min, 5: max, 12: lambda a, b: min(a, b, key=signed), 13: lambda a, b: max(a, b, key=signed)}
        lane = [inst(0x919, 7, 0, [(72, 8, 0)])]   # R7 = the lane
        word = lane + [inst(0x984, 4, 7, [(78, 2, 1), (40, 24, 256), (73, 3, 4)]), alu(0x12, 8, 7, 0x1c, RZ, (72, 8, 0xc0), (81, 3, PT), (87, 3, PT), (90, 1, 1), form=4),
                       inst(0x984, 5, 8, [(78, 2, 1), (40, 24, 256), (73, 3, 4)]), inst(0x984, 6, RZ, [(40, 24, 256), (73, 3, 4)])]
        out = [inst(0x388, 0, 7, [(78, 2, 1), (32, 8, 0), (40, 24, 512), (73, 3, 4)]), EXIT]
        from_uniform = inst(0xc02, 0, 0, [(32, 6, 0), (72, 4, 15), (91, 1, 1)])
        match = lambda register, any_lane: inst(0x3a1, 0, register, [(79, 1, any_lane), (81, 3, PT if any_lane else 0)])
        cases = [(f'redux {op}', [inst(0x3c4, 0, 4, [(78, 3, op & 7), (73, 1, op >> 3)]), from_uniform], lambda op=op: [functools.reduce(operations[op], values)] * 32) for op in operations]
        cases += [('match any', [match(5, 1)], lambda: [0xf << (i & 0x1c) for i in range(32)]), ('match all', [match(6, 0)], lambda: [MASK] * 32), ('match all, not', [match(5, 0)], lambda: [0] * 32)]
        # MOVM.16A transposes the 16x16 matrix of halves held by the warp (lane 4r + t: row r, columns 2t, 2t + 1): the lane's halves are at the mirrored place of the other triangle
        halves = lambda r, c: values[4 * (r % 8) + c // 2 % 4] >> 16 * (c & 1) & 0xffff
        cases += [('movm', [inst(0x23a, 0, 0, [(32, 8, 4), (24, 8, 4)])], lambda: [halves(2 * (i & 3), i >> 2) | halves(2 * (i & 3) + 1, i >> 2) << 16 for i in range(32)])]
        modules, _ = run.translate([b''.join(word + code + out) for _, code, _ in cases], arch='sm86', local=[32, 1, 1], shared=1024)
        for (name, _, want), (mod, _) in zip(cases, modules):
            with self.subTest(case=name):
                got = self.warp(mod, values)
                self.assertEqual([hex(got[128 + i]) for i in range(32)], [hex(w) for w in want()])

    def warp(self, mod, values):
        """Runs 32 lanes with the shared words from 64 on = values → {shared word: what was stored}"""
        env = run.Env(mod, {})

        class InWarp(run.Lane):
            def load(self, p, tid):
                builtin = self.mod.builtin.get(p.key) if p.mem == 'in' else None
                if builtin == 'SubgroupLocalInvocationId': return self.lane
                if p.mem == 'shared' and 0 <= p.path[0] - 64 < len(values): return values[p.path[0] - 64]
                return super().load(p, tid)

        lanes = [InWarp(env, i).run() for i in range(32)]
        requests = [next(x) for x in lanes]
        while requests:
            kind = requests[0][0]
            if kind == 'ballot': answers = [(sum(1 << i for i, q in enumerate(requests) if q[2]), 0, 0, 0)] * 32
            else: answers = [requests[q[3]][2] if q[3] < 32 else 0 for q in requests]
            requests = [q for q in (step(x, a) for x, a in zip(lanes, answers)) if q]
        return {path[0]: v for (_, path), v in env.shared.items()}

    def test_half_matrices(self):
        # HMMA D = A (16 x k) * B (k x 8) + C with a single-precision C and D: k = 8 or 16. Lane 4g + t holds A's rows g and g + 8 and B's column g, at k = 2t and 2t + 1 (+ 8 in
        # the registers after), and C's and D's rows g and g + 8 at columns 2t and 2t + 1
        small = random.Random(4)
        for k in (8, 16):
            a, b, c = ([[float(small.randint(-6, 6)) for _ in range(columns)] for _ in range(rows)] for rows, columns in ((16, k), (k, 8), (16, 8)))
            pack = lambda x, y: to_half(F(x)) | to_half(F(y)) << 16
            registers = [[pack(a[g + 8 * (r & 1)][2 * t + 8 * (r >> 1)], a[g + 8 * (r & 1)][2 * t + 1 + 8 * (r >> 1)]) for g in range(8) for t in range(4)] for r in range(k // 4)]
            registers += [[pack(b[2 * t + 8 * r][g], b[2 * t + 1 + 8 * r][g]) for g in range(8) for t in range(4)] for r in range(k // 8)]
            registers += [[F(c[g + 8 * (r >> 1)][2 * t + (r & 1)]) for g in range(8) for t in range(4)] for r in range(4)]
            names = [*range(8, 8 + k // 4), *range(12, 12 + k // 8), *range(16, 20)]
            code = [inst(0x919, 7, 0, [(72, 8, 0)])] + [inst(0x984, name, 7, [(78, 2, 1), (40, 24, 256 + 128 * i), (73, 3, 4)]) for i, name in enumerate(names)]
            code += [inst(0x23c, 0, 8, [(32, 8, 12), (64, 8, 16), (75, 1, k // 16), (76, 1, 1)])] + [inst(0x388, 0, 7, [(78, 2, 1), (32, 8, r), (40, 24, 2048 + 128 * r), (73, 3, 4)]) for r in range(4)] + [EXIT]
            ((mod, _),), _ = run.translate([b''.join(code)], arch='sm86', local=[32, 1, 1], shared=4096)
            got = self.warp(mod, [v for r in registers for v in r])
            for row, column in itertools.product(range(16), range(8)):
                with self.subTest(k=k, row=row, column=column):
                    word = got[512 + 32 * (2 * (row // 8) + column % 2) + 4 * (row % 8) + column // 2]
                    self.assertEqual(spirv.b2f(word), sum(a[row][i] * b[i][column] for i in range(k)) + c[row][column])


def step(generator, value):
    try: return generator.send(value)
    except StopIteration: return None


if __name__ == '__main__':
    unittest.main()
