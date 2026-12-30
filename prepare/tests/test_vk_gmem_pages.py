"""Shared fragment pool lookups. Validate the emitted module and interpret
both sides, including branches, holes, 64-bit carries and physical read order."""
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
VKA = Path(__file__).resolve().parents[2] / 'runtime/vulkan'
sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: E702 (its folders)
from spv_gmem import loop_pool_search
from spv_loads import cache_raw_loads
from spv_locals import promote_locals
from spv_module import Module, OP_BITCAST, OP_COMPOSITE_CONSTRUCT, OP_FUNCTION_CALL, OP_IADD, OP_SELECT, OP_TYPE_INT, OP_TYPE_VECTOR
from test_vk_gmem_cache import M, SHADER, run  # noqa: E402
from test_vk_gmem_helpers import pool_table  # noqa: E402
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

MASK = (1 << 64) - 1
OFFSETS = (4, 8, 60, 512, 124, 1028, 2048, 4092, 4100, 4104, 4128, 4152, 4196, 5132, 6200, 8188)
TOOL = '''#include "vulkan/vka_spvpatch.h"
#include <stdio.h>
#include <stdlib.h>
int main(void) {
    static uint32_t w[1 << 18];
    size_t n = fread(w, 4, 1 << 18, stdin), out = 0;
    int groups = 0, calls = 0;
    uint32_t *p = vka_spv_rawpages(w, n, &out, &groups, &calls);
    if (!p && (out || groups || calls)) return 1;
    printf("%d %d\\n", groups, calls);
    if (p) fwrite(p, 4, out, stdout);
    free(p);
    return 0;
}
'''


def shader(offsets, loop=False, signed=False, bad_carry=False):
    lines = [SHADER.split('void main()')[0].replace('layout(local_size_x = 1) in;', ''),
             'void main() {', 'uint base=io.w[0], high=io.w[1];']
    if loop:
        lines.append('for (uint it=0;it<2;it++) {')
    lines.append('uint lo=base, hi=high;')
    for i, off in enumerate(offsets):
        x = f'uint(int(lo)+{off})' if signed else f'lo+{off}u'
        carry = 'hi' if bad_carry else 'lo' if signed or i % 2 else f'{off}u'
        lines.extend([f'uint x{i}={x}, y{i}=hi+(x{i} < {carry} ? 1u : 0u);',
                      f'if ((io.w[2]&{1<<i}u)==0u) io.w[{i+3}]=gload(x{i},y{i});'])
    if loop:
        lines.append('base+=4096u; high+=base<4096u?1u:0u; }')
    lines.extend(['gstore(io.w[0],io.w[1],7u);', '}'])
    return '\n'.join(lines)


def table_at(base):
    table, pools, _ = pool_table(0)
    # Each 4 KiB run can map a prefix, a suffix, two pieces, or neither.
    spans = [((0, 4096),), ((0, 64), (64, 4096)), ((0, 1024), (2500, 4096)),
             ((120, 4096),), ((4, 512),), ((0, 4092),), (), ((0, 1024), (1072, 2048))]
    for j, pieces in enumerate(spans):
        page = (base + j * 4096) & MASK
        for start, end in pieces:
            lo = page + start
            pools.append((lo, min(page + end, MASK), (0x12_fffffffc + j * 8192 - lo + start * 3) & MASK))
    for i, row in enumerate(sorted(pools), 1):
        table[8*i:8*i+6] = [w for val in row for w in (val & M, val >> 32)]
    return table


@unittest.skipUnless(all(shutil.which(tool) for tool in ('glslangValidator', 'spirv-val', 'cc')), 'needs GLSL, SPIR-V and C tools')
class GmemPages(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.d = d = Path(tmp.name)
        (d / 'tool.c').write_text(TOOL)
        subprocess.run(['cc', '-g', '-fsanitize=address,undefined', *INCLUDES, f'-I{VKA}', f'-I{Path(__file__).resolve().parents[2] / 'runtime'}',
                        '-o', d / 'tool', d / 'tool.c', *VKA.glob('vka_spv*.c')], check=True)

    def module(self, offsets=OFFSETS, **kw):
        src = self.d / 's.frag'
        src.write_text(shader(offsets, **kw))
        p = self.d / 's.spv'
        subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.2', src, '-o', p], check=True, stdout=subprocess.DEVNULL)
        m = Module(p.read_bytes())
        promote_locals(m)
        loop_pool_search(m)
        table = next(r['id'] for r in m.resources() if r['binding'] == 0)
        made = {}
        self.assertEqual(cache_raw_loads(m, {table}, made), len(offsets))
        self.assertTrue(all(n == 1 for n, _ in made.values()))
        return m

    def rewrite(self, m, groups):
        def check(data):
            subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', '-'], input=data, check=True)
        check(m.data())
        line, _, out = subprocess.check_output([self.d / 'tool'], input=m.data()).partition(b'\n')
        self.assertEqual(tuple(map(int, line.split())), groups)
        self.assertEqual(bool(out), groups[0] > 0)
        if out:
            check(out)
            return Module(out)

    def compare(self, m, new, table, addresses):
        rng = random.Random(4783)
        for address in addresses:
            for guard in (0, rng.randrange(65536), 65535):
                io = {0: address & M, 1: address >> 32 & M, 2: guard}
                before, after = [], []
                self.assertEqual(run(m, table, io, reads=before), run(new, table, io, reads=after))
                self.assertEqual(before, after)

    def test_ordered_reads(self):
        m = self.module()
        new = self.rewrite(m, (2, 16))
        for base in (0, 2**32 - 4096, 2**64 - 4096):
            self.compare(m, new, table_at(base), (base + i*4096 + off for i in range(8) for off in (0, 60, 120, 4092)))
        table, pools, _ = pool_table(8191)
        self.compare(m, new, table, (row[0] + off for row in pools[-2:] for off in (-8, 60, 4092)))

    def test_loop_carried_signed_base(self):
        m = self.module(OFFSETS[:9], signed=True, loop=True)
        new = self.rewrite(m, (1, 8))
        base = 2**32 - 4096
        self.compare(m, new, table_at(base), (base + off for off in (60, 4092, 8192, 20480)))

    def test_leave_unmatched_calls_alone(self):
        self.rewrite(self.module(OFFSETS[:7]), (0, 0))
        self.rewrite(self.module(bad_carry=True), (0, 0))
        self.rewrite(self.module([n + 1 for n in OFFSETS]), (0, 0))
        self.rewrite(self.module([n + 65536 for n in OFFSETS]), (0, 0))

    def test_packed_addition_is_not_address_arithmetic(self):
        m = self.module(OFFSETS[:8])
        m.ins.insert(0, [2 << 16 | 17, 22])  # OpCapability Int16
        packed = m.add_type(OP_TYPE_VECTOR, m.add_type(OP_TYPE_INT, 16, 0), 2)
        lows = {x[4] for x in m.ins if x[0] == 6 << 16 | OP_FUNCTION_CALL}
        out = []
        for x in m.ins:
            if x[0] & 0xffff == OP_IADD and x[2] in lows:
                a, b, r = m.new_id(), m.new_id(), m.new_id()
                out.extend([[4 << 16 | OP_BITCAST, packed, a, x[3]],
                            [4 << 16 | OP_BITCAST, packed, b, x[4]],
                            [x[0], packed, r, a, b],
                            [4 << 16 | OP_BITCAST, x[1], x[2], r]])
            else:
                out.append(x)
        self.assertEqual(len(out) - len(m.ins), 3 * 8)
        m.ins = out
        self.rewrite(m, (0, 0))

    def test_unknown_helper(self):
        m = self.module(OFFSETS[:8])
        i, x = next((i, x) for i, x in enumerate(m.ins) if x[0] == 7 << 16 | OP_COMPOSITE_CONSTRUCT)
        ty = m.consts[x[4]][0]
        m.ins.insert(i+1, [5 << 16 | OP_IADD, ty, m.new_id(), x[4], x[4]])
        self.rewrite(m, (0, 0))
        m.ins.pop(i+1)
        sel = next(x[4] for x in m.ins if x[0] & 0xffff == 78)
        op = next(x for x in m.ins if x[0] & 0xffff == OP_SELECT and x[2] == sel)
        op[5] = m.add_const(op[1], 1)
        self.rewrite(m, (0, 0))
