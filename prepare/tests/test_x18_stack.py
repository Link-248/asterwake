"""Stack writeback in an x18 stub must preserve the other registers and the guest memory access."""
import unittest

from prepare.tests import test_x18_sysreg as slots
from nso_asm import LDP_POST, STP_PRE
from rewrite_x18 import site_plain


def accesses(code):
    """Effective addresses from the original sp, including writeback."""
    sp, seen = 0, []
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
    return seen, sp


class StackWriteback(unittest.TestCase):
    def check_access(self, word, guest, offset, delta):
        for target in ('android', 'apple'):
            with self.subTest(target=target, instruction=hex(word)):
                rw = slots.emitter()
                rw.target = target
                site_plain(rw, rw.dis(word, slots.SITE))
                code = list(rw.md.disasm(bytes(rw.patch), slots.PATCH_BASE))
                self.assertLessEqual(len(code), 11 if target == 'android' else 10)
                self.assertFalse(any('x18' in i.op_str or 'w18' in i.op_str for i in code))
                self.assertEqual((code[-1].mnemonic, code[-1].operands[0].imm), ('b', slots.SITE + 4))
                (save, access, restore), sp = accesses(code)
                self.assertEqual(sp, delta)
                self.assertEqual(access, (guest, offset))
                self.assertEqual(restore, ('ldp', save[1]))
                self.assertEqual(save[0], 'stp')
                self.assertTrue(save[1] + 16 <= offset or offset + 16 <= save[1])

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
