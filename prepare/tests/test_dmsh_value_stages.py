"""User attributes and the values live at the actual emit, cut and barrier instructions."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Program, Translated, Fragment, amp, bits, fixture, fp, output, pixel, program, run, shader
from test_dmsh_ampere_image_rules import mov32
from test_dmsh_maxwell_rules import RZ, word
from test_dmsh_tcs_barrier import shader as tcs


def attribute(sm86, store, reg, address, n=1, vertex=RZ, patch=False):
    # Mesa NAK OpASt, also used by test_dmsh_tcs_barrier. Offsets are in bytes.
    if sm86:
        common = [(40, 10, address), (74, 2, n - 1), (76, 1, patch)]
        if store:
            return amp.inst(0x322, 0, RZ, [(32, 8, reg), (64, 8, RZ), *common])
        return amp.inst(0x321, reg, RZ, [(32, 8, vertex), *common])
    return word(0xeff0 if store else 0xefd8, reg, RZ, (20, 11, address), (31, 1, patch),
                (32, 1, store), (39, 8, vertex), (47, 2, n - 1))


def stage(sm86, number, code):
    header = bytearray(128 if sm86 else 80)
    struct.pack_into('<5I', header, 0, 1 | (4 if sm86 else 3) << 5 | number << 10,
                     0, 4 << 24, 6 << 24 if number == 4 else 0, 4 if number == 4 else 0)
    return bytes(header) + program(sm86, code)


def geometry(sm86, form):
    # Emit input vertices 2 and 0, cut, then emit 1 and cut again.
    code = [mov32(0, 0)] if sm86 else []
    for index, action, opcode in [(2, 1, 0xfbe0), (0, 1, 0xf6e0), (None, 2, 0xebe0), (1, 3, 0xebe0)]:
        if index is not None:
            if sm86:
                code += [mov32(4, index), amp.inst(0x923, 5, 4)]
            else:
                code += [word(0x0100, 4, 0, (12, 4, 15), (20, 32, index)), word(0xefd0, 5, 4)]
            code += [attribute(sm86, False, 8, 0x90, 4, vertex=5), attribute(sm86, True, 8, 0x80, 4)]
        if sm86:
            code.append(amp.inst(form << 9 | 0x124, RZ, RZ, [(78, 2, action)]))
        else:
            code.append(word(opcode, RZ, RZ, (20, 8, RZ if opcode == 0xfbe0 else 0), (39, 2, action)))
    return stage(sm86, 4, code)


def evaluation(sm86):
    # Fetch the second control point separately from the per-patch inputs.
    code = [mov32(4, 1) if sm86 else word(0x0100, 4, 0, (12, 4, 15), (20, 32, 1))]
    for src, dst, n, vertex, patch in [(0x90, 0x80, 4, 4, False), (0x2f0, 0x90, 2, RZ, False),
                                       (0x00, 0xa0, 4, RZ, True), (0x10, 0xb0, 2, RZ, True)]:
        code += [attribute(sm86, False, 8, src, n, vertex, patch), attribute(sm86, True, 8, dst, n)]
    return stage(sm86, 3, code)


def vector(i):
    return tuple(bits(10 * i + j + 0.25) for j in range(4))


class Stage(run.Lane):
    def __init__(self, mod, invocation=0, inputs=None, builtins=None):
        super().__init__(run.Env(mod, {}), invocation)
        self.inputs = inputs or {}
        self.builtins = {'InvocationId': invocation, **(builtins or {})}
        self.events, self.positions = [], []

    def load(self, p, tid):
        if p.mem == 'out':
            for key, path, value in reversed(self.env.out):
                if key == p.key and path == p.path:
                    return value
            raise AssertionError(('read before output write', p.key, p.path))
        if p.mem == 'in':
            if p.key in self.mod.location:
                value = self.inputs[self.mod.location[p.key]]
            else:
                value = self.builtins[self.mod.builtin[p.key]]
            for i in p.path:
                value = value[i]
            return value
        return super().load(p, tid)

    def exec(self, op, a):
        if op == 'OpVectorTimesScalar':
            return tuple(bits(fp(x) * fp(self.v(a[2]))) for x in self.v(a[1]))
        if op == 'OpEmitVertex':
            position = self.mod.outputs()[1]
            if self.mod.builtin.get(position) == 'Position':
                # A geometry shader can emit only user attributes. A missing
                # position stays missing in the separate depth comparison.
                if any(key == position and not path for key, path, _ in self.env.out):
                    self.positions.append(self.load(self.gv(position), None))
            saved = output(self.env)
            self.events.append(tuple(saved[i] for i in range(4)))
            self.env.out.clear()  # No value carries over into the next vertex.
        elif op == 'OpEndPrimitive':
            self.events.append('cut')
        else:
            return super().exec(op, a)


def emitters():
    for sm86 in (False, True):
        # All stream operands are zero. Only the form field differs.
        for form in (range(8) if sm86 else (1,)):
            yield Program(sm86, geometry(sm86, form), form, stage='gs')


def points():
    for sm in (50, 86):
        yield Program(sm == 86, tcs(sm, 'twice'), stage='tcs')


def patches():
    for sm86 in (False, True):
        yield Program(sm86, evaluation(sm86), stage='tes')


def vertices():
    for sm86 in (False, True):
        code = []
        for n in range(1, 5):
            code += [attribute(sm86, False, 8, 0x90 + (4 - n) * 4, n),
                     attribute(sm86, True, 8, 0x80 + (n - 1) * 16, n)]
        yield Program(sm86, stage(sm86, 1, code), stage='vs')


def physical():
    # Move a component to a different indexed location. The two addresses
    # have unrelated low and high parts. Each memory operation is one word.
    for sm86 in (False, True):
        if sm86:
            code = amp.load(2) + [amp.inst(0x920, 6, 4, [(40, 10, 0x80)]),
                                 amp.inst(0x920, 7, 5, [(40, 10, 0x80)]),
                                 amp.inst(0x321, 8, 6, [(32, 8, RZ), (77, 1, 1)]),
                                 amp.inst(0x322, 0, 7, [(32, 8, 8), (64, 8, RZ), (77, 1, 1)])]
        else:
            code = run.load_c3(2) + [word(0xefa0, 6, 4, (20, 11, 0x80), (44, 3, 7)),
                                     word(0xefa0, 7, 5, (20, 11, 0x80), (32, 1, 1), (44, 3, 7)),
                                     word(0xefd8, 8, 6, (39, 8, RZ)),
                                     word(0xeff0, 8, 7, (32, 1, 1), (39, 8, RZ))]
        yield Program(sm86, stage(sm86, 1, code), stage='vs')


def check_addresses(test, mod, stage):
    attrs = {i: vector(i) for i in range(16)}
    for src in range(16):
        for part in range(4):
            dst, component = 15 - src, (part + 1) % 4
            cb = run.c3([src * 16 + part * 4, dst * 16 + component * 4])
            with test.subTest(stage=stage, src=src, part=part, dst=dst, component=component):
                lane = Fragment(mod, attrs, cb)
                test.assertEqual(list(lane.run()), [])
                test.assertEqual(output(lane.env, 0, (dst,))[component], attrs[src][part])


def indexed():
    for sm86, make in [(False, fixture.maxwell_fragment), (True, fixture.ampere_fragment)]:
        for mode in (0xaa, 0xff):
            yield Program(sm86, make({0: 0xaa, 1: mode, 2: mode}), mode, stage='ps', fout={'0': 'uint'})


def triangles():
    # Mesa NAK OpLdTram, referenced by ALdTram. One pair and one scalar.
    for i in range(4):
        fields = [(64, 8, 0x24 + i)]
        code = [amp.inst(0x3ad, 0, 0, fields), amp.inst(0x3ad, 2, 0, fields + [(72, 1, 1)])]
        yield Program(True, pixel(True, code, 7), i, stage='ps', fout={'0': 'uint'})


class Stages(Translated):
    @shader(emitters)
    def test_geometry(self, mod, sm86, form):
        rows = tuple(vector(i) for i in range(3))
        with self.subTest(sm86=sm86, form=form):
            lane = Stage(mod, inputs={1: rows})
            self.assertEqual(list(lane.run()), [])
            self.assertEqual(lane.events, [rows[2], rows[0], 'cut', rows[1], 'cut'])

    @shader(points)
    def test_control_points(self, mod, sm86):
        lanes = [Stage(mod, i) for i in range(4)]
        runs = [lane.run() for lane in lanes]
        for phase in range(3):
            for i, (lane, gen) in enumerate(zip(lanes, runs)):
                with self.subTest(sm86=sm86, phase=phase, invocation=i):
                    event = next(gen, None)
                    self.assertEqual(event[0] if event else None, 'barrier' if phase < 2 else None)
                    self.assertEqual(output(lane.env, phase, (i,))[0], i)
                    self.assertFalse(output(lane.env, phase, ((i + 1) % 4,)))

    @shader(patches)
    def test_evaluation(self, mod, sm86):
        rows = tuple(vector(i) for i in range(3))
        coords = tuple(map(bits, (0.125, 0.25, 0.625)))
        outer, inner = tuple(map(bits, (1, 2, 4, 8))), tuple(map(bits, (3, 6)))
        with self.subTest(sm86=sm86):
            lane = Stage(mod, inputs={1: rows}, builtins={'TessCoord': coords, 'TessLevelOuter': outer,
                                                         'TessLevelInner': inner})
            self.assertEqual(list(lane.run()), [])
            for location, want in enumerate((rows[1], coords[:2], outer, inner)):
                saved = output(lane.env, location)
                self.assertEqual(tuple(saved[i] for i in range(len(want))), want)

    @shader(vertices)
    def test_vertex_widths(self, mod, sm86):
        lane = Stage(mod, inputs={1: vector(8)})
        self.assertEqual(list(lane.run()), [])
        for n in range(1, 5):
            with self.subTest(sm86=sm86, width=n):
                got = output(lane.env, n - 1)
                self.assertEqual(tuple(got[i] for i in range(n)), vector(8)[4 - n:])

    @shader(physical)
    def test_physical(self, mod, sm86):
        check_addresses(self, mod, 'SM86' if sm86 else 'SM50')

    @shader(indexed)
    def test_indexed_interpolation(self, mod, sm86, mode):
        attrs = {i: vector(i) for i in range(16)}
        for loc in (0, 1, 2, 15):
            for component in range(4):
                address = 0x80 + 16 * loc + 4 * component
                with self.subTest(sm86=sm86, mode=mode, address=hex(address)):
                    got = Fragment(mod, attrs, run.c3([address])).result()
                    self.assertEqual(got, (attrs[0][0], attrs[1][0], attrs[2][0], attrs[loc][component]))

    @shader(triangles)
    def test_triangle_vertices(self, mod, sm86, i):
        # Feed distinct per-vertex values at the SPIR-V interface.
        inputs = {67 + j: vector(j) for j in range(3)}
        with self.subTest(component=i):
            self.assertEqual(Fragment(mod, inputs).result(3), tuple(vector(j)[i] for j in range(3)))


if __name__ == '__main__':
    unittest.main()
