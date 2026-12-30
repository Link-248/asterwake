"""The Vulkan library's buffer_loads (spv_loads.py): words read through a constant buffer's 64-bit handle, the buffer looked up in the pool table once.

main holds the reads as the translator writes them (InstEmitAmpere.cs ABindlessConstant): two handles from io, read in turn at constant offsets, at an index + a positive,
a negative and no offset, and inside a branch. The interpreter of test_vk_gmem_cache.py runs main before and after over a table of pools: every word is the same, and is the
pool's word inside the buffer and 0 outside it. Buffers lie inside a pool, start in one without a hint, run over its end into the pool that starts there or into nothing,
lie in no pool, are empty, and lie in the table's last entry. The one difference: a buffer that starts in no pool is 0 throughout, also where it runs into one."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: E702 (its folders)
from spv_gmem import loop_pool_search
from spv_loads import buffer_loads
from spv_locals import promote_locals
from spv_module import Module
from test_vk_gmem_cache import M, SHADER, calls, run  # noqa: E402
from test_vk_gmem_helpers import pool_table, word_at  # noqa: E402

READS = [(0, None, 0), (1, None, 0x10), (0, None, 0x14), (1, 'i', 0), (0, 'i', 48), (0, 'i', 52), (1, 'j', -4), (0, 'j', 8), (1, None, 0xfffc)]   # (handle, index, offset), io 16 on


def read(out, handle, index, offset):
    lo, hi = f'lo{handle}', f'hi{handle}'
    at = f'bl{out} = {lo} << 4, bh{out} = ((({hi} << 4) | ({lo} >> 28)) & 0x1ffffu)'
    if index is None: inside = f'{min((offset & M) >> 4, 0x7ffff) << 13 | 0x1fff}u < {hi}'
    else:
        inside = f'(({index} + {offset & M}u) >> 4) < ({hi} >> 13)'
        at += f', cl{out} = bl{out} + {index}, ch{out} = bh{out} + uint(int({index}) >> 31) + (cl{out} < bl{out} ? 1u : 0u)'
    b = 'b' if index is None else 'c'
    lo_, hi_ = f'{b}l{out}', f'{b}h{out}'
    if offset:
        at += f', dl{out} = {lo_} + {offset & M}u, dh{out} = ' + (f'({hi_} + 0xffffffffu)' if offset < 0 else hi_) + f' + (dl{out} < {lo_} ? 1u : 0u)'
        lo_, hi_ = f'dl{out}', f'dh{out}'
    return f'uint {at}, v{out} = gload({lo_}, {hi_}); bool in{out} = {inside}; io.w[{out}] = in{out} ? v{out} : 0u;\n'


MAIN = ('void main()\n{\nuint lo0 = io.w[0], hi0 = io.w[1], lo1 = io.w[2], hi1 = io.w[3], i = io.w[4], j = io.w[5];\n' + ''.join(read(16 + k, *r) for k, r in enumerate(READS))
        + 'if (io.w[6] != 0u) { ' + read(40, 0, 'i', 4) + ' }\n@MORE@}\n')
BODY = SHADER[:SHADER.index('uint plus1')]


def build(d, more=''):
    (d / 's.comp').write_text(BODY + MAIN.replace('@MORE@', more))
    r = subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.2', str(d / 's.comp'), '-o', str(d / 's.spv')], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    m = Module((d / 's.spv').read_bytes())
    promote_locals(m); loop_pool_search(m)
    return m, {next(v['id'] for v in m.resources() if v['binding'] == 0)}


def pack(base, size): return base >> 4 & M, base >> 36 | (size >> 4) << 13


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val'), 'needs glslang and SPIRV-Tools')
class BufferLoads(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            m, tables = build(d)
            cls.before = Module(m.data())
            cls.n = buffer_loads(m, tables)
            (d / 'r.spv').write_bytes(m.data())
            cls.val = subprocess.run(['spirv-val', '--target-env', 'vulkan1.2', str(d / 'r.spv')], capture_output=True, text=True)
            cls.after = m

    def test_one_lookup_a_buffer(self):
        self.assertEqual(self.val.returncode, 0, self.val.stdout + self.val.stderr)
        self.assertEqual(self.n, len(READS) + 1)
        self.assertEqual(sorted(calls(self.after).values()), [2, len(READS) + 1], 'two lookups, one call a word, no helper call left')

    def test_worker_releases_module_before_batch_collection(self):
        import gc, weakref
        m = self.before.copy()
        tables = {next(v['id'] for v in m.resources() if v['binding'] == 0)}
        ref = weakref.ref(m)
        if gc.isenabled(): self.addCleanup(gc.enable)
        gc.disable()
        self.assertEqual(buffer_loads(m, tables), len(READS) + 1)
        self.assertEqual(m.data(), self.after.data())
        del m
        self.assertIsNone(ref())

    def test_left_alone(self):
        """a read nothing bounds, one bounded by another handle's size, and one whose other value is not 0"""
        for more in ('io.w[50] = gload(lo0 << 4, ((hi0 << 4) | (lo0 >> 28)) & 0x1ffffu);',
                     'uint q = gload(lo0 << 4, ((hi0 << 4) | (lo0 >> 28)) & 0x1ffffu); bool b = 0u < (hi1 >> 13); io.w[50] = b ? q : 0u;',
                     'uint q = gload(lo0 << 4, ((hi0 << 4) | (lo0 >> 28)) & 0x1ffffu); bool b = 0u < (hi0 >> 13); io.w[50] = b ? q : 1u;'):
            with tempfile.TemporaryDirectory() as t:
                m, tables = build(Path(t), more)
                helper = {v: k for k, v in m.names.items()}['gload(u1;u1;']
                self.assertEqual(buffer_loads(m, tables), len(READS) + 1)
                self.assertEqual(calls(m)[helper], 1, more)

    def check(self, table, pools, handles):
        size = lambda h: h[1] >> 13 << 4
        base = lambda h: (h[1] & 0x1fff) << 36 | h[0] << 4
        host = lambda a: next((a + dl for s, e, dl in pools if s <= a < e), None)
        sink = table[6] | table[7] << 32
        for k, h0 in enumerate(handles):
            h1 = handles[(k * 5 + 2) % len(handles)]
            for i, j in ((0, 0), (16, 4), (size(h0) - 52 & M, size(h1) + 3 & ~3), (0x80000000, 0xfffffff8), (0xffff0, 0x7ffffff0)):
                io = {0: h0[0], 1: h0[1], 2: h1[0], 3: h1[1], 4: i, 5: j, 6: k & 1}
                reads = []
                got = run(self.after, table, io, reads=reads)
                if all(host(base(h)) or not host(base(h) + size(h) - 1) for h in (h0, h1)): self.assertEqual(got, run(self.before, table, io), f'{h0} {h1} {i:#x} {j:#x}')
                for n, (h, x, c) in enumerate(READS):
                    h = (h0, h1)[h]; off = ({'i': i, 'j': j}.get(x, 0) + c) & M
                    at = host(base(h) + off) if off < size(h) and host(base(h)) else None
                    self.assertEqual(got[0][16 + n], 0 if at is None else word_at(at), f'read {n} of {h}, offset {off:#x}')
                for at, _ in reads: self.assertTrue(at == sink or any(s + dl <= at < e + dl for s, e, dl in pools), f'a read outside every pool: {at:#x}')

    def test_same_words(self):
        table, pools, _ = pool_table(300)
        s, _, dl = pools[150]; e = pools[151][0]
        table[151 * 8 + 2:151 * 8 + 4] = [e & M, e >> 32]; pools[150] = (s, e, dl)   # pool 151 ends where pool 152 starts
        s1, e1, _ = pools[0]; s99, e99, _ = pools[98]
        self.check(table, pools, [pack(s1, 0x10000), pack(s99, 0x100), pack(s99 + 0x200000, 0x10000), pack(e99 - 0x100, 0x100), pack(e99 - 0x100, 0x10000), pack(e - 0x20, 0x10000),
                                  pack(e - 0x10000, 0x10000), pack(e, 0x40), pack(e99 + 0x100, 0x100), pack(0, 0x100), pack(s1 - 0x100, 0x1000), pack(s1, 0), pack(1 << 48, 0x1000)])

    def test_last_entry(self):
        table, pools, _ = pool_table(8191)
        s, e, _ = pools[-1]
        self.check(table, pools[-3:], [pack(s, 0x10000), pack(e - 0x40, 0x10000)])


if __name__ == '__main__': unittest.main()
