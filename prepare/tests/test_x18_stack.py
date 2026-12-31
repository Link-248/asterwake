"""An x18 stub must preserve the other registers and the guest stack access."""
import unittest

from prepare.tests import test_x18_sysreg as slots
from nso_asm import LDP, LDP_POST, LDUR, STP, STP_PRE, STUR
from rewrite_x18 import site_plain


def accesses(code):
    """Effective addresses from the original sp, including writeback."""
    sp, seen, spill_depth = 0, [], None
    for ins in code:
        op = ins.operands
        if ins.mnemonic in ('add', 'sub') and ins.op_str.startswith('sp, sp,'):
            sp += op[-1].imm * (1 if ins.mnemonic == 'add' else -1)
        if '[sp' not in ins.op_str:
            continue
        mem = op[2 if ins.mnemonic in ('ldp', 'stp', 'ldpsw') else 1].mem
        seen.append(({'ldur': 'ldr', 'stur': 'str'}.get(ins.mnemonic, ins.mnemonic), sp + mem.disp))
        if ins.writeback:
            sp += mem.disp if '!' in ins.op_str else op[-1].imm
        if len(seen) == 1:
            spill_depth = sp - seen[0][1]
    return seen, sp, spill_depth


class StackWriteback(unittest.TestCase):
    def check_access(self, word, guest, offset, delta, width=16):
        for target in ('android', 'apple'):
            with self.subTest(target=target, instruction=hex(word)):
                rw = slots.emitter()
                rw.target = target
                site_plain(rw, rw.dis(word, slots.SITE))
                code = list(rw.md.disasm(bytes(rw.patch), slots.PATCH_BASE))
                self.assertLessEqual(len(code), 11 if target == 'android' else 10)
                self.assertNotRegex(' '.join(i.op_str for i in code), r'\b[xw]18\b')
                self.assertEqual((code[-1].mnemonic, code[-1].operands[0].imm), ('b', slots.SITE + 4))
                (save, access, restore), sp, depth = accesses(code)
                self.assertEqual(sp, delta)
                self.assertEqual(access, (guest, offset))
                self.assertEqual(restore, ('ldp', save[1]))
                self.assertEqual(save[0], 'stp')
                self.assertTrue(save[1] + 16 <= offset or offset + width <= save[1])
                # The context scan begins 32 bytes below the current sp.
                self.assertLessEqual(depth, 32)

    def test_negative_offset(self):
        for off in (-32, -24, -16, -8):
            self.check_access(LDP(19, 18, 31, off), 'ldp', off, 0)
            self.check_access(STP(18, 19, 31, off), 'stp', off, 0)
        for off in (-24, -23, -17, -16, -8, -1):
            self.check_access(LDUR(18, 31, off), 'ldr', off, 0, 8)
            self.check_access(STUR(18, 31, off), 'str', off, 0, 8)
        self.check_access(STP_PRE(18, 19, 31, -24), 'stp', -24, -24)

    def test_pop(self):
        for size in (16, 400, 416, 496, 504):
            self.check_access(LDP_POST(18, 19, 31, size), 'ldp', 0, size)

    def test_push(self):
        for size in (16, 96, 112, 512):
            self.check_access(STP_PRE(19, 18, 31, -size), 'stp', -size, -size)

    def test_single(self):
        self.check_access(0xF81F0FF2, 'str', -16, -16)  # str x18, [sp, #-16]!
        self.check_access(0xB84047F2, 'ldr', 0, 4)      # ldr w18, [sp], #4
        self.check_access(0xF81007F2, 'str', 0, -256)   # str x18, [sp], #-256

    def test_authenticated_load_keeps_its_writeback(self):
        for word in (0xF8A34FF2, 0xF8600FF2, 0xF87FFFF2):  # +416, -4096, -8
            rw = slots.emitter()
            orig = rw.dis(word, slots.SITE)
            site_plain(rw, orig)
            code = list(rw.md.disasm(bytes(rw.patch), slots.PATCH_BASE))
            save, load, adjust, restore = code[0], code[-5], code[-3], code[-2]
            self.assertEqual(int.from_bytes(load.bytes, 'little'), word & ~31)   # x0 stands in for x18
            delta = orig.operands[-1].mem.disp
            self.assertEqual(adjust.op_str.split(', ')[:2], ['x1', 'sp'])
            change = adjust.operands[2].imm << adjust.operands[2].shift.value
            self.assertEqual(delta + (-change if adjust.mnemonic == 'sub' else change), 0)
            self.assertEqual(restore.op_str.split('[')[1].split(',')[0], 'x1')
            self.assertEqual(restore.operands[2].mem.disp, save.operands[2].mem.disp)
            self.assertFalse(save.operands[2].mem.disp <= delta < save.operands[2].mem.disp + 16)
