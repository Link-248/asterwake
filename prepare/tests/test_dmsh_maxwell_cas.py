"""Maxwell packed 32-bit compare/exchange, observed through an STS of the old value."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_indexed_interp as fixture


def mov(reg, value):
    return 0x010000000007f000 | (value << 20) | reg


def program(shared, offset, *, extended=True, width64=False, layout=0, source=4, dest=6, subop=4, stage='cs'):
    if shared:
        op = 0xee00000000000000 | ((subop + width64) << 52)
        op |= ((offset & 0x3fffff) << 30) | (layout << 28)
        init = [mov(2, 16)]
    else:
        op = 0xeef0000000000000 | (extended << 48) | (width64 << 49)
        op |= ((offset & 0xfffff) << 28) | (layout << 50)
        init = [fixture.maxwell_mov_c(2, 0, 0x44), fixture.maxwell_mov_c(3, 0, 0x45)]
    cas = op | (source << 20) | (7 << 16) | (2 << 8) | dest
    # Distinct comparator and replacement, then sink the old value at shared word 12.
    words = init + [mov(4, 0x1234), mov(5, 0x5678), cas]
    if stage == 'cs' and dest != 255:
        words += [0xef5c00000007ff00 | (48 << 20) | dest]
    words += [0xe30000000007000f]
    body = fixture.maxwell_pack(words)
    if stage == 'cs':
        return body
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    return bytes(header) + body


def translate(code, stage='cs', reject=None):
    with tempfile.TemporaryDirectory() as directory:
        p = Path(directory)
        (p/'k.bin').write_bytes(code)
        job = dict(key='k', stage=stage, code=str(p/'k.bin'), local=[1, 1, 1], shared=64,
                   ssbo_align=64, tex={}, img={}, attr={}, fout={}, debug=False)
        (p/'jobs.json').write_text(json.dumps([job]))
        run = subprocess.run([fixture.XLATE, str(p/'jobs.json'), directory], capture_output=True, text=True)
        if reject:
            if run.returncode == 0 or reject not in run.stderr or (p/'k.spv').exists():
                raise AssertionError((reject, run.stdout, run.stderr))
            return
        if run.returncode != 0:
            raise AssertionError(run.stdout + run.stderr)
        subprocess.run([fixture.VAL, '--target-env', 'vulkan1.1', str(p/'k.spv')], check=True)
        return subprocess.check_output([fixture.DIS, str(p/'k.spv')], text=True), json.loads((p/'k.res.json').read_text())


def execute(asm, memory):
    """Evaluate the fixture's straight-line integer path and its single atomic."""
    value = {}
    stores = {}
    atomic = []
    for line in asm.splitlines():
        fields = line.split()
        if not fields or fields[0] == ';':
            continue
        if fields[0] == 'OpStore':
            ptr = value[fields[1]]
            (stores if ptr[0] == 'local' else memory)[ptr] = value[fields[2]]
            continue
        if fields[1:2] != ['=']:
            continue
        dst, _, op, *args = fields
        if op == 'OpConstant':
            value[dst] = int(args[1]) & 0xffffffff
        elif op == 'OpVariable' and args[-1] == 'Function':
            value[dst] = ('local', dst)
        elif op == 'OpAccessChain':
            indices = tuple(value[x] for x in args[2:])
            if args[0] == '%_ptr_Workgroup_uint':
                value[dst] = ('shared', *indices)
            else:
                value[dst] = (args[1], *indices)
        elif op == 'OpLoad':
            ptr = value[args[1]]
            value[dst] = (stores if ptr[0] == 'local' else memory)[ptr]
        elif op == 'OpBitcast':
            value[dst] = value[args[1]]
        elif op in ('OpIAdd', 'OpISub', 'OpBitwiseAnd', 'OpShiftRightLogical'):
            a, b = (value[x] for x in args[1:])
            if op == 'OpIAdd':
                result = a + b
            elif op == 'OpISub':
                result = a - b
            elif op == 'OpBitwiseAnd':
                result = a & b
            else:
                result = a >> b
            value[dst] = result & 0xffffffff
        elif op == 'OpAtomicCompareExchange':
            ptr, scope, eq, ne, new, expected = (value[x] for x in args[1:])
            atomic.append((args[0], ptr, scope, eq, ne))
            value[dst] = memory[ptr]
            if value[dst] == expected:
                memory[ptr] = new
        elif op.startswith('OpAtomic'):
            raise AssertionError(line)
    return atomic


class PackedCompareExchange(unittest.TestCase):
    def test_memory_and_old_value(self):
        for shared, extended in ((True, False), (False, False), (False, True)):
            for step, dest in ((2, 6), (-1, 4), (0, 255)):
                offset = step if shared else step * 4
                with self.subTest(shared=shared, extended=extended, offset=offset, dest=dest):
                    asm, reflection = translate(program(shared, offset, extended=extended, dest=dest))
                    self.assertEqual(asm.count('OpAtomicCompareExchange '), 1)
                    if shared:
                        self.assertEqual(reflection['sbufs'], [])
                        target = ('shared', 4 + step)
                    else:
                        self.assertEqual(len(reflection['sbufs']), 1)
                        sb = reflection['sbufs'][0]
                        self.assertEqual((sb['cb_slot'], sb['cb_offset'], sb['flags']), (0, 68, 1))
                        target = ('%cp_s0', 0, 4 + step)
                    for old in (0x1234, 0xdeadbeef):
                        memory = {('%cp_c0', 0, 17, 0): 0x1010, target: old, ('shared', 12): 0}
                        expected = dict(memory)
                        if old == 0x1234:
                            expected[target] = 0x5678
                        if dest != 255:
                            expected[('shared', 12)] = old
                        self.assertEqual(execute(asm, memory), [('%uint', target, 1, 0, 0)])
                        self.assertEqual(memory, expected)

    def test_unsupported_forms(self):
        for shared in (True, False):
            instruction = 'AtomsCas' if shared else 'AtomCas'
            cases = [dict(width64=True), dict(layout=1), dict(layout=2), dict(layout=3),
                     dict(source=254), dict(source=255)]
            if shared:
                cases += [dict(subop=0), dict(subop=7)]
            for opts in cases:
                with self.subTest(shared=shared, opts=opts):
                    translate(program(shared, 0, **opts),
                              reject=f'Maxwell {instruction} requires a packed 32-bit register pair')
        translate(program(True, 0, stage='fs'), 'fs', reject='Maxwell AtomsCas requires a compute shader')


if __name__ == '__main__':
    unittest.main()
