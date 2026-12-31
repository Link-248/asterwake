"""Unreal's FMallocBinned3 found without a build ID (prepare/rewrite/ue_malloc.py) on synthetic images, no game files: the name, its getter, the vtable (in place or through
relative relocations), the constructor and its calls; a broken link changes nothing, with a [RED] reason once the name is there."""
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
from nso_asm import ADRP, ADDI, B, LDRX, MOVX, NOP, STRX
import ue_malloc
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

RET = 0xd65f03c0
STLRX = lambda rt, rn: 0xc89ffc00 | (rn << 5) | rt
MOVI_V0_0 = 0x6f00e400      # movi v0.2d, #0 (must not clobber x0)
FMOV_D0_XZR = 0x9e6703e0    # fmov d0, xzr   (must not clobber x0)
LDP_X20_X19_SP = 0xa9464ff4 # ldp x20, x19, [sp, #0x60] (epilogue restore kills x19)
CBZ_X1_FWD = lambda off: 0xb4000001 | (((off // 4) & 0x7ffff) << 5)
TEXT, RO, DATA, END = 0x8000, 0x8000, 0xa000, 0xc000
NAME, VT, STUB = 0x8100, 0xa110, 0x1500   # the string, the vtable's address point, a trivial slot
GETTER, DTOR0, DTOR1, CTOR, CALLER = 0x1000, 0x1100, 0x1200, 0x1300, 0x2000
PTR_BSS, FIXED_BSS, GOT_FIXED = 0xd670, 0xe2a8, 0xa500


def bl(frm, to): return B(frm, to) | 0x80000000
def put(img, at, *words): struct.pack_into('<' + 'I' * len(words), img, at, *words)
def store_vt(at, dst=0): return [ADRP(8, at, VT), ADDI(8, 8, VT & 0xfff), STRX(8, dst), RET]   # the vtable into [xDst]


def image(slot=19, calls=1, relocated=False, name=True, rtti_name=None, ctor_insns=None, extra_relas=()):
    img = bytearray(END)
    if name: img[NAME:NAME + 16] = 'Binned3'.encode('utf-16-le') + b'\0\0'
    put(img, GETTER, ADRP(0, GETTER, NAME), ADDI(0, 0, NAME & 0xfff), RET)
    for f in (DTOR0, DTOR1): put(img, f, *store_vt(f))
    put(img, CTOR, *(ctor_insns if ctor_insns is not None else store_vt(CTOR)))
    put(img, STUB, RET)
    for k in range(calls): put(img, CALLER + 8 * k, NOP, bl(CALLER + 8 * k + 4, CTOR))
    slots = [DTOR0, DTOR1] + [STUB] * (slot - 2) + [GETTER] + [STUB] * 3
    if not relocated and rtti_name is None and not extra_relas:
        for k, v in enumerate(slots): struct.pack_into('<Q', img, VT + 8 * k, v)
        return img
    # The vtable's words are 0 in place: R_AARCH64_RELATIVE relocations (RELA, in ro as the linker puts them) give them
    struct.pack_into('<I', img, 4, 0x20); img[0x20:0x24] = b'MOD0'; struct.pack_into('<i', img, 0x24, 0xb800 - 0x20)
    rela = 0x9000
    entries = [(VT + 8 * k, v) for k, v in enumerate(slots)]
    if rtti_name is not None:
        typeinfo, name_at = 0xa400, 0x8200
        img[name_at:name_at + len(rtti_name)] = rtti_name
        entries.extend([(VT - 8, typeinfo), (typeinfo + 8, name_at)])
    entries.extend(extra_relas)
    for k, (at, v) in enumerate(entries): struct.pack_into('<QQq', img, rela + 24 * k, at, 1027, v)
    for k, (tag, v) in enumerate(((7, rela), (8, 24 * len(entries)), (0, 0))): struct.pack_into('<qQ', img, 0xb800 + 16 * k, tag, v)
    return img


def find(img): return ue_malloc.find(bytes(img), TEXT, RO, DATA)


class FindTest(unittest.TestCase):
    @unittest.skipUnless(sys.platform == 'darwin' and shutil.which('clang'), 'Mac host compiler required')
    def test_install_fixup_extent(self):
        dm = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 't_uemalloc'
            subprocess.run([sys.executable, dm / 'prepare/survey/game.py', 'header', '040074A01BF12000',
                            Path(tmp) / 'game_profile.h'], check=True)
            subprocess.run(['clang', *INCLUDES, '-I' + tmp, dm / 'runtime/tests/t_uemalloc.c', '-o', exe], check=True)
            subprocess.run([exe], check=True)

    def test_found_in_place(self):
        call, vt, slot, ptr, fixed, why = find(image())
        self.assertEqual((call, vt, slot, ptr, fixed), ((CALLER + 4,), VT, 19, None, None), why)

    def test_complete_layout_fits(self):
        for slot, count in ((19, 21), (22, 26), (26, 32)):
            with self.subTest(slot=slot):
                img = image(slot=slot)[:VT + count * 8]
                self.assertEqual(find(img)[:3], ((CALLER + 4,), VT, slot))
                for end in (VT + (slot + 1) * 8, len(img) - 1):
                    self.assertEqual(find(img[:end])[:3], (None, None, None))

    def test_found_through_relocations(self):
        call, vt, slot, ptr, fixed, why = find(image(slot=26, relocated=True))
        self.assertEqual((call, vt, slot, ptr, fixed), ((CALLER + 4,), VT, 26, None, None), why)

    def test_primary_vtable_with_rtti(self):
        calls, vt, slot, ptr, fixed, why = find(image(slot=26, rtti_name=b'14FMallocBinned3\0'))
        self.assertEqual((calls, vt, slot, ptr, fixed), ((CALLER + 4,), VT, 26, None, None), why)

    def test_rtti_requires_exact_type_and_known_slot(self):
        for slot, rtti_name in ((26, b'14FMallocBinned3Extra\0'), (25, b'14FMallocBinned3\0')):
            with self.subTest(slot=slot, rtti_name=rtti_name):
                self.assertEqual(find(image(slot=slot, rtti_name=rtti_name))[:3], (None, None, None))

    def test_rtti_requires_one_constructor(self):
        img = image(slot=26, rtti_name=b'14FMallocBinned3\0')
        put(img, 0x1600, *store_vt(0x1600))
        put(img, CALLER + 12, bl(CALLER + 12, 0x1600))
        calls, _, _, _, _, why = find(img)
        self.assertIsNone(calls)
        self.assertIn('2 constructors', why)

    def test_no_name_is_not_red(self):
        call, _, _, _, _, why = find(image(name=False))
        self.assertIsNone(call)
        self.assertFalse(why.startswith('[RED] '), why)

    def test_unknown_layout_is_red(self):
        call, _, _, _, _, why = find(image(slot=20))
        self.assertIsNone(call)
        self.assertTrue(why.startswith('[RED] ') and 'slot 20' in why, why)

    def test_every_call_is_cut(self):   # DRAGON BALL Sparking! ZERO: one lazy construction inlined twice
        call, vt, slot, _, _, why = find(image(calls=2))
        self.assertEqual((call, vt, slot), ((CALLER + 4, CALLER + 12), VT, 19), why)

    def test_a_jump_to_the_constructor_is_red(self):   # a tail call: a nop there would fall through
        img = image(); put(img, CALLER + 16, B(CALLER + 16, CTOR))
        call, _, _, _, _, why = find(img)
        self.assertIsNone(call)
        self.assertTrue(why.startswith('[RED] ') and '1 calls and 1 jumps' in why, why)

    def test_fixed_malloc_ptrs_ue56_got(self):
        # UE 5.6 shape: SIMD/FP zeroing before mov x19, x0, a helper call across which x19 survives,
        # then *PTR_BSS = x19 and *(*GOT_FIXED) = &PTR_BSS before epilogue restore and ret.
        p = CTOR
        body = [
            MOVI_V0_0, FMOV_D0_XZR, MOVX(19, 0),
            ADRP(8, p + 12, VT), ADDI(8, 8, VT & 0xfff), STRX(8, 19),
            bl(p + 24, STUB),
            ADRP(8, p + 28, PTR_BSS), ADRP(9, p + 32, GOT_FIXED),
            STRX(19, 8, (PTR_BSS & 0xfff) // 8),
            ADRP(8, p + 40, PTR_BSS), ADDI(8, 8, PTR_BSS & 0xfff),
            LDRX(9, 9, (GOT_FIXED & 0xfff) // 8),
            STRX(8, 9),
            LDP_X20_X19_SP, RET,
        ]
        img = image(slot=26, relocated=True, ctor_insns=body, extra_relas=[(GOT_FIXED, FIXED_BSS)])
        call, vt, slot, ptr, fixed, why = find(img)
        self.assertEqual((call, vt, slot, ptr, fixed), ((CALLER + 4,), VT, 26, PTR_BSS, FIXED_BSS), why)

    def test_fixed_malloc_ptrs_direct_and_reordered(self):
        # Direct PC-relative fixed store emitted before the `this` store, after an early return branch.
        p = CTOR
        body = [
            MOVX(19, 0),
            ADRP(8, p + 4, VT), ADDI(8, 8, VT & 0xfff), STRX(8, 19),
            CBZ_X1_FWD(8), RET,
            ADRP(8, p + 24, PTR_BSS), ADDI(8, 8, PTR_BSS & 0xfff),
            ADRP(9, p + 32, FIXED_BSS), STRX(8, 9, (FIXED_BSS & 0xfff) // 8),
            STRX(19, 8),
            RET,
        ]
        img = image(slot=26, ctor_insns=body)
        call, vt, slot, ptr, fixed, why = find(img)
        self.assertEqual((call, vt, slot, ptr, fixed), ((CALLER + 4,), VT, 26, PTR_BSS, FIXED_BSS), why)

    def test_fixed_malloc_ptr_only_stlr(self):
        p = CTOR
        body = [
            ADRP(8, p, VT), ADDI(8, 8, VT & 0xfff), STRX(8, 0),
            ADRP(8, p + 12, PTR_BSS), ADDI(8, 8, PTR_BSS & 0xfff), STLRX(0, 8),
            RET,
        ]
        img = image(slot=26, ctor_insns=body)
        call, vt, slot, ptr, fixed, why = find(img)
        self.assertEqual((call, vt, slot, ptr, fixed), ((CALLER + 4,), VT, 26, PTR_BSS, None), why)

    def test_ambiguous_ptr_stores_still_cut_the_constructor(self):
        p = CTOR
        body = [
            ADRP(8, p, VT), ADDI(8, 8, VT & 0xfff), STRX(8, 0),
            ADRP(8, p + 12, PTR_BSS), STRX(0, 8, (PTR_BSS & 0xfff) // 8),
            STRX(0, 8, ((PTR_BSS + 8) & 0xfff) // 8),
            RET,
        ]
        img = image(slot=26, ctor_insns=body)
        call, vt, slot, ptr, fixed, why = find(img)
        self.assertEqual((call, vt, slot, ptr, fixed), ((CALLER + 4,), VT, 26, None, None), why)
        self.assertIn('2 globals', why)

    def test_epilogue_restore_kills_this(self):
        # Storing x19 after ldp x20, x19, [sp, ...] must not be mistaken for storing `this`.
        p = CTOR
        body = [
            MOVX(19, 0),
            ADRP(8, p + 4, VT), ADDI(8, 8, VT & 0xfff), STRX(8, 19),
            LDP_X20_X19_SP,
            ADRP(8, p + 20, PTR_BSS), STRX(19, 8, (PTR_BSS & 0xfff) // 8),
            RET,
        ]
        img = image(slot=26, ctor_insns=body)
        call, vt, slot, ptr, fixed, why = find(img)
        self.assertEqual((call, vt, slot, ptr, fixed), ((CALLER + 4,), VT, 26, None, None), why)


if __name__ == '__main__':
    unittest.main()
