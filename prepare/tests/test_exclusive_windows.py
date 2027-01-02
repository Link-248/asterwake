"""Synthetic AArch64 exclusive windows, without game binaries."""
from pathlib import Path
import os
import struct
import subprocess
import sys
import tempfile
import unittest

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
import nso_asm
from rewrite_image import Rewrite
from rewrite_exclusive import site_window, site_retry_window

md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
md.detail = True


def decode(words, base=0x1000):
    return list(md.disasm(struct.pack('<' + 'I' * len(words), *words), base))


def cbz(reg, frm, to):
    return 0x34000000 | (((to - frm) >> 2) & 0x7ffff) << 5 | reg


# ldaxrb w18,[x1]; cbz w18, store; clrex; b out;
# stlxrb w2,w3,[x1]; cbz w2, load
LDAXRB = 0x085ffc00 | 1 << 5 | 18
STLXRB = 0x0800fc00 | 2 << 16 | 1 << 5 | 3
CLREX = 0xd5033f5f
CBNZ = 1 << 24   # cbz as cbnz


class ExclusiveWindows(unittest.TestCase):
    def setUp(self):
        self.rw = Rewrite('main', None)
        self.rw.md, self.rw.patch_base, self.rw.key_page_off = md, 0x10000, 0x8000

    def rewrite(self, functions):
        from test_nso_match import image

        raw = image(functions)
        raw[0x1100:0x111c] = raw[0x20:0x3c]
        struct.pack_into('<I', raw, 4, 0x1100)
        struct.pack_into('<ii', raw, 0x1110, 0x3000 - 0x1100, 0x300c + 8 * len(functions) - 0x1100)
        raw[0x10:0x14] = b'NRO0'
        struct.pack_into('<I', raw, 0x18, len(raw))
        struct.pack_into('<6I', raw, 0x20, 0, 0x1000, 0x1000, 0x2000, 0x3000, 0x1000)
        struct.pack_into('<I', raw, 0x38, 0)
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'input.nro'
            src.write_bytes(raw)
            run = subprocess.run([sys.executable, str(TOOLS / 'rewrite/patch_nso.py'), str(src), tmp, 'nro0'],
                                 env=os.environ | {'DM_GAME': '', 'DM_REWRITE_J': '1'},
                                 capture_output=True, text=True)
            out = Path(tmp) / 'nro0.patched.bin'; self.out = out.read_bytes() if out.exists() else b''
            sites = Path(tmp) / 'nro0.sites.tsv'
            rows = [line.split('\t') for line in sites.read_text().splitlines()] if sites.exists() else []
            return run, rows

    def test_real_rewriter_accepts_branch_to_store_inside_window(self):
        words = [LDAXRB, cbz(18, 0x104, 0x110), CLREX,
                 nso_asm.B(0x10c, 0x118), STLXRB, cbz(2, 0x114, 0x100), 0xd65f03c0]
        run, rows = self.rewrite({0x100: words})
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn(['0x100', 'W', '0x118'], rows)

    def test_external_function_cannot_enter_window_interior(self):
        words = [LDAXRB, cbz(18, 0x104, 0x110), CLREX,
                 nso_asm.B(0x10c, 0x118), STLXRB, cbz(2, 0x114, 0x100), 0xd65f03c0]
        run, _ = self.rewrite({0x100: words, 0x200: [nso_asm.B(0x200, 0x110), 0xd65f03c0]})
        self.assertNotEqual(run.returncode, 0)
        self.assertIn('branch into window from another function 200', run.stderr)

    def test_retry_tail_cannot_reenter_uncopied_window_prefix(self):
        words = [LDAXRB, cbz(18, 0x104, 0x110), CLREX,
                 nso_asm.B(0x10c, 0x118), STLXRB, cbz(2, 0x114, 0x108)]
        words += [nso_asm.NOP] * ((0x200 - 0x118) // 4)
        words += [LDAXRB, cbz(18, 0x204, 0x110), 0xd65f03c0]
        run, _ = self.rewrite({0x100: words})
        self.assertNotEqual(run.returncode, 0)
        self.assertIn('retry copy branches into window 114', run.stderr)

    def entered(self, at, *code):
        """A function with a window at 0x100 (its store at 0x110) and code at 0x200, rewritten; → where the branch now at `at` leads, as the instructions there"""
        words = [LDAXRB, cbz(18, 0x104, 0x110), CLREX, nso_asm.B(0x10c, 0x118), STLXRB, CBNZ | cbz(2, 0x114, 0x200), 0xd65f03c0]
        run, _ = self.rewrite({0x100: words + [nso_asm.NOP] * ((0x200 - 0x11c) // 4) + [*code, 0xd65f03c0]})
        if run.returncode: return run.stderr
        jump, = decode([struct.unpack_from('<I', self.out, at)[0]], at)
        self.assertEqual(jump.mnemonic, 'b'); to = jump.operands[0].imm
        return list(md.disasm(self.out[to:to + 0x80], to))

    def test_retry_block_that_ends_in_a_plain_branch(self):   # ldaxrb; cbnz <out>; b <the window's store>, for a compiler that found no place beside the block
        code = self.entered(0x200, LDAXRB, CBNZ | cbz(18, 0x204, 0x118), nso_asm.B(0x208, 0x110))
        load = next(x for x in code if x.mnemonic == 'ldaxrb'); store = next(x for x in code if x.mnemonic == 'stlxrb')
        go = next(x for x in code if x.address == load.address + 8); again = next(x for x in code if x.address == store.address + 4)
        self.assertEqual((go.mnemonic, go.operands[0].imm), ('b', store.address))   # nothing between the load and the store leaves the copy
        self.assertEqual((again.mnemonic, again.operands[-1].imm), ('cbnz', load.address))

    def test_retry_block_that_a_copy_would_change_is_rejected(self):
        for name, word in (('ldrsw', 0x98ffffc3), ('add', nso_asm.ADDI(31, 31, 16)), ('str', 0xf81f0fe5), ('ldp', nso_asm.LDP_POST(5, 6, 31, 16)), ('mrs', nso_asm.MRS_TPIDRRO(5))):
            with self.subTest(name):   # a literal beside the code, sp moved (three ways), a thread register
                error = self.entered(0x200, LDAXRB, word, CBNZ | cbz(18, 0x208, 0x118), nso_asm.B(0x20c, 0x110))
                self.assertRegex(error, f'way into window 110 cannot be copied: 204 {name}')
        self.assertNotIsInstance(self.entered(0x200, LDAXRB, nso_asm.LDRX(5, 31, 1), CBNZ | cbz(18, 0x208, 0x118), nso_asm.B(0x20c, 0x110)), str)   # reading the stack is fine

    def test_other_ways_into_a_retry_block_are_rejected(self):
        block = [LDAXRB, CBNZ | cbz(18, 0x204, 0x118), nso_asm.B(0x208, 0x110), 0xd65f03c0]
        words = [LDAXRB, cbz(18, 0x104, 0x110), CLREX, nso_asm.B(0x10c, 0x118), STLXRB, CBNZ | cbz(2, 0x114, 0x200), 0xd65f03c0]
        words += [nso_asm.NOP] * ((0x200 - 0x11c) // 4) + block
        for to, ok in ((0x200, True), (0x204, False), (0x110, False)):
            with self.subTest(hex(to)):
                run, _ = self.rewrite({0x100: words, 0x300: [nso_asm.B(0x300, to)]})
                self.assertEqual(run.returncode == 0, ok, run.stderr)
                if not ok: self.assertRegex(run.stderr, 'branch into (retry block|window) from another function 300')
        from test_jump_solver import HI, bcond, cmp_w, ldr_w, ldrsw
        for to, ok in ((0x200, True), (0x204, False)):   # the same through a jump table of the function itself, at 0x240 and relative to it
            with self.subTest(table=hex(to)):
                table = [nso_asm.ADRP(4, 0x210, 0x240), nso_asm.ADDI(4, 4, 0x240), ldr_w(18), cmp_w(18, 1), bcond(HI, 0x220, 0x230), ldrsw(18, 4, 18), nso_asm.ADDR(18, 18, 4),
                         nso_asm.BR(18), 0xd65f03c0] + [nso_asm.NOP] * 3 + [0x230 - 0x240 & 0xffffffff, to - 0x240 & 0xffffffff, 0x1000]
                run, _ = self.rewrite({0x100: words[:6] + [nso_asm.B(0x118, 0x210)] + words[7:] + table})
                self.assertEqual(run.returncode == 0, ok, run.stderr)
                if not ok: self.assertIn('jump table target into retry block 22c', run.stderr)
        # the older form (no branch of its own, straight to the store) is not held to this: a data word can look like a branch, and games with it prepare today
        old = words[:-4] + [LDAXRB, 0x6b04025f, nso_asm.BEQ(0x208, 0x110) | 0, 0xd65f03c0]
        run, _ = self.rewrite({0x100: old, 0x300: [nso_asm.B(0x300, 0x204)]})
        self.assertEqual(run.returncode, 0, run.stderr)

    def test_way_in_that_never_reaches_the_store(self):   # another loop's failed compare shares the clrex
        for way in (cbz(5, 0x200, 0x108), nso_asm.B(0x200, 0x108)):
            code = self.entered(0x108, way, nso_asm.NOP)
            clear = next(i for i, x in enumerate(code) if x.mnemonic == 'clrex'); leave = code[clear + 1]
            self.assertEqual(leave.mnemonic, 'b')
            stub = [x for x in code if leave.operands[0].imm <= x.address < leave.operands[0].imm + 16]
            self.assertEqual([x.mnemonic for x in stub], ['str', 'ldp', 'b', 'nop']); self.assertEqual(stub[2].operands[0].imm, 0x118)

    def test_way_to_the_store_without_a_load_is_rejected_and_shown(self):
        error = self.entered(0x200, cbz(5, 0x200, 0x110))
        self.assertRegex(error, r'branch into window 200 \(from .*200 cbz w5, #0x110 into 100 ldaxrb w18, \[x1\]; .*110 stlxrb w2, w3, \[x1\]')

    def test_undecoded_gap_in_window_is_rejected(self):
        words = [LDAXRB, nso_asm.B(0x104, 0x10c), 0xffffffff, STLXRB,
                 cbz(2, 0x110, 0x100), 0xd65f03c0]
        run, _ = self.rewrite({0x100: words})
        self.assertNotEqual(run.returncode, 0)
        self.assertIn('noncontiguous window 100', run.stderr)

    def check_unconditional_branch(self, target):
        words = [LDAXRB, CLREX, nso_asm.B(0x1008, target), STLXRB, cbz(2, 0x1010, 0x1000)]
        seg = decode(words)
        site_window(self.rw, seg)
        copied = list(md.disasm(bytes(self.rw.patch), self.rw.patch_base))
        load = next(x for x in copied if x.mnemonic == 'ldaxrb')
        branch = next(x for x in copied if x.address == load.address + 8)
        self.assertEqual(branch.mnemonic, 'b')
        dest = branch.operands[0].imm
        if 0x1000 <= target < 0x1014:
            self.assertEqual(dest, load.address + target - 0x1000)
        else:
            stub = [x for x in copied if dest <= x.address < dest + 16]
            self.assertEqual([x.mnemonic for x in stub], ['str', 'ldp', 'b', 'nop'])
            self.assertEqual(stub[2].operands[0].imm, target)
        fallthrough = [x for x in copied if load.address + 20 <= x.address < load.address + 36]
        self.assertEqual([x.mnemonic for x in fallthrough], ['str', 'ldp', 'b', 'nop'])
        self.assertEqual(fallthrough[2].operands[0].imm, 0x1014)

    def test_unconditional_branch_to_internal_store(self):
        self.check_unconditional_branch(0x100c)

    def test_unconditional_branch_to_internal_head(self):
        self.check_unconditional_branch(0x1000)

    def test_unconditional_branch_to_outside(self):
        self.check_unconditional_branch(0x1020)

    def test_external_branch_with_live_reservation_is_rejected(self):
        seg = decode([LDAXRB, nso_asm.B(0x1004, 0x1020), STLXRB])
        with self.assertRaisesRegex(AssertionError, 'branch leaves window with live reservation'):
            site_window(self.rw, seg)

    def test_branch_skipping_clrex_is_rejected(self):
        seg = decode([LDAXRB, cbz(18, 0x1004, 0x100c), CLREX,
                      nso_asm.B(0x100c, 0x1020), STLXRB])
        with self.assertRaisesRegex(AssertionError, 'branch leaves window with live reservation'):
            site_window(self.rw, seg)

    def test_internal_branch_skipping_store_cannot_fall_out_live(self):
        seg = decode([LDAXRB, nso_asm.B(0x1004, 0x100c), STLXRB,
                      cbz(2, 0x100c, 0x1000)])
        with self.assertRaisesRegex(AssertionError, 'branch leaves window with live reservation'):
            site_window(self.rw, seg)

    def test_internal_branch_cannot_leave_conditionally_live(self):
        seg = decode([LDAXRB, nso_asm.B(0x1004, 0x1008),
                      cbz(18, 0x1008, 0x1020), STLXRB])
        with self.assertRaisesRegex(AssertionError, 'branch leaves window with live reservation'):
            site_window(self.rw, seg)

    def test_retry_copy_keeps_both_branches_in_copy(self):
        retry = decode([LDAXRB, cbz(18, 0x2004, 0x1010)], 0x2000)
        tail = decode([STLXRB, cbz(2, 0x1014, 0x2000)], 0x1010)
        site_retry_window(self.rw, [(retry, 0x2008), (tail, 0x1018)])
        copied = list(md.disasm(bytes(self.rw.patch), self.rw.patch_base))
        load = next(x for x in copied if x.mnemonic == 'ldaxrb')
        store = next(x for x in copied if x.mnemonic == 'stlxrb')
        branches = [x for x in copied if x.mnemonic == 'cbz']
        self.assertEqual([x.operands[-1].imm for x in branches], [store.address, load.address])
        fallthrough = [x for x in copied if load.address + 8 <= x.address < load.address + 24]
        self.assertEqual([x.mnemonic for x in fallthrough], ['str', 'ldp', 'b', 'nop'])
        self.assertEqual(fallthrough[2].operands[0].imm, 0x2008)


if __name__ == '__main__':
    unittest.main()
