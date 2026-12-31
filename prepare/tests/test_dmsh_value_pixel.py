"""Image results from a numbered texture, variable mip levels and output masks."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Program, Translated, Fragment, amp, bits, fixture, fp, pixel, program, run, shader
from test_dmsh_ampere_image_rules import NO_FAULT, TEXTURE, mov32
from spv_caps import wide_image_atomics
from test_dmsh_maxwell_rules import signed, word


class Image(Fragment):
    """Numbered texels, seven mip levels, eleven array elements and a 257-element buffer."""
    kind = None
    samples = 4

    def shape(self, operand):
        # Follow the descriptor that was actually queried. Three returned
        # components alone cannot distinguish a volume from an array.
        image = self.v(operand)
        if image[0] == 'simg':
            image = image[1]
        t = self.mod.gvars[image[1]][0]
        tag, fields = self.mod.types[t]
        while tag != 'OpTypeImage':
            index = {'OpTypePointer': 1, 'OpTypeSampledImage': 0, 'OpTypeArray': 0}[tag]
            tag, fields = self.mod.types[fields[index]]
        kind = fields[1].lower() + ('ms' if fields[4] == '1' else '') + ('array' if fields[3] == '1' else '')
        if self.kind and self.kind != kind:
            raise AssertionError((self.kind, kind))
        return kind

    def exec(self, op, a):
        if op == 'OpImage':
            return self.v(a[1])
        if op == 'OpImageQueryLevels':
            self.shape(a[1])
            return 7
        if op == 'OpImageQuerySamples':
            if 'ms' not in self.shape(a[1]):
                raise AssertionError(a)
            return self.samples
        if op in ('OpImageQuerySize', 'OpImageQuerySizeLod'):
            kind = self.shape(a[1])
            level = self.v(a[2]) if op.endswith('Lod') else 0
            w, h, d = (max(1, v >> level) for v in (64, 32, 16))
            dims = {'1d': (w,), '2d': (w, h), '3d': (w, h, d), 'cube': (w, w),
                    'buffer': (257,), '2dms': (w, h)}[kind.removesuffix('array')]
            if kind.endswith('array'):
                dims += (11,)
            tag, fields = self.mod.types[a[0]]
            if len(dims) != (int(fields[1]) if tag == 'OpTypeVector' else 1):
                raise AssertionError((kind, a))
            return dims[0] if len(dims) == 1 else dims
        if op == 'OpImageGather':
            _, uv, channel, operands = run.texture_call(self, op, a)
            u, v = map(fp, uv)
            x, y = int(u * 64 - 0.5), int(v * 32 - 0.5)
            if 'Offsets' in operands:
                offsets = list(map(signed, operands['Offsets']))
                taps = list(zip(offsets[::2], offsets[1::2]))
            else:
                dx, dy = map(signed, operands.get('Offset', (0, 0)))
                # AMD FidelityFX FSR 1, ffx_fsr1.h, "Gather 4 ordering".
                taps = [(dx, dy + 1), (dx + 1, dy + 1), (dx + 1, dy), (dx, dy)]
            return tuple(bits(10000 * channel + 100 * (y + j) + x + i) for i, j in taps)
        return super().exec(op, a)


class WideImage(run.ImageLane):
    """The existing 32-bit image runner masks every atomic result to one word."""
    def exec(self, op, a):
        if op in ('OpBitcast', 'OpAtomicUMin', 'OpAtomicUMax') and self.mod.types[a[0]] == ('OpTypeInt', ['64', '0']):
            if op == 'OpBitcast':
                low, high = self.v(a[1])
                return low | high << 32
            address = self.v(a[1])
            old = self.load(address, a[0])
            self.store(address, run.ATOMICS[op[8:]](old, self.v(a[4])))
            return old
        return super().exec(op, a)


def check_wide(test, mod, maximum, candidate, coords):
    # Cross a word boundary, then the sign bit, then break a tie on the
    # low word. Independent min/max of each half gives neither input.
    for before in (0, 0xffffffff, 0x7fffffffffffffff, 0x80000000fffffffe, 0xffffffffffffffff, candidate):
        with test.subTest(before=hex(before), value=hex(candidate), coords=coords, maximum=maximum):
            cb = run.c3([*coords, *([0] * (4 - len(coords))), candidate & 0xffffffff, candidate >> 32])
            env = run.Env(mod, cb)
            other = (coords[0] + 1, *coords[1:])
            env.texels = {coords: [before], other: [123]}
            test.assertEqual(list(WideImage(env, 0).run()), [])
            choose_new = candidate > before if maximum else candidate < before
            test.assertEqual(env.texels, {coords: [candidate if choose_new else before], other: [123]})


def reductions():
    # SUATOM with discarded result and SM86 SURED. See the 64-bit image
    # contract in InstEmitSurface.EmitSuatom and spv_caps.wide_image_atomics.
    for sm86 in (False, True):
        for dim in (3, 4, 5):
            for op in (1, 2):
                if sm86:
                    fields = [(32, 8, 8), (40, 14, run.IMAGE), (54, 5, 2), (61, 3, dim), (73, 3, 2), (87, 4, op)]
                    instructions = [amp.inst(0x593, 255, 4, fields + [NO_FAULT]),
                                    amp.inst(0x59f, 0, 4, fields + [(77, 3, 7), (84, 1, 1)])]
                else:
                    instructions = [word(0xea00, 255, 4, (20, 8, 8), (29, 4, op), (33, 3, dim),
                                         (36, 13, run.IMAGE), (51, 3, 2))]
                for ins in instructions:
                    code = (amp.load(6) if sm86 else run.load_c3(6)) + [ins]
                    yield Program(sm86, program(sm86, code), dim, op, ins)


BACKGROUND = 0xaaaa5555


def fill(sm86):
    return [mov32(i, BACKGROUND) if sm86 else word(0x0100, i, 0, (12, 4, 15), (20, 32, BACKGROUND)) for i in range(4)]


def query(sm86, mask, handle='bound', samples=False):
    code = fill(sm86)
    if sm86:
        op, fields = {'bound': (0xb6f, TEXTURE), 'reg': (0x370, [(59, 1, 1)]),
                      'uniform': (0xf6f, [(40, 6, 4), (91, 1, 1)])}[handle]
        if handle == 'uniform':
            code.append(amp.inst(0xab9, 4, 0, [*amp.cbuf(8, 2), (73, 3, 4)]))
        if handle == 'reg':
            code.append(amp.inst(0xa02, 4, 0, [*amp.cbuf(8, 2), (72, 4, 15)]))
        code += amp.load(1, 5 if handle == 'reg' else 4)
        code.append(amp.inst(op, 0, 4, [*fields, (32, 8, 8), (64, 8, 2), (72, 4, mask), NO_FAULT, (62, 2, samples)]))
    else:
        if handle == 'bound':
            code += run.load_c3(1)
            code.append(word(0xdf48, 0, 4, (22, 6, 1 + samples), (31, 4, mask), (36, 13, 8)))
        else:
            code += [fixture.maxwell_mov_c(4, 2, 8), fixture.maxwell_mov_c(5, 3, 0),
                     word(0xdf50, 0, 4, (22, 6, 1), (31, 4, mask))]
    return pixel(sm86, code)


def gather(sm86, mask, channel, offset, literal=False):
    code = fill(sm86)
    code += amp.load(6) if sm86 else run.load_c3(6)
    if literal:
        for i, value in enumerate((0x04030201, 0x3c3d3e3f)):
            code.append(mov32(8 + i, value) if sm86 else word(0x0100, 8 + i, 0, (20, 32, value)))
    if sm86:
        code.append(amp.inst(0xb63, 0, 4, [(32, 8, 8), (64, 8, 2), *TEXTURE, NO_FAULT, (61, 3, 1),
                                            (72, 4, mask), (76, 2, offset), (87, 2, channel)]))
    else:
        code.append(word(0xc838, 0, 4, (20, 8, 8), (28, 3, 2), (31, 4, mask),
                         (36, 13, 8), (54, 2, offset), (56, 2, channel)))
    return pixel(sm86, code)


def masked(mask, values):
    chosen = tuple(v for i, v in enumerate(values) if mask & (1 << i))
    return chosen + (BACKGROUND,) * (4 - len(chosen))


def queries():
    for sm86 in (False, True):
        for kind, masks in [('2d', (1, 2, 7, 8, 9, 11)), ('2darray', (4, 5, 10, 15)), ('3d', (4, 5, 10, 15)),
                            ('1d', (9,)), ('1darray', (9,)), ('cube', (11, 15)), ('cubearray', (11,)),
                            ('buffer', (1, 6, 15))]:
            cases = [(m, 'bound') for m in masks]
            if kind == '2d':
                cases.append((11, 'reg'))
                if sm86:
                    cases.append((11, 'uniform'))
            for mask, handle in cases:
                yield Program(sm86, query(sm86, mask, handle), kind, mask, handle,
                              stage='ps', tex={'0': kind}, fout={'0': 'uint'})


def uniform_sizes():
    # TXQ uses the texture word alone. TEX combines it with a separate sampler.
    def read(dest, bank, offset):
        return amp.inst(0xa02, dest, 0, [*amp.cbuf(offset, bank), (72, 4, 15)])

    for dim, extent in ((2, (64, 32, 16)), (5, (64, 32, 11)), (3, (64, 64, 1))):
        for bank, offset in ((4, 2), (3, 2), (4, 3)):
            query = amp.inst(0xb6f, 0, 255, [(40, 14, offset), (54, 5, bank), (64, 8, 2), (72, 4, 7), NO_FAULT])
            code = [query, read(12, 4, 2), read(13, 2, 0x568 // 4),
                    amp.alu(0x12, 12, 12, 13, 255, (72, 8, 0xfc), NO_FAULT, (87, 3, 7), (90, 1, 1))]
            code += [mov32(i, bits(0.5)) for i in range(4, 7)]
            code += [amp.inst(0x361, 3, 4, [(32, 8, 12), (59, 1, 1), (64, 8, 255), NO_FAULT,
                                           (61, 3, dim), (72, 4, 1), (87, 3, 1)])]
            want = extent if (bank, offset) == (4, 2) else (64, 32, 1)
            yield Program(True, pixel(True, code), dim, bank, offset, want, stage='ps', fout={'0': 'uint'})


def multisample():
    for sm86 in (False, True):
        for kind in ('2dms', '2dmsarray'):
            yield Program(sm86, query(sm86, 4, samples=True), kind, stage='ps', tex={'0': kind}, fout={'0': 'uint'})


def gathers():
    cases = [(15, 0, 0, False), (10, 1, 0, False), (7, 2, 1, False), (15, 3, 2, True),
             (15, 2, 2, False), (5, 0, 2, False)]
    for sm86 in (False, True):
        for case in cases:
            yield Program(sm86, gather(sm86, *case), *case, stage='ps', tex={'0': '2d'}, fout={'0': 'uint'})


class Pixel(Translated):
    rewrite = staticmethod(wide_image_atomics)

    @shader(reductions)
    def test_wide_image(self, mod, sm86, dim, op, ins):
        coords = (10, 1) if dim == 3 else (10, 1, 7)
        for value in (0x100000000, 0x8000000000000001, 0x123456789abcdef0):
            with self.subTest(sm86=sm86, dim=dim, op=op, instruction=ins):
                check_wide(self, mod, op == 2, value, coords)

    @shader(queries)
    def test_sizes(self, mod, sm86, kind, mask, handle):
        inputs = [(0, 257, 1, 1)] if kind == 'buffer' else [(0, 64, 32, 16), (2, 16, 8, 4), (6, 1, 1, 1)]
        for level, w, h, depth in inputs:
            with self.subTest(sm86=sm86, kind=kind, mask=mask, handle=handle, level=level):
                invocation = Image(mod, {}, run.c3([level]))
                invocation.kind = kind.replace('1d', '2d')   # a 1D texture is bound as a 2D one of height 1
                z = 11 if kind.endswith('array') else depth if kind == '3d' else 1
                levels = 1 if kind == 'buffer' else 7
                dims = (w, w if kind.startswith('cube') else h, z, levels)
                self.assertEqual(invocation.result(), masked(mask, dims))

    @shader(uniform_sizes)
    def test_uniform_sizes(self, mod, sm86, dim, bank, offset, want):
        class Sample(Image):
            def exec(self, op, a):
                if op == 'OpImageSampleExplicitLod':
                    return run.TEXEL
                return super().exec(op, a)

        with self.subTest(dim=dim, bank=bank, offset=offset):
            self.assertEqual(Sample(mod, {}).result(), (*want, run.TEXEL[0]))

    @shader(multisample)
    def test_samples(self, mod, sm86, kind):
        for count in (2, 4, 8):
            with self.subTest(sm86=sm86, kind=kind, samples=count):
                invocation = Image(mod, {}, run.c3([0]))
                invocation.kind, invocation.samples = kind, count
                self.assertEqual(invocation.result(), (count, BACKGROUND, BACKGROUND, BACKGROUND))

    @shader(gathers)
    def test_gather(self, mod, sm86, mask, channel, offset, literal):
        # Centre of the four texels at (23,15), (24,15), (23,16), (24,16).
        # +5,-4 moves the whole footprint. The four separate offsets pick
        # (24,17), (26,19), (22,13) and (20,11) in that order.
        taps = [(1623, 1624, 1524, 1523), (1228, 1229, 1129, 1128), (1724, 1926, 1322, 1120)]
        with self.subTest(sm86=sm86, channel=channel, mask=mask, offset=offset, literal=literal):
            row = [bits(0.375), bits(0.5), 0, 0, 0x04030201 if offset == 2 else 0x3c05, 0x3c3d3e3f]
            want = [bits(10000 * channel + t) for t in taps[offset]]
            self.assertEqual(Image(mod, {}, run.c3(row)).result(), masked(mask, want))


if __name__ == '__main__':
    unittest.main()
