"""The stack-free CSEL rewrite must preserve the selected value, flags and guest stack."""
import struct
import unittest

from prepare.tests import test_x18_sysreg as slots
import nso_asm
from rewrite_x18 import select_x18, select_scratch, site_select

SITE = slots.SITE
PATCH = slots.PATCH_BASE
KEY = slots.KEY_PAGE
TSD = slots.TSD
K18 = slots.SLOT['K18']

rw = slots.emitter()


def select(rd, rn, rm, wide):
    # csel Rd,Rn,Rm,gt
    return 0x1A80C000 | (wide << 31) | (rm << 16) | (rn << 5) | rd


class ScratchProof(unittest.TestCase):
    def scratch(self, code):
        start = SITE + 4
        ins = {start + 4 * n: rw.dis(word, start + 4 * n) for n, word in enumerate(code)}
        return select_scratch(SITE, ins, start + len(code) * 4, 11)

    def test_write_on_both_paths(self):
        branch = nso_asm.BEQ(SITE + 4, SITE + 16)
        escape = nso_asm.B(SITE + 12, SITE + 0x100)
        kill = nso_asm.MOVX(9, 0)
        self.assertEqual(self.scratch([branch, kill, escape, kill]), 9)
        self.assertIsNone(self.scratch([branch, kill, escape, nso_asm.ADDI(9, 9, 1)]))

    def test_load_address_is_read_before_overwrite(self):
        self.assertIsNone(self.scratch([nso_asm.LDRX(9, 9)]))

    def test_call_may_read_any_unproven_register(self):
        self.assertIsNone(self.scratch([nso_asm.BL(SITE + 4, SITE + 0x100), 0xD65F03C0]))


@unittest.skipIf(slots.uc is None, 'optional ARM64 execution dependency: unicorn')
class Run(unittest.TestCase):
    def test_select_with_unmapped_stack(self):
        for target in ('apple', 'android'):
            rw.target = target
            try: self.run_target(target)
            finally: rw.target = 'apple'

    def run_target(self, target):
        uc, arm = slots.uc, slots.arm
        for wide in (False, True):
            for rn, rm in ((11, 18), (18, 12), (18, 31)):
                for gt, nzcv in ((True, 0), (False, 1 << 30)):
                    with self.subTest(target=target, wide=wide, rn=rn, rm=rm, gt=gt):
                        word = select(11, rn, rm, wide)
                        ins = rw.dis(word, SITE)
                        rw.patch.clear()
                        rw.fix.clear()
                        site_select(rw, ins, select_x18(ins), 9)
                        mu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
                        for base in (0, PATCH, KEY, TSD): mu.mem_map(base, 0x10000)
                        mu.mem_write(PATCH, bytes(rw.patch))
                        mu.mem_write(KEY, struct.pack('<Q', K18))
                        value18 = 0xF00D00005678ABCD
                        mu.mem_write(TSD + K18, struct.pack('<Q', value18))
                        if target == 'android':  # tpidr_el0 points at a block whose +0x10 word is the slot base; tpidrro_el0 stays 0
                            mu.mem_write(TSD + 0x8000 + 0x10, struct.pack('<Q', TSD))
                            mu.reg_write(arm.UC_ARM64_REG_TPIDR_EL0, TSD + 0x8000)
                        else:
                            mu.reg_write(arm.UC_ARM64_REG_TPIDRRO_EL0, TSD)
                        mu.reg_write(arm.UC_ARM64_REG_SP, 0x10000000)
                        mu.reg_write(arm.UC_ARM64_REG_NZCV, nzcv)
                        values = {9: 9, 11: 0xBAAC000012345678, 12: 0xCDEF0000CAFE0123, 18: 0xDEAD}
                        for reg, value in values.items(): mu.reg_write(arm.UC_ARM64_REG_X0 + reg, value)
                        mu.emu_start(PATCH, SITE + 4)
                        chosen = rn if gt else rm
                        expected = value18 if chosen == 18 else values.get(chosen, 0)
                        self.assertEqual(mu.reg_read(arm.UC_ARM64_REG_X11), expected if wide else expected & 0xFFFFFFFF)
                        self.assertEqual(mu.reg_read(arm.UC_ARM64_REG_SP), 0x10000000)
                        self.assertEqual(mu.reg_read(arm.UC_ARM64_REG_NZCV), nzcv)
                        self.assertEqual(mu.reg_read(arm.UC_ARM64_REG_X18), values[18])
                        self.assertEqual(mu.mem_read(TSD + K18, 8), struct.pack('<Q', value18))
                        if chosen != 18: self.assertEqual(mu.reg_read(arm.UC_ARM64_REG_X9), values[9])


if __name__ == '__main__':
    unittest.main()
