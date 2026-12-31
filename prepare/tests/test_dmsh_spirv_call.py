"""SPIR-V input argument pointers must survive optimized translation."""
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_mem as ampere
import test_dmsh_indexed_interp as fixture
from test_dmsh_maxwell_cas import mov


def maxwell(op, address, offset, *, extended=True, dynamic=False):
    opcode = {'cas': 0xeef0, 'add': 0xed00}[op] | int(extended)
    atomic = (opcode << 48) | ((offset & 0xfffff) << 28) | (4 << 20) | 0x70206
    expected = fixture.maxwell_mov_c(4, 0, 2) if dynamic else mov(4, 0x1234)
    sink = 0xef5c00000007ff06 | (48 << 20)
    return fixture.maxwell_pack([mov(2, address), mov(3, 9), expected, mov(5, 0x5678),
                                 atomic, sink, 0xe30000000007000f])


def translate(body, *, debug=False, **extra):
    with tempfile.TemporaryDirectory() as directory:
        p = Path(directory)
        (p/'k.bin').write_bytes(body)
        job = dict(key='k', stage='cs', code=str(p/'k.bin'), local=[32, 1, 1], shared=64,
                   ssbo_align=64, tex={}, img={}, attr={}, fout={}, debug=debug, **extra)
        (p/'jobs.json').write_text(json.dumps([job]))
        run = subprocess.run([fixture.XLATE, str(p/'jobs.json'), directory], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError(run.stdout + run.stderr)
        subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', str(p/'k.spv')], check=True)
        return subprocess.check_output([fixture.DIS, str(p/'k.spv')], text=True)


def ampere_cas(debug):
    body = b''.join(ampere.inst(*op) for op in (ampere.AtomgCas.CAS, ampere.AtomgCas.USE, ampere.EXIT))
    return translate(body, arch='sm86', nvn2_cs=[0, 0, 3, 0x40, 0], debug=debug,
                     subgroup_size=64, gs_passthrough=False)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class CallArguments(unittest.TestCase):
    def check_call(self, asm, expected, op):
        main, helper = asm.split('OpFunctionEnd', 1)
        self.assertEqual(asm.count('OpFunctionCall '), 1)
        call = next(line.split() for line in main.splitlines() if 'OpFunctionCall ' in line)
        params = call[5:]
        self.assertEqual(len(params), len(expected))
        self.assertEqual(len(set(params)), len(expected))
        self.assertIn(call[4] + ' = OpFunction %int ', helper)
        self.assertEqual(helper.count('OpFunctionParameter %_ptr_Function_int'), len(expected))
        self.assertEqual(helper.count(op + ' '), 1)
        self.assertIn('OpConvertUToPtr %_ptr_PhysicalStorageBuffer_uint', helper)
        self.assertIn('OpReturnValue ', helper)
        self.assertRegex(main, rf'OpStore %\w+ {call[0]}\b')
        values = {key: int(v) & 0xffffffff for key, v in re.findall(r'(%\w+) = OpConstant %int (-?\d+)', main)}
        stores = dict(re.findall(r'OpStore (%\w+) (%\w+)', main.split('OpFunctionCall')[0]))
        for ptr, want in zip(params, expected):
            self.assertIn(ptr + ' = OpVariable %_ptr_Function_int Function', main)
            value = stores[ptr]
            if want == 'cb':
                self.assertRegex(main, rf'(%\w+) = OpAccessChain %_ptr_Uniform_float %cp_c0 %int_0 %int_0 %int_2\s+'
                                       rf'(%\w+) = OpLoad %float \1\s+{value} = OpBitcast %int \2')
            else:
                self.assertEqual(values[value], want)

    def test_maxwell_cas(self):
        # Negative offsets with and without borrow, carry, non-extended and computed inputs.
        for address, offset, extended, dynamic in [(0, -4, True, False), (8, -4, True, False),
                                                   (0xfffffffc, 4, True, False), (16, 8, False, False),
                                                   (16, 0, True, True)]:
            with self.subTest(address=address, offset=offset, extended=extended, dynamic=dynamic):
                asm = translate(maxwell('cas', address, offset, extended=extended, dynamic=dynamic))
                full = (9 << 32) + address + offset
                self.check_call(asm, [full & 0xffffffff, full >> 32 if extended else 0,
                                      'cb' if dynamic else 0x1234, 0x5678], 'OpAtomicCompareExchange')

    def test_existing_maxwell_add(self):
        for debug in (True, False):
            with self.subTest(debug=debug):
                asm = translate(maxwell('add', 16, 4), debug=debug)
                self.check_call(asm, [20, 9, 0x1234], 'OpAtomicIAdd')

    def test_ampere_cas(self):
        for debug in (True, False):
            with self.subTest(debug=debug):
                self.check_call(ampere_cas(debug), [0, 0, 0, 0], 'OpAtomicCompareExchange')


if __name__ == '__main__':
    unittest.main()
