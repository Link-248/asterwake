"""Trace the exact path through two breaks, calls within calls and jump tables."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Program, Translated, MASK, amp, fixture, program, run, shared_store, shader
from test_dmsh_ampere_image_rules import mov32
from test_dmsh_maxwell_rules import PT, RZ, unpack_predicates, word


def maxwell():
    # The prefix occupies whole scheduler groups so relative targets are unchanged.
    prefix = [fixture.maxwell_mov_c(1, 3, 0), fixture.maxwell_mov_c(6, 3, 1),
              word(0x0100, 0, 0, (12, 4, 15))] + unpack_predicates(6) + [0x50b0000000070f00]
    assert len(prefix) % 3 == 0
    return fixture.maxwell_pack(prefix + run.assemble([
        ('PBK', 'out'), run.L('top'), run.M(1),
        ('PBK', 'inner'), ('CAL', 'first'), ('BRK', None, 1), run.M(2), ('BRK', None),
        run.L('inner'), run.M(3), ('BRK', None, 2),
        ('DEC', 0), ('BRA', 'top', 0), ('BRK', None),
        run.L('out'), run.M(4), ('CAL', 'leaf'), ('BRA', 'END'),
        run.L('first'), run.M(5), ('CAL', 'leaf'), run.M(6), ('RET', None),
        run.L('leaf'), run.M(1), ('RET', None)]))


def ampere():
    # The same path, with branch destinations for the two loop exits.
    # SM86 BRA selects each exit. BREAK only marks convergence.
    code = amp.load(1, 1) + [amp.inst(0xa02, 6, 0, [*amp.cbuf(1), (72, 4, 15)])]
    code += amp.to_predicates(6) + [mov32(0, 0)]
    labels, fixups = {}, {}

    def mark(digit):
        code.extend([mov32(8, digit), amp.alu(0x24, 0, 0, 7, 8, (81, 3, PT), (87, 3, PT), (90, 1, 1), form=4)])

    def jump(target, pred=PT, call=False):
        fixups[len(code)] = target, pred, call
        code.append(None)

    labels['top'] = len(code)
    mark(1)
    jump('first', call=True)
    jump('inner', 1)
    mark(2)
    labels['inner'] = len(code)
    mark(3)
    jump('out', 2)
    code += [amp.alu(0x10, 1, 1, MASK, RZ, *amp.NO_PREDICATES, *amp.NO_CARRY, form=4),
             amp.alu(0x0c, 0, 1, RZ, 0, (68, 3, PT), (76, 3, 5), (81, 3, 0), (84, 3, PT), (87, 3, PT))]
    jump('top', 0)
    labels['out'] = len(code)
    mark(4)
    jump('leaf', call=True)
    code += [shared_store(0, run.SINK), amp.EXIT]
    labels['first'] = len(code)
    mark(5)
    jump('leaf', call=True)
    mark(6)
    code.append(amp.inst(0x950, 0, 20, [(87, 3, PT)]))
    labels['leaf'] = len(code)
    mark(1)
    code.append(amp.inst(0x950, 0, 22, [(87, 3, PT)]))
    for at, (label, pred, call) in fixups.items():
        code[at] = amp.inst(0x944 if call else 0x947, 0, 0 if call else RZ,
                            [(34, 48, 4 * (labels[label] - at - 1)), (87, 3, pred)])
    return b''.join(code)


def switch(uniform):
    # The index is a byte offset. The two tables have different orders and
    # share the same index. The second entry in each repeats a target.
    code = ([amp.inst(0xab9, 2, 0, [*amp.cbuf(0), (73, 3, 4)])] if uniform else amp.load(1, 2))
    code += [mov32(0, 0)]
    for table in range(2):
        code += [amp.inst(0xabb if uniform else 0xb82, 1, 2, [*amp.cbuf(4 * table, 1), (73, 3, 4), (91, 1, uniform)]),
                 amp.inst(0x958 if uniform else 0x949, 0, 1, [(87, 3, PT)])]
        for digit in range(1, 4):
            code += [amp.alu(0x10, 0, 0, digit * (10 if not table else 1), RZ,
                             *amp.NO_PREDICATES, *amp.NO_CARRY, form=4),
                     amp.inst(0x947, 0, RZ, [(34, 48, (3 - digit) * 8), (87, 3, PT)])]
    return b''.join(code + [shared_store(0, run.SINK), amp.EXIT])


def early_exit(sm86, invert_guard, invert_condition):
    # First store a sentinel. The fallthrough writes a different value.
    # The guard selects bit 0. The second condition selects bit 1.
    if sm86:
        stop = int.from_bytes(amp.inst(0x94d, 0, 0, [(87, 3, 1), (90, 1, invert_condition)]), 'little')
        stop = ((stop & ~(7 << 12)) | (invert_guard << 15)).to_bytes(16, 'little')
        code = amp.load() + [amp.inst(0x804, 0, 4, [(32, 32, 3)]), shared_store(6, run.SINK), stop,
                             shared_store(7, run.SINK)]
    else:
        stop = (run.EXIT & ~(7 << 16 | 31)) | (invert_guard << 19) | (2 if invert_condition else 5)
        code = run.load_c3() + [word(0x38f0, 0, 4, (20, 19, 1)),
                                word(0x5c10, RZ, 5, (20, 8, RZ), (47, 1, 1)),
                                run.sts(6, run.SINK), stop, run.sts(7, run.SINK)]
    return program(sm86, code)


def exits():
    for sm86 in (False, True):
        for g in (0, 1):
            for p in (0, 1):
                yield Program(sm86, early_exit(sm86, g, p), g, p)


def calls():
    yield Program(False, maxwell())
    yield Program(True, ampere())


TABLE = (64, 64, 0, 32, 0, 0, 32, 64)


def tables():
    for uniform in (False, True):
        yield Program(True, switch(uniform), uniform, c1=struct.pack('<8I', *TABLE).hex())


def traces():
    # Each mark appends a base-seven digit. The leaf runs inside
    # the first call and once more after the loop.
    for count in (1, 2, 3):
        for predicates in (0, 2, 4, 6):
            body = '15163' if predicates & 2 else '151623'
            yield count, predicates, body * (1 if predicates & 4 else count) + '41'


class Flow(Translated):
    @shader(exits)
    def test_exit(self, mod, sm86, guard, condition):
        for flags in range(4):
            with self.subTest(sm86=sm86, guard=guard, condition=condition, flags=flags):
                row = [flags, flags >> 1, 0xa5a57fff, 0x5a5a8000]
                stop = (flags & 1) != guard and (flags >> 1) != condition
                shared, _, _ = run.execute(mod, run.c3(row))
                self.assertEqual(shared[run.SINK], row[2] if stop else row[3])

    @shader(calls)
    def test_nested(self, mod, sm86):
        for count, predicates, path in traces():
            with self.subTest(sm86=sm86, count=count, predicates=predicates, path=path):
                shared, _, _ = run.execute(mod, run.c3([count, predicates]))
                self.assertEqual(shared[run.SINK], int(path, 7) & MASK)

    @shader(tables)
    def test_tables(self, mod, sm86, uniform):
        # Targets are two instructions (32 bytes) apart.
        for index, value in enumerate((31, 31, 12, 23)):
            with self.subTest(uniform=uniform, index=index):
                cb = run.c3([index * 4]) | {('c1', i): v for i, v in enumerate(TABLE)}
                shared, _, _ = run.execute(mod, cb)
                self.assertEqual(shared[run.SINK], value)


if __name__ == '__main__':
    unittest.main()
