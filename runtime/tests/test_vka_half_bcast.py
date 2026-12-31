"""vka_spv_half_bcast (runtime/vulkan/vka_spv_bcast.c): a scalar shuffle of lane (SubgroupLocalInvocationId & 0xffffffe0) | k, k a constant under 32, becomes
broadcasts of lanes k and 32 + k and a select on the half, with the Ballot capability and a bool type added where missing; the AND alone (k 0), either operand order and
an index under bit-casts are taken; k 32 or more, another mask, a vector result or a module without the lane built-in are left alone. Built with the host's C compiler; the
spirv-val check is skipped without SPIRV-Tools."""
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

REPO = Path(__file__).resolve().parents[2]
SRC = REPO / 'runtime/vulkan/vka_spv_bcast.c'
MAIN = r'''
#include "vulkan/vka_spvpatch.h"
#include <stdio.h>
#include <stdlib.h>
int main(int c, char **v) {
    FILE *f = fopen(v[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    uint32_t *w = malloc(n); if (fread(w, 1, n, f) != (size_t)n) return 2; fclose(f);
    size_t on = 0; int sites = 0; char err[256]; uint32_t *o = vka_spv_half_bcast(w, n / 4, &on, &sites, err, sizeof err);
    if (!o) { fprintf(stderr, "%s", err); return 3; }
    printf("%d\n", sites); f = fopen(v[2], "wb"); fwrite(o, 4, on, f); fclose(f); return 0;
}
'''
OpTypeBool, OpCapability, OpBitcast, OpBitwiseAnd, OpBitwiseOr, OpSelect, OpINotEqual = 20, 17, 124, 199, 197, 169, 171
OpBroadcast, OpShuffle, CapBallot = 337, 345, 64


def ins(op, *a): return [(len(a) + 1) << 16 | op, *a]


def module(case='or'):
    """A compute module: %9 the lane variable, %34 the shuffle of %13 (or the vector %18) at the index built by `case`"""
    main, void, fn, u32, i32, f32, v2, pin, lane, scope, mask, k, val, imask, ik, one, vec = 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 18
    w = ins(OpCapability, 1) + ins(OpCapability, 61) + ins(OpCapability, 65) + ins(14, 0, 1)
    w += ins(15, 5, main, *struct.unpack('<2I', b'main\0\0\0\0'), lane) + ins(16, main, 17, 64, 1, 1)
    if case != 'nolane': w += ins(71, lane, 11, 41)
    w += ins(19, void) + ins(33, fn, void) + ins(21, u32, 32, 0) + ins(21, i32, 32, 1) + ins(22, f32, 32) + ins(23, v2, f32, 2) + ins(32, pin, 1, u32)
    w += ins(43, u32, scope, 3) + ins(43, u32, mask, 0xffffffc0 if case == 'mask' else 0xffffffe0) + ins(43, u32, k, 40 if case == 'k40' else 5)
    w += ins(43, u32, val, 7) + ins(43, i32, imask, 0xffffffe0) + ins(43, i32, ik, 9) + ins(43, f32, one, 0x3f800000) + ins(44, v2, vec, one, one)
    w += ins(59, pin, lane, 1) + ins(54, void, main, 0, fn) + ins(248, 30) + ins(61, u32, 31, lane)
    if case == 'cast':
        w += ins(OpBitcast, i32, 35, 31) + ins(OpBitwiseAnd, i32, 32, 35, imask) + ins(OpBitwiseOr, i32, 33, ik, 32) + ins(OpBitcast, u32, 36, 33)
        idx = 36
    else:
        w += ins(OpBitwiseAnd, u32, 32, *((mask, 31) if case == 'swap' else (31, mask)))
        w += ins(OpBitwiseOr, u32, 33, *((k, 32) if case == 'swap' else (32, k)))
        idx = 32 if case == 'k0' else 33
    w += ins(OpShuffle, v2, 34, scope, vec, idx) if case == 'vector' else ins(OpShuffle, u32, 34, scope, val, idx)
    w += ins(253) + ins(56)
    return struct.pack(f'<{5 + len(w)}I', 0x07230203, 0x00010300, 0, 64, 0, *w)


def walk(data):
    w = struct.unpack(f'<{len(data) // 4}I', data); i = 5
    while i < len(w):
        yield w[i] & 0xffff, w[i + 1:i + (w[i] >> 16)]; i += w[i] >> 16


class HalfBcast(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: raise unittest.SkipTest('no C compiler')
        cls.d = tempfile.TemporaryDirectory(); d = Path(cls.d.name)
        (d / 'm.c').write_text(MAIN)
        r = subprocess.run([cc, '-std=c11', '-O1', '-Wall', '-Werror', *INCLUDES, '-I', str(REPO / 'runtime/vulkan'), str(SRC), str(d / 'm.c'), '-o', str(d / 'hb')], capture_output=True, text=True)
        if r.returncode: raise AssertionError(r.stderr)
        cls.exe = d / 'hb'

    @classmethod
    def tearDownClass(cls): cls.d.cleanup()

    def run_pass(self, data):
        d = Path(self.d.name); (d / 'in.spv').write_bytes(data)
        r = subprocess.run([str(self.exe), str(d / 'in.spv'), str(d / 'out.spv')], capture_output=True, text=True)
        return (int(r.stdout), (d / 'out.spv').read_bytes()) if r.returncode == 0 else None

    def check_valid(self, data):
        val = shutil.which('spirv-val')
        if not val: return
        p = Path(self.d.name) / 'v.spv'; p.write_bytes(data)
        r = subprocess.run([val, '--target-env', 'vulkan1.1', str(p)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    def rewritten(self, case, k):
        self.check_valid(module(case))
        sites, out = self.run_pass(module(case))
        self.assertEqual(sites, 1)
        ops = [(op, tuple(a)) for op, a in walk(out)]
        self.assertFalse([a for op, a in ops if op == OpShuffle], 'a shuffle left')
        self.assertIn((OpCapability, (CapBallot,)), ops)
        self.assertEqual(len([a for op, a in ops if op == OpTypeBool]), 1)
        consts = {a[1]: a[2] for op, a in ops if op == 43}
        lanes = sorted(consts[a[4]] for op, a in ops if op == OpBroadcast)
        self.assertEqual(lanes, [k, 32 + k])
        sel = [a for op, a in ops if op == OpSelect]
        self.assertEqual(len(sel), 1)
        self.assertEqual(sel[0][1], 34)   # the shuffle's result id, so its uses are unchanged
        hi = {a[1]: a for op, a in ops if op == OpBroadcast}
        self.assertEqual(consts[hi[sel[0][3]][4]], 32 + k)   # (lane & ~31) != 0 takes lane 32 + k
        self.assertGreater(struct.unpack_from('<I', out, 12)[0], 64)   # the bound covers the new ids
        self.check_valid(out)

    def test_or_of_the_half_and_a_constant(self): self.rewritten('or', 5)
    def test_operands_in_the_other_order(self): self.rewritten('swap', 5)
    def test_lane_zero_of_the_half(self): self.rewritten('k0', 0)
    def test_index_under_bit_casts(self): self.rewritten('cast', 9)

    def test_left_alone(self):
        for case in ('k40', 'mask', 'vector', 'nolane'):
            self.check_valid(module(case))
            self.assertIsNone(self.run_pass(module(case)), case)


if __name__ == '__main__':
    unittest.main()
