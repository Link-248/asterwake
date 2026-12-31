"""Byte addresses with independently seeded loads and whole-buffer store checks."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Program, Translated, MASK, amp, fixture, program, run, shared_store, shader
from test_dmsh_maxwell_rules import PT, RZ, word

# Byte widths and signed extension. Distinct bytes at each address, including
# positive and negative values within the same word and both signed endpoints.
WIDTHS = (1, 1, 2, 2, 4, 8, 16)
READS = [(s, i) for s, n in enumerate(WIDTHS) for i in range(0, 8 if n < 4 else n, n)]
WRITES = [(0, 3), (1, 5), (2, 10), (3, 12), (4, 20), (5, 24), (6, 32)]
INITIAL = bytes.fromhex('00 7f 80 ff 34 12 00 80 01 23 45 67 89 ab cd ef') + bytes(range(16, 64))
SOURCE = bytes.fromhex('91 f3 76 c4 2a d0 88 11 54 32 10 fe dc ba 98 76')
SINK = len(INITIAL) // 4  # Results start above all 64 shared test bytes.


def words(data):
    return struct.unpack(f'<{len(data) // 4}I', data)


def read(data, size, address):
    n = WIDTHS[size]
    field = data[address:address + n]
    if n < 4:
        return (int.from_bytes(field, 'little', signed=size in (1, 3)) & MASK,)
    return words(field)


def observe(sm86, code, reads, access):
    store = shared_store if sm86 else run.sts
    out = SINK
    for size, offset in reads:
        code += access(size, offset)
        for reg in range(max(1, WIDTHS[size] // 4)):
            code.append(store(reg, out))
            out += 1
    return out


def constants(sm86, kind):
    uniform = kind.startswith('ULDC')
    indexed = kind not in ('LDC', 'ULDC')
    code = []
    if indexed:
        if sm86:
            code = [amp.inst(0xab9 if uniform else 0xa02, 12, 0, [*amp.cbuf(8), (73, 3, 4) if uniform else (72, 4, 15)])]
        else:
            code = [fixture.maxwell_mov_c(12, 3, 8)]

    if '.IS' in kind:
        # Name both reachable banks in the same program. Use different data
        # at the same offset to distinguish selection from addressing.
        code.append(amp.inst(0xa02, 13, 0, [*amp.cbuf(0, 4), (72, 4, 15)]))

    def access(size, where):
        a = 12 if indexed else RZ
        offset = where - 16 if indexed else where
        if not sm86:
            return [word(0xef90, 0, a, (20, 16, offset & 65535), (36, 5, 3), (48, 3, size))]
        if uniform:
            fields = [(38, 16, offset), (54, 5, 3), (73, 3, size), (91, 1, indexed)]
            return [amp.inst(0xabb if indexed else 0xab9, 8, a if indexed else 0, fields),
                    *(amp.from_uniform(i, 8 + i) for i in range(2 if size == 5 else 1))]
        mode = {'LDC.IS': 2, 'LDC.ISL': 3}.get(kind, 0)
        return [amp.inst(0xb82, 0, a, [(38, 16, offset), (54, 5, 3), (73, 3, size), (78, 2, mode)])]

    observe(sm86, code, READS[:-1], access)  # LDC ends at 64 bits.
    return program(sm86, code)


def memory(sm86, space, variant):
    """R8:R9 names a storage buffer. Local and shared use a byte index of 16.
    Offset -16 cancels that index or the extra uniform addend on a global
    address. Descriptor and register global addresses start at byte zero.
    """
    global_ = space == 'global'
    uniform = variant in ('uniform', 'descriptor')
    descriptor = variant == 'descriptor'
    store_result = shared_store if sm86 else run.sts
    code = amp.load() if sm86 else run.load_c3()
    if global_:
        code += ([amp.inst(0xa02, 8 + i, 0, [*amp.cbuf(0x44 + i, 0), (72, 4, 15)]) for i in range(2)]
                 if sm86 else [fixture.maxwell_mov_c(8 + i, 0, 0x44 + i) for i in range(2)])
        # nvdisasm desc[URb][Ra.64] (InstEmitAmpereMem.AGlobalAddress).
        # The same nonzero UR contributes only in the address form.
        if uniform:
            code.append(amp.inst(0x882, 12, 0, [(32, 32, 16), (91, 1, 1)]))
    elif sm86:
        code += [amp.inst(0x802, 8, 0, [(32, 32, 8 if uniform else 16), (72, 4, 15)])]
        if uniform:
            code += [amp.inst(0x882, 12, 0, [(32, 32, 8), (91, 1, 1)])]
    else:
        code += [word(0x0100, 8, 0, (20, 32, 16), (12, 4, 15))]

    def access(size, where, store=False, reg=0):
        off = where if global_ and (descriptor or not uniform) else where - 16
        if not sm86:
            if variant == 'generic':
                return word(0xa000 if store else 0x8000, reg, 8, (20, 32, off & MASK),
                            (52, 1, 1), (53, 3, size), (58, 3, PT))
            op = {'local': (0xef40, 0xef50), 'shared': (0xef48, 0xef58), 'global': (0xeed0, 0xeed8)}[space][store]
            return word(op, reg, 8, (20, 24, off & 0xffffff), (45, 1, global_), (48, 3, size))
        fields = [(40, 24, off), (73, 3, size)]
        if global_:
            op = ((0x981, 0x986) if uniform else (0x381, 0x386))[store]
            fields += [(76, 1, descriptor), (90, 1, 1)] if uniform else [(72, 1, 1)]
            if not store:
                fields.append((81, 3, PT))
        else:
            ld, st, st_uniform = (0x983, 0x387, 0x987) if space == 'local' else (0x984, 0x388, 0x988)
            op = (st_uniform if uniform else st) if store else ld
        if store:
            fields.append((32, 8, reg))
        if uniform:
            fields += [(64 if store else 32, 6, 12), (91, 1, 1)]
        return amp.inst(op, 0 if store else reg, 8, fields)

    def direct(index, store=False):
        # Use absolute addresses for both the seed and the readback. An
        # ignored index in a load and a store must not cancel out.
        reg = 16 + index if store else 0
        if not sm86:
            op = (0xef40 if space == 'local' else 0xef48) + (0x10 if store else 0)
            return word(op, reg, RZ, (20, 24, 4 * index), (48, 3, 4))
        op = ((0x983, 0x387) if space == 'local' else (0x984, 0x388))[store]
        return amp.inst(op, 0, RZ, [(32, 8, reg), (40, 24, 4 * index), (73, 3, 4)])

    if not global_:
        code += [amp.inst(0xa02, 16 + i, 0, [*amp.cbuf(4 + i), (72, 4, 15)]) if sm86
                 else fixture.maxwell_mov_c(16 + i, 3, 4 + i) for i in range(16)]
        code += [direct(i, True) for i in range(16)]
    out = observe(sm86, code, READS, lambda s, off: [access(s, off)])
    code += [access(size, off, True, 4) for size, off in WRITES]
    if global_:
        # Read back a different aligned block over the address pair itself.
        code.append(access(6, 48, reg=8))
        code += [store_result(8 + i, out + i) for i in range(4)]
    else:
        for i in range(16):
            code += [direct(i), store_result(0, out + i)]
    return program(sm86, code)


def expected_loads(data, reads):
    return tuple(v for size, off in reads for v in read(data, size, off))


def constant_loads():
    for sm86 in (False, True):
        kinds = ['LDC', 'LDC indexed']
        if sm86:
            kinds += ['ULDC', 'ULDC indexed', 'LDC.IS', 'LDC.ISL']
        for kind in kinds:
            yield Program(sm86, constants(sm86, kind), kind)


def accesses():
    for sm86 in (False, True):
        for space in ('global', 'local', 'shared'):
            for variant in (('register', 'uniform') if sm86 else ('register',)):
                yield Program(sm86, memory(sm86, space, variant), space, variant)
    yield Program(True, memory(True, 'global', 'descriptor'), 'global', 'descriptor')
    yield Program(False, memory(False, 'global', 'generic'), 'global', 'generic')


class Memory(Translated):
    @shader(constant_loads)
    def test_constants(self, mod, sm86, kind):
        other = bytes(b ^ 255 for b in INITIAL[:32])
        for delta in ((0, 16) if kind not in ('LDC', 'ULDC') else (0,)):
            for bank in ((3, 4) if '.IS' in kind else (3,)):
                with self.subTest(sm86=sm86, kind=kind, index=delta, bank=bank):
                    index = 16 + delta + ((bank - 3) << 16)
                    c = run.c3([*words(INITIAL[:32]), index])
                    c.update({('c4', i): w for i, w in enumerate(words(other))})
                    shared, _, _ = run.execute(mod, c)
                    data = INITIAL if bank == 3 else other
                    want = expected_loads(data[delta:], READS[:-1])
                    self.assertEqual(tuple(shared[SINK + i] for i in range(len(want))), want)

    @shader(accesses)
    def test_loads_and_stores(self, mod, sm86, space, variant):
        for data in (INITIAL, bytes(x ^ 255 for x in INITIAL)):
            with self.subTest(sm86=sm86, space=space, variant=variant, first=data[0]):
                global_ = space == 'global'
                c = run.c3(words(SOURCE + data)) | {('c0', 0x44): run.STORAGE}
                shared, storage, _ = run.execute(mod, c, enumerate(words(data), 4))
                want = expected_loads(data, READS)
                self.assertEqual(tuple(shared[SINK + i] for i in range(len(want))), want)
                after = bytearray(data)
                for size, off in WRITES:
                    n = WIDTHS[size]
                    after[off:off + n] = SOURCE[:n]
                if global_:
                    self.assertEqual(storage, dict(enumerate(words(after), 4)))
                observed = after[48:64] if global_ else after
                self.assertEqual(tuple(shared[SINK + len(want) + i] for i in range(len(observed) // 4)), words(observed))


if __name__ == '__main__':
    unittest.main()
