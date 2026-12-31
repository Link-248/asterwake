#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Ampere forms no captured game has yet, run on values: VABSDIFF, PLOP3.SIGN, every source of I2I, IDP and F2IP, images through a uniform register, SURED on signed numbers and
more than 256 deferred writes at once. What could not be shown to be right stays refused (Refused), and one of the new forms that never runs changes nothing (NeverRun)."""
import itertools
import math
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_image_rules as images
import test_dmsh_ampere_rules as rules
from test_dmsh_ampere_rules import EXIT, F, INTS, MASK, PT, RZ, alu, cbuf, inst, load, predicate, run, signed, spirv

NONE = (81, 3, PT)
IMM = 0x85f37f09
B = {1: 5, 4: IMM, 5: 1, 6: 5}   # the B operand of each form: R5, the immediate, c3[1], UR5
TO_UNIFORM = rules.load_uniform()
EDGES = [(a & MASK, b & MASK, c & MASK, 0) for a, b, c in ((0, 0, 0), (-1, 1, 2), (1 << 31, -1, 5), (1 << 31, (1 << 31) - 1, -1), (127, 128, 0), (-128, -129, 0), (0x7fff, 0x8000, 0), (-0x8000, -0x8001, 7), (300, -300, 9))] + INTS


def b_of(w, form): return IMM if form == 4 else w[1]
def lane(v, at, bits, sign): return signed(v >> at, bits) if sign else v >> at & (1 << bits) - 1


class Values(rules.Checks):
    def forms(self, op, *fields, a=4, c=6):
        return [(form, TO_UNIFORM + [alu(op, 0, a, B[form], c, *fields, form=form)]) for form in B]

    def test_vabsdiff(self):
        cases = [(code, (form, s)) for s in (0, 1) for form, code in self.forms(0x014, NONE, (73, 1, s))]

        def reference(w, form, s):
            a, b = (signed(v, 32) if s else v for v in (w[0], b_of(w, form)))
            return abs(a - b) + w[2]

        self.check(cases, reference, EDGES)

    def test_i2i(self):
        cases = [(TO_UNIFORM + [alu(0x038, 0, 0, B[form], 0, (76, 2, m), form=form)], (form, m)) for form in B for m in range(4)]
        limits = (0, 255), (-128, 127), (0, 65535), (-32768, 32767)
        self.check(cases, lambda w, form, m: min(max(signed(b_of(w, form), 32), limits[m][0]), limits[m][1]), EDGES)

    def test_idp(self):
        cases = [(code, (form, sa, sb, two, h)) for sa, sb, (two, h) in itertools.product((0, 1), (0, 1), ((0, 0), (1, 0), (1, 1)))
                 for form, code in self.forms(0x026, (73, 1, sa), (74, 1, sb), (76, 1, two), (77, 1, h))]

        def reference(w, form, sa, sb, two, h):
            n = 16 if two else 8
            return w[2] + sum(lane(w[0], i * n, n, sa) * lane(b_of(w, form), 16 * h + 8 * i, 8, sb) for i in range(32 // n))

        self.check(cases, reference, EDGES)

    def test_f2ip(self):
        cases = [(TO_UNIFORM + [alu(0x043, 0, 4, F(-3.5) if form == 4 else B[form], RZ, (74, 1, 1), (76, 1, s), (78, 2, r), form=form)], (form, s, r)) for form in B for s in (0, 1) for r in range(4)]

        def byte(bits, s, r):
            v = spirv.b2f(bits)
            if math.isnan(v): return 0
            v = min(max(v, -128.0 if s else 0.0), 127.0 if s else 255.0)
            return (round, math.floor, math.ceil, math.trunc)[r](v) & 255

        words = [F(v) for v in (0.0, 0.5, 1.5, 2.5, -0.5, -1.5, -2.5, 126.5, 127.5, -127.5, -128.5, 254.5, 255.5, 1e9, -1e9, math.inf, -math.inf)] + [0x7fc00000]
        self.check(cases, lambda w, form, s, r: byte(w[0], s, r) << 8 | byte(F(-3.5) if form == 4 else w[1], s, r), [(a, b, 0, 0) for a, b in zip(words, words[5:] + words[:5])])

    def test_plop3_sign(self):
        cases = [([alu(0x01f, 0, 4, 5, 6, (72, 8, lut), (81, 3, 1), (84, 3, PT)), predicate(1, 0)], (lut,)) for lut in (0x42, 0x24, 0x80, 0xfe, 0x01, 0x96)]
        words = [tuple(0x80000000 | i if v else 0x7fffffff - i for i, v in enumerate(p)) + (0,) for p in itertools.product((0, 1), repeat=3)]
        self.check(cases, lambda w, lut: lut >> ((w[0] >> 31) * 4 + (w[1] >> 31) * 2 + (w[2] >> 31)) & 1, words)

    def test_deferred_writes(self):
        # 200 guarded moves behind write barriers nothing waits for before the last instruction: two shadow registers each, the value and its guard
        def ctrl(op, guard=PT, barrier=7, wait=0):
            v = int.from_bytes(op, 'little') & ~(15 << 12 | 7 << 110 | 63 << 116)
            return (v | guard << 12 | barrier << 110 | wait << 116).to_bytes(16, 'little')

        code = [images.mov32(20 + i, 5) for i in range(200)] + [alu(0x0c, 0, 4, 100, RZ, (76, 3, 6), (68, 3, PT), (81, 3, 1), (84, 3, PT), (87, 3, PT), form=4)]   # P1 = R4 >= 100
        code += [ctrl(images.mov32(20 + i, 3 * i + 7), 1, i % 6) for i in range(200)]
        code += [ctrl(inst(0x202, k, 0, [(32, 8, r), (72, 4, 15)]), wait=63) for k, r in enumerate((20, 150, 219))]
        self.check([(code, ())], lambda w: [7, 397, 604] if w[0] >= 100 else [5, 5, 5], [(0, 0, 0, 0), (100, 0, 0, 0), (5000, 0, 0, 0)])


class Slots(rules.Checks):
    def test_vabsdiff_slots(self):
        """The immediate, constant or uniform register as the B and as the C operand, and never the integer register of the same number"""
        def code(form, sign):
            slot = {1: [(32, 8, 5), (64, 8, 6)], 2: [(32, 32, 2), (64, 8, 5)], 3: [*cbuf(2), (64, 8, 5)], 4: [(32, 32, 0x7fffffff), (64, 8, 6)],
                    5: [*cbuf(1), (64, 8, 6)], 6: [(32, 6, 5), (64, 8, 6), (91, 1, 1)], 7: [(32, 6, 6), (64, 8, 5), (91, 1, 1)]}[form]
            other = {3: 6, 7: 6, 5: 5, 6: 5}.get(form)
            return TO_UNIFORM + ([images.mov32(other, 0xdeadbeef)] if other else []) + [inst(form << 9 | 0x14, 0, 4, [*slot, NONE, (73, 1, sign)])]
        self.check([(code(form, sign), (sign,)) for form in range(1, 8) for sign in (0, 1)], lambda w, sign: 1 if sign else 3, [(0x80000000, 0x7fffffff, 2, 0)])

    def test_not_the_integer_register(self):
        cases = []
        for form, b in ((5, 1), (6, 5)):
            for op, a, c, fields, words, want in ((0x38, 0, 0, [(76, 2, 1)], (0, 0xffffff7f, 0, 0), 0xffffff80), (0x43, 4, RZ, [(74, 1, 1), (76, 1, 1)], (F(2.5), F(-3.5), 0, 0), 0x02fc),
                                                  (0x26, 4, 6, [(73, 1, 1), (74, 1, 1), (76, 1, 1), (77, 1, 1)], (0x0003fffe, 0xff040201, 5, 0), 0xfffffffa)):
                self.check([(TO_UNIFORM + [images.mov32(5, 0), alu(op, 0, a, b, c, *fields, form=form)], ())], lambda w: want, [words])


class OnTheChip(rules.Checks):
    """Options of the half-float instructions against a Jetson Orin: inputs and the result the chip gave (nxnative's recordings, MIT License, runtime/vulkan/tests/ampere_orin)"""
    ROWS = {
        'hfma2': [(0x3c004118, 0xbd9b0400, 0xc0ca348e, 0xc398348f), (0x7bff89eb, 0xa5c22416, 0xb82b4a5d, 0xe5c24a5d), (0x3c01473c, 0xb98a7aad, 0x800141ff, 0xb98b7c00), (0xc17a2c1f, 0xba2f865f, 0xd09320a5, 0xd04f20a4), (0xb5eb1e2f, 0x42f64176, 0x874671fa, 0xbd2671fa), (0x3c914f07, 0xb078ee47, 0x3c004248, 0x3abafc00)],
        'hfma2_ftz': [(0x408903ff, 0xf1ef396b, 0xe004b165, 0xf6dab165), (0x02274b8e, 0x3c0141c4, 0x43633555, 0x4363517d), (0xcb434248, 0xbbf8fbff, 0x03ffb2d8, 0x4b3cfc00), (0x05a2087e, 0x03fff41f, 0x3c01c30c, 0x3c01c5d6), (0x8a1309f4, 0x0200438f, 0xf117c272, 0xf117c272), (0x04008001, 0xc27ff27d, 0x34a2b572, 0x34a1b572)],
        'hfma2_relu': [(0xb65a7bff, 0x4599c29b, 0x65421485, 0x65400000), (0xc0af3dff, 0x68d2db86, 0x8e93e77a, 0x00000000), (0x3c01a738, 0xf3880200, 0xb455096a, 0x00000963), (0x3e9f3cd2, 0xc3713800, 0x3c000200, 0x000038d2), (0x407e40e6, 0x39f5c038, 0x42ff37c8, 0x452c0000), (0x0001e9db, 0x3c008001, 0x3d6b40b3, 0x3d6b40b3)],
        'hmul2_ftz': [(0x41913555, 0x3fa58608, 0x45528000), (0x1b973e86, 0xc1320001, 0xa0ee0000), (0x4248288c, 0x3c001462, 0x42480000), (0x3bff0200, 0x4189c7b6, 0x41888000), (0xf3d2eff9, 0x0001c033, 0x8000742f), (0x4192dd19, 0x405f8001, 0x46160000)],
        'hadd2_ftz': [(0x8001daa3, 0x03ff6e45, 0x00006e10), (0x8001b0ee, 0x0400fbee, 0x0400fbee), (0x2a343bff, 0x03ff91f6, 0x2a343bfe), (0x02003800, 0xa86b40d4, 0xa86b41d4), (0x90085640, 0x0200fc00, 0x9008fc00), (0x9f983c00, 0x03ff1e34, 0x9f983c06)],
        'f2fp_pack_f16x2_relu': [(0xc05915a2, 0x33000000, 0x00000000), (0x40ccb05e, 0xffc00000, 0x46667fff), (0x3f000000, 0x80000000, 0x38000000), (0x40535cbc, 0xbf800000, 0x429b0000), (0x5b3150d9, 0xc0e09e25, 0x7c000000), (0x3effffff, 0xc014912f, 0x38000000)],
        'f2fp_pack_bf16x2': [(0xc0aa33ac, 0xcae248b7, 0xc0aacae2), (0x398cf59a, 0x3cceba79, 0x398d3ccf), (0xc5444a73, 0xc66ea7ea, 0xc544c66f), (0x3f000000, 0x3f000000, 0x3f003f00), (0x363609f5, 0x429a7007, 0x3636429a), (0x3ea2f983, 0xbe9f0778, 0x3ea3be9f)],
    }

    def test_recorded(self):
        everywhere = (87, 3, PT)
        code = {'hfma2': alu(0x35, 0, 4, 5, 6), 'hfma2_ftz': alu(0x35, 0, 4, 5, 6, (80, 1, 1)), 'hfma2_relu': alu(0x35, 0, 4, 5, 6, (79, 1, 1), everywhere),
                'hmul2_ftz': alu(0x32, 0, 4, 5, 0, (80, 1, 1)), 'hadd2_ftz': alu(0x30, 0, 4, 5, 0, (80, 1, 1)),
                'f2fp_pack_f16x2_relu': alu(0x3e, 0, 4, 5, RZ, (75, 1, 1)), 'f2fp_pack_bf16x2': alu(0x3e, 0, 4, 5, RZ, (76, 1, 1))}
        for name, rows in self.ROWS.items():
            want = {(*r[:-1], 0, 0)[:4]: r[-1] for r in rows}
            with self.subTest(name): self.check([([code[name]], ())], lambda w: want[tuple(w)], list(want))


def refused(code, stage='cs', **job):
    try: run.translate([code], stage, arch='sm86', **job)
    except AssertionError: return True
    return False


@unittest.skipUnless(rules.fixture.XLATE, 'requires dmsh_xlate')
class Refused(unittest.TestCase):
    def test_refused(self):
        """Forms whose result could not be shown to be right, and fields nobody has seen"""
        LOAD, STORE = [(61, 3, 3), (64, 32, 0x081e0f00), (40, 6, 12)], [(61, 3, 3), (64, 32, 0x08100f00), (40, 6, 12), (32, 8, 8)]
        reduce = [(32, 8, 8), (40, 14, 0x20), (54, 5, 2), (61, 3, 3), (77, 3, 7), (84, 1, 1), (73, 3, 1)]
        forms = {'WARPSYNC by register': inst(0x348, 0, 0, [(32, 8, 5)]), 'F2FP.BF16 rounded down': alu(0x3e, 0, 4, 5, RZ, (76, 1, 1), (79, 2, 1)), 'SULD.B by uniform': inst(0xf99, 0, 4, LOAD), 'SUST.B by uniform': inst(0xf9d, 0, 4, STORE),
                 'SUST with two channels': inst(0xf9b, 0, 4, STORE[:1] + [(64, 32, 0x08100500)] + STORE[2:]), 'SULD into a predicate': inst(0xf97, 0, 4, LOAD[:1] + [(64, 32, 0x08120f00)] + LOAD[2:]),
                 'SUST of an unknown dimension': inst(0xf9b, 0, 4, [(61, 3, 6)] + STORE[1:]), 'SURED.S32.INC': inst(0x59f, 0, 4, [*reduce, (87, 4, 3)]), 'SURED.S32 operation 8': inst(0x59f, 0, 4, [*reduce, (87, 4, 8)]),
                 'SURED operation 8': inst(0x59f, 0, 4, [*reduce[:-1], (87, 4, 8)]), 'SURED.STRONG.SYS': struct.pack('<QQ', 0x60804a000600759f, 0x004fe20001114000), 'I2I with a stray bit': alu(0x38, 0, 0, 1, 0, (32, 1, 1), form=5),
                 'VABSDIFF with a stray bit': alu(0x14, 0, 4, 5, 6, NONE, (40, 1, 1)), 'VABSDIFF by handle': alu(0x14, 0, 4, 1, 6, NONE, (91, 1, 1), form=5)}
        for name, code in forms.items():
            with self.subTest(name): self.assertTrue(refused(code + EXIT))
        good = inst(0xf97, 0, 4, LOAD), inst(0xf9b, 0, 4, STORE), inst(0x59f, 0, 4, [*reduce, (87, 4, 2)])
        for code in good: self.assertFalse(refused(code + EXIT))

    def test_unsupported_shared_add(self):
        # ATOMS.ADD on a shared word works. A double word must stop translation, never return a made-up zero.
        def shader(size):
            add = inst(0x38c, 0, RZ, [(32, 8, 4), (73, 3, size)])
            return b''.join(load(2) + [add, images.shared_store(0, run.SINK), EXIT])

        [(_, asm)], _ = run.translate([shader(run.U32)], arch='sm86')
        self.assertIn('OpAtomicIAdd', asm)
        with self.assertRaisesRegex(AssertionError, 'atomic Add of U64'):
            run.translate([shader(2)], arch='sm86')

    def test_indexed_patch_store(self):
        header = bytearray(128); struct.pack_into('<III', header, 0, 1 | 4 << 5 | 2 << 10, 0, 4 << 24)
        for base in (0, 0x10): self.assertTrue(refused(bytes(header) + images.mov32(5, 8) + inst(0x322, 0, 5, [(32, 8, 8), (40, 10, base), (64, 8, RZ), (76, 1, 1)]) + EXIT, 'tcs'))


@unittest.skipUnless(rules.fixture.XLATE, 'requires dmsh_xlate')
class NeverRun(unittest.TestCase):
    def test_no_trace(self):
        """@!PT before an instruction: the module is the one without it, though an indexed load's banks and the stores are looked for in every instruction"""
        ldc = inst(0xb82, 0, 4, [(73, 3, 4), (78, 2, 2)])
        dead = [inst(op, 0, 0, [(15, 1, 1), (54, 5, bank), (38, 16, at)]) for op in (0xa38, 0x614, 0xa14, 0xa24, 0xa10, 0xb82) for bank, at in ((29, 0x100), (7, 8))]
        dead += [inst(op, 0, 0, [(15, 1, 1)]) for op in (0xf97, 0xf9b, 0x826, 0x21f)]
        tail = [ldc, images.shared_store(0, run.SINK), EXIT]
        modules, _ = run.translate([b''.join(load() + x + tail) for x in ([], *([d] for d in dead))], arch='sm86')
        for m in modules[1:]: self.assertEqual(m[1], modules[0][1])


@unittest.skipUnless(rules.fixture.XLATE and rules.fixture.VAL and rules.fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Images(images.Surfaces):
    """SULD.P and SUST.P of four channels of a 2D image with the handle in UR12, and SURED on signed numbers"""
    def program(self, code): return inst(0xab9, 12, 0, [(38, 16, 4 * run.IMAGE), (54, 5, 2), (73, 3, 4)]) + super().program(code)

    def test_uniform_handle(self):
        texel, where = [11, 22, 33, 44], (11, 12)
        words = [*where, 0, 0, *texel]
        self.run_all([('load', inst(0xf97, 0, 4, [(40, 6, 12), (61, 3, 3), (64, 32, 0x081e0f00)]), 'R32G32B32A32Uint', words, {where: texel}, texel, {where: texel}),
                      ('store', inst(0xf9b, 0, 4, [(32, 8, 8), (40, 6, 12), (61, 3, 3), (64, 32, 0x08100f00)]), 'R32G32B32A32Uint', words, {}, None, {where: texel}),
                      ('store in a volume', inst(0xf9b, 0, 4, [(32, 8, 8), (40, 6, 12), (61, 3, 5), (64, 32, 0x08100f00)]), 'R32G32B32A32Uint', [11, 12, 13, 0, *texel], {}, None, {(11, 12, 13): texel}),
                      ('store in a buffer', inst(0xf9b, 0, 4, [(32, 8, 8), (40, 6, 12), (61, 3, 1), (64, 32, 0x08100f00)]), 'R32G32B32A32Uint', [11, 0, 0, 0, *texel], {}, None, {(11,): texel})])

    def test_signed_reduction(self):
        a, b = 2, 0xfffffffd   # the image's number and the shader's, -3
        want = {0: a + b & MASK, 1: b, 2: a, 5: a & b, 6: a | b, 7: a ^ b}
        cases = []
        for bound, dim, op in itertools.product((False, True), (0, 3, 4, 5), want):
            where = (11, 0) if dim == 0 else (11, 12) if dim == 3 else (11, 12, 13)
            handle = [(40, 14, run.IMAGE), (54, 5, 2)] if bound else [(64, 8, 12)]
            code = inst(0x59f if bound else 0x3a0, 0, 4, [(32, 8, 8), *handle, (61, 3, dim), (73, 3, 1), (77, 3, 7), (84, 1, 1), (87, 4, op)])
            cases.append(((bound, dim, op), code, 'R32Sint', [11, 12, 13, 0, b, 0, 0, 0], {where: [a]}, None, {where: [want[op]]}))
        self.run_all(cases)


for name in [n for n in dir(images.Surfaces) if n.startswith('test_')]: setattr(Images, name, None)   # (the bound and register forms have their own file)


@unittest.skipUnless(rules.fixture.XLATE and rules.fixture.VAL and rules.fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class OwnBufferSizes(unittest.TestCase):
    def test_size_of_an_image_named_in_the_games_own_buffer(self):
        """TXQ of a 3D image the shader also writes, its handle in c[3] (Unreal Engine 5's lighting volume): a 3D image with a depth, not a 2D one"""
        bank, word = 3, 2
        in_register = [inst(0xa02, 12, 0, [*cbuf(word, bank), (72, 4, 15)]), inst(0x370, 4, 12, [(59, 1, 1), (72, 4, 7)])]
        in_uniform = [inst(0xab9, 12, 0, [(38, 16, 4 * word), (54, 5, bank), (73, 3, 4)]), inst(0xf6f, 4, RZ, [(40, 6, 12), (91, 1, 1), (72, 4, 7)])]
        bound = [inst(0xb6f, 4, RZ, [(40, 14, word), (54, 5, bank), (72, 4, 7)])]
        store = [images.mov32(8 + i, 1) for i in range(8)] + [inst(0xb9b, 0, 8, [(32, 8, 12), images.NO_FAULT, (40, 14, word), (54, 5, bank), (61, 3, 5), (72, 4, 15)])]
        for name, query in (('register', in_register), ('uniform register', in_uniform), ('bound', bound)):
            with self.subTest(name):
                code = b''.join(query + [images.shared_store(4 + i, run.SINK + i) for i in range(3)] + store) + EXIT
                (_, asm), = run.translate([code], arch='sm86')[0]   # (spirv-val refuses the depth of a 2D size)
                self.assertRegex(asm, r'OpTypeImage %\S+ 3D')
                self.assertNotRegex(asm, r'OpTypeImage %\S+ 2D')


@unittest.skipUnless(rules.fixture.XLATE and rules.fixture.DIS, 'requires dmsh_xlate and spirv-dis')
class Lanes(unittest.TestCase):
    def test_lane_numbers(self):
        """SHFL.IDX and .BFLY use the low five bits of the lane number (PTX, shfl.sync; the Orin's shfl_idx and shfl_bfly records): 32 threads, each naming a lane past 31"""
        lane_id = inst(0x919, 4, 0, [(72, 8, 0)])   # S2R R4, SR_LANEID
        where = lambda i: 37 * i + 64
        for mode, name in ((0, 'idx'), (3, 'bfly')):
            shfl = inst(0x589, 7, 6, [(32, 8, 5), (40, 13, 0x1f), (58, 2, mode), (81, 3, PT)])
            code = [lane_id, images.mov32(8, 64), images.mov32(9, 1000), alu(0x24, 5, 4, 37, 8, (81, 3, PT), form=4), alu(0x24, 6, 4, 3, 9, (81, 3, PT), form=4), alu(0x24, 10, 4, 4, RZ, (81, 3, PT), form=4)]
            code += [shfl, inst(0x388, 0, 10, [(32, 8, 7), (73, 3, 4)])]
            (module, _), = run.translate([b''.join(code) + EXIT], arch='sm86', local=[32, 1, 1])[0]
            env = run.Env(module, {})
            spirv.Env, spirv.Lane, saved = lambda *a: env, run.Lane, (spirv.Env, spirv.Lane)
            try: spirv.run(module)
            finally: spirv.Env, spirv.Lane = saved
            got = {k[1][0]: v for k, v in env.shared.items()}
            self.assertEqual([got[i] for i in range(32)], [1000 + 3 * ((where(i) if mode == 0 else i ^ where(i)) & 31) for i in range(32)], name)


if __name__ == '__main__': unittest.main()
