"""SM86 64-bit integer atomics on global memory, made of two 32-bit ones: ATOMG (0x3a8, 0x9a8) and RED (0x98e)."""
from itertools import product
import unittest
from test_dmsh_ampere_atoms import program
from test_dmsh_ampere_atoms_cas import EXIT, ampere_inst, matrix, mov, store
from test_dmsh_ampere_global_retry import FORMS, counter

U64, S64 = 2, 5
WIDE = (1 << 64) - 1
OPS = {0: lambda a, b: a + b & WIDE, 5: lambda a, b: a & b, 6: lambda a, b: a | b, 7: lambda a, b: a ^ b}   # Add, And, Or, Xor


def wide(form, op, size=U64, **kwargs):
    word = counter(form, 3, **kwargs)
    return word & ~(7 << 73 | 7 << 87) | size << 73 | op << 87


def shader(word):
    # c3 = base low, base high, value low, value high, untouched low, untouched high, UR
    rd = word >> 16 & 255
    code = [mov(4, 0), mov(5, 4), mov(6, 8), mov(7, 12), mov(8, 16), mov(9, 20)]
    if word >> 91 & 1 and word >> 64 & 63 != 63:
        code.append(ampere_inst(0xab9, rd=word >> 64 & 63, fields=((38, 16, 24), (54, 5, 3), (73, 3, 4))))
    results = [store(8, 0), store(9, 4)] if rd == 255 or word & 0xfff == 0x98e else [store(rd, 0), store(rd + 1, 4)]
    return b''.join([*code, word.to_bytes(16, 'little'), *results, EXIT])


def run(word):
    return program(matrix.translate(shader(word), 32, 32), storage_word=4, wide=True)


def args(value): return [80, 7, value & 0xffffffff, value >> 32, 98, 99, 0]


class GlobalWide(unittest.TestCase):
    VALUES = (0, 1, 0xffffffff, 1 << 32, 0x1ffffffff, 1 << 63, WIDE, 0x0123456789abcdef)

    def test_values(self):
        for form, op, size in product(FORMS, OPS, (U64, S64)):
            invoke = run(wide(form, op, size))
            for old, value in product(self.VALUES, repeat=2):
                with self.subTest(form=hex(form), op=op, size=size, old=hex(old), value=hex(value)):
                    (low, high, memory), events = invoke(args(value), initial=old)
                    self.assertEqual(memory, OPS[op](old, value))
                    self.assertEqual(low | high << 32, 98 | 99 << 32 if form == 0x98e else old)
                    self.assertEqual(len(events), 2)

    def test_result_over_its_sources(self):   # as Metroid Prime 4 has it: the result in the value's registers
        for form, rd in product((0x3a8, 0x9a8), (4, 5, 6, 7)):
            (low, high, memory), _ = run(wide(form, 0, rd=rd))(args(0x1ffffffff), initial=0x2fffffffe)
            self.assertEqual((low | high << 32, memory), (0x2fffffffe, 0x4fffffffd))
        (low, high, memory), _ = run(wide(0x9a8, 0, rd=255))(args(5), initial=7)
        self.assertEqual((low, high, memory), (98, 99, 12))

    def test_other_invocations(self):   # additions of others before either step: none is lost
        for form in FORMS:
            invoke = run(wide(form, 0))
            for a, b in product((0, 1, 0xffffffff, 0x100000000), repeat=2):
                (_, _, memory), _ = invoke(args(0x1ffffffff), (a, b), initial=0xfffffff0)
                self.assertEqual(memory, 0xfffffff0 + 0x1ffffffff + a + b)

    def test_metroid_prime_4(self):   # ATOMG.U64.ADD R0, [UR4], R0
        word = 0x000ea200081ee544 << 64 | 0x00000000ff0009a8
        self.assertEqual((word >> 73 & 7, word >> 87 & 15), (U64, 0))
        asm = matrix.translate(shader(word), 32, 32)
        self.assertEqual(asm.count('OpAtomicIAdd'), 2)

    def test_others_still_stop(self):
        for op in (1, 2):
            with self.assertRaises(Exception):
                run(wide(0x9a8, op))


if __name__ == '__main__':
    unittest.main()
