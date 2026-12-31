"""Check Maxwell global addresses at the memory helper boundary."""
from pathlib import Path
import re
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_indexed_interp as fixture
from test_dmsh_maxwell_cas import mov
from test_dmsh_spirv_call import maxwell, translate


def program(op, low, offset, extended):
    if op in ('add', 'cas'):
        return maxwell(op, low, offset, extended=extended)
    if op == 'red':
        word = 0xebf8000000070204 | (extended << 48) | ((offset & 0xfffff) << 28)
    else:
        word = (0xeed4000000070206 if op == 'ldg' else 0xeedc000000070204)
        word |= (extended << 45) | ((offset & 0xffffff) << 20)
    words = [mov(2, low), mov(3, 9), mov(4, 0x1234), word]
    if op == 'ldg':
        words.append(0xef5c00000007ff06 | (48 << 20))
    return fixture.maxwell_pack(words + [0xe30000000007000f])


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class SignedGlobalOffsets(unittest.TestCase):
    def check_address(self, op, low, offset, extended):
        asm = translate(program(op, low, offset, extended))
        main, helper = asm.split('OpFunctionEnd', 1)
        self.assertEqual(main.count('OpFunctionCall '), 1)
        args = next(line.split()[5:] for line in main.splitlines() if 'OpFunctionCall ' in line)
        constants = {k: int(v) & 0xffffffff for k, v in re.findall(r'(%\w+) = OpConstant %int (-?\d+)', main)}
        stores = dict(re.findall(r'OpStore (%\w+) (%\w+)', main.split('OpFunctionCall')[0]))
        base = (9 << 32) + low if extended else low
        address = (base + offset) & ((1 << (64 if extended else 32)) - 1)
        expected = [address & 0xffffffff, address >> 32]
        if op != 'ldg':
            expected.append(0x1234)
        if op == 'cas':
            expected.append(0x5678)
        self.assertEqual([constants[stores[p]] for p in args], expected)
        ptr = re.search(r'(%\w+) = OpConvertUToPtr %_ptr_PhysicalStorageBuffer_uint', helper).group(1)
        access = {'ldg': 'OpLoad %uint', 'stg': 'OpStore', 'cas': 'OpAtomicCompareExchange %uint',
                  'add': 'OpAtomicIAdd %uint', 'red': 'OpAtomicIAdd %uint'}[op]
        self.assertEqual(helper.count(f'{access} {ptr} '), 1)

    def test_offset(self):
        for op in ('ldg', 'stg', 'add', 'red', 'cas'):
            half = 1 << (23 if op in ('ldg', 'stg') else 19)
            for extended in (True, False):
                for low, offset in ((0, -4), (8, -4), (0xfffffffc, 4), (16, 4), (16, 0),
                                    (16, -half), (16, half - 4)):
                    with self.subTest(op=op, extended=extended, low=low, offset=offset):
                        self.check_address(op, low, offset, extended)


if __name__ == '__main__':
    unittest.main()
