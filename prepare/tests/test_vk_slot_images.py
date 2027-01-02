"""Images whose handle a compute shader loads through the address of a uniform slot in c[0] (Unreal Engine 4.27 on the Switch 2): named by that slot's word, for every surface instruction."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import dmsh_abi as abi
import dmsh_ampere
import shader_job
from spv_module import Module
from test_dmsh_indexed_interp import ampere_inst as inst
import test_dmsh_maxwell_run as run
from vk_layout import classify

XLATE = os.environ.get('DMSH_TEST_XLATE')
EXIT = inst(0x94d, fields=((87, 3, 7),))
SLOT = 1
ENTRY = inst(0xab9, 4, fields=((38, 16, 0x10 + 0x10 * SLOT), (73, 3, 5)))   # ULDC.64 UR4, c[0][the slot's entry]
COMPARE = inst(0x80c, 0, 20, ((32, 32, 5), (68, 3, 7), (76, 3, 1), (84, 3, 7), (87, 3, 7)))
TEST = inst(0x919, 20, fields=((72, 8, 0x21),)) + COMPARE   # P0 = a comparison with the group's number


def load(offset, size=4, always=7, rd=12): return inst(0x981, rd, fields=((32, 6, 4), (40, 24, offset), (64, 3, 7 - always), (72, 1, 1), (73, 3, size), (91, 1, 1)))   # LDG R12, [UR4 + offset]
def load_past_constant(offset): return inst(0xa02, 6, 0, ((38, 16, 0), (54, 5, 1), (72, 4, 15))) + inst(0x981, 12, 6, ((32, 6, 4), (40, 24, offset), (72, 1, 1), (73, 3, 4), (91, 1, 1)))   # R6 = c[1][0]; LDG R12, [R6 + UR4 + offset]
def direct(rd, offset=0x20, bank=3 + SLOT): return inst(0xa02, rd, 0, ((38, 16, offset), (54, 5, bank), (72, 4, 15)))   # MOV rd, c[bank][offset]
def select(a, b): return inst(0x207, 12, a, ((32, 8, b), (87, 3, 0)))   # SEL R12, Ra, Rb, P0
def entry(register, word): return inst(0xa02, register, 0, ((38, 16, 0x10 + 0x10 * SLOT + 4 * word), (72, 4, 15)))   # a register = the slot's entry in c[0]
def spill(op, register, place, base=255): return inst(op, 255, base, ((32, 8, register), (40, 24, place), (73, 3, 4)))   # STL / STS [base + place], register
def reload(op, register, place, base=255): return inst(op, register, base, ((40, 24, place), (73, 3, 4)))   # LDL / LDS
def spilled_address(put, get, between=b''):
    """R12 = the word at + 0x20 of the slot's address, which was parked in a place other values use before and after"""
    park = entry(6, 0) + entry(7, 1) + spill(put, 2, 0) + reload(get, 8, 0) + spill(put, 6, 0) + spill(put, 7, 4) + between
    return park + reload(get, 6, 0) + reload(get, 7, 4) + spill(put, 3, 0) + inst(0x381, 12, 6, ((40, 24, 0x20), (72, 1, 1), (73, 3, 4)))
def under_guard(code): return (int.from_bytes(code, 'little') & ~(7 << 12)).to_bytes(16, 'little')   # @P0
def store(dim, register=12): return inst(0x99c, 0, 2, ((32, 8, 4), (64, 8, register), (61, 3, dim), (72, 4, 15), (81, 3, 7)))
def atomic(dim, result=8): return inst(0x394, result, 2, ((32, 8, 4), (64, 8, 12), (61, 3, dim), (81, 3, 7)))


def image_program(code):
    constants = struct.pack('<2I', 0x40, 0)   # c[1]
    ctl = bytearray(0xd8)
    struct.pack_into('<II', ctl, 0, dmsh_ampere.CTL_MAGIC, dmsh_ampere.CTL_VERSION)
    struct.pack_into('<I', ctl, 0x38, len(code))
    struct.pack_into('<II', ctl, 0x40, len(code), len(code) + len(constants))
    ctl[0xb1], ctl[0xba] = 2, 0x30   # two uniform slots
    return bytes(0x38) + code + constants + ctl


@unittest.skipUnless(XLATE, 'set DMSH_TEST_XLATE')
class SlotImages(unittest.TestCase):
    def images(self, body):
        """(kind, uniform slot, byte offset, atomic or not) of the shader's images"""
        rec = image_program(ENTRY + body + EXIT)
        with tempfile.TemporaryDirectory() as work:
            job, _ = shader_job.job_for('k', 'cs', rec, work, {})
            job.update(ssbo_align=64, local=[8, 8, 1], shared=64)
            (Path(work) / 'job.json').write_text(json.dumps([job]))
            run = subprocess.run([XLATE, f'{work}/job.json', work], capture_output=True, text=True)
            self.assertTrue((Path(work) / 'k.spv').is_file(), run.stdout + run.stderr)
            m = Module((Path(work) / 'k.spv').read_bytes())
        binds = [classify('cs', r, {'sbufs': []}, m) for r in m.resources() if '_i' in r['name'][:4]]
        return [(e['kind'], e['reg'], e['off']) for e in binds]

    def test_forms(self):
        forms = {'store': load(0x20) + store(3), 'first word': load(0) + store(3), 'volume': load(0x20) + store(5), 'buffer': load(0x20) + store(1),
                 'second word of a pair': load(0x20, 5) + store(3, 13), 'atomic': load(0x20) + atomic(3), 'atomic on a buffer': load(0x20) + atomic(1),
                 'atomic without a result': load(0x20) + atomic(3, 255), 'loaded under a guard': TEST + load(0x20, always=0) + atomic(3)}
        forms['the offset in the shader\'s own constants'] = load_past_constant(-0x20 & 0xffffff) + atomic(3)
        forms['the address parked in local memory'] = spilled_address(0x387, 0x983) + atomic(3)
        forms['the address parked in shared memory'] = spilled_address(0x388, 0x984) + atomic(3)
        for name, body in forms.items():
            with self.subTest(name):
                offset = {'first word': 0, 'second word of a pair': 0x24}.get(name, 0x20)
                self.assertEqual(self.images(body), [(abi.KIND_IMG_UBO, SLOT, offset)])

    def test_one_word_through_spills_and_choices(self):
        for put, get in ((0x387, 0x983), (0x388, 0x984)):
            parked = direct(6) + spill(put, 6, 16) + reload(get, 12, 16)
            for op in (store(3), atomic(3)):
                with self.subTest(put=put, op=op[:2]):
                    self.assertEqual(self.images(parked + op), [(abi.KIND_IMG_UBO, SLOT, 0x20)])
            table = direct(6, 0x128, 2) + spill(put, 6, 16) + reload(get, 12, 16)
            with self.subTest(table=put):
                self.assertEqual(self.images(table + atomic(3)), [(abi.KIND_IMG, 1, 0)])
        # One address, spelled three ways. c[1][0] - 0x20 is 0x20.
        for choice in (load(0x20) + direct(6) + select(12, 6), load(0x20) + under_guard(direct(12)),
                       load(0x20, rd=10) + load_past_constant(-0x20 & 0xffffff) + select(10, 12)):
            with self.subTest(size=len(choice)):
                self.assertEqual(self.images(TEST + choice + atomic(3)), [(abi.KIND_IMG_UBO, SLOT, 0x20)])

    @unittest.skipUnless(run.fixture.VAL and run.fixture.DIS, 'needs SPIR-V Tools')
    def test_maxwell_spilled_image_atomic(self):
        surface = run.Surfaces()
        programs = []
        for put, get in ((0xef50, 0xef40), (0xef58, 0xef48)):
            park = [run.word(op, 12, 255, (20, 24, 16), (48, 3, 4)) for op in (put, get)]
            programs.append(surface.program(park + [surface.atomic(3, 0, 0, False)]))
        modules, _ = run.translate(programs, img={'0': dict(fmt='R32Uint')})
        for mod, _ in modules:
            env = run.Env(mod, run.c3([11, 12, 0, 0, 7]))
            env.texels = {(11, 12): [3]}
            for _ in run.ImageLane(env, 0).run(): pass
            self.assertEqual(env.texels, {(11, 12): [10]})
            self.assertEqual({path[0]: v for (_, path), v in env.shared.items()}[run.SINK], 3)

    def test_both_images_get_bindings(self):
        choice = TEST + direct(6) + direct(8, 0x28) + select(6, 8)
        branch = TEST + load(0x20) + under_guard(load(0x28))
        for setup in (choice, branch):
            with self.subTest(size=len(setup)):
                self.assertCountEqual(self.images(setup + store(3)), [(abi.KIND_IMG_UBO, SLOT, off) for off in (0x20, 0x28)])

    def test_a_guarded_handle_in_a_register_that_held_a_computed_value(self):
        # R12 = R20 * 8; @P0 R12 = the handle; @P0 the access: one of the 32 stores of Unreal's GPU sort. It was removed
        computed = TEST + inst(0x824, 12, 20, ((32, 32, 8), (64, 8, 255), (81, 3, 7)))
        for handle in (load(0x20), direct(12)):
            for op in (store(1), store(3), atomic(3)):
                with self.subTest(op=op[:2], handle=handle[:2]):
                    self.assertEqual(self.images(computed + under_guard(handle) + under_guard(op)), [(abi.KIND_IMG_UBO, SLOT, 0x20)])

    def test_unknown_alternatives_are_not_folded(self):
        for other in (255, 20):
            choice = TEST + direct(6) + select(6, other)
            self.assertNotIn(abi.KIND_IMG_UBO, [k for k, _, _ in self.images(choice + store(3))])

    def test_a_parked_address_that_may_be_overwritten_is_not_guessed(self):
        overwrite = TEST + under_guard(spill(0x387, 20, 0))
        self.assertNotIn(abi.KIND_IMG_UBO, [k for k, _, _ in self.images(spilled_address(0x387, 0x983, overwrite) + store(3))])

    def test_writes_that_alias_a_parked_address(self):
        # Park slot 1 at bytes 0..7. A write indexed by the group number can replace its low word with slot 0's.
        other = inst(0xa02, 10, 0, ((38, 16, 0x10), (72, 4, 15)))
        index = TEST + inst(0x824, 21, 20, ((32, 32, 8), (64, 8, 255), (81, 3, 7)))
        for put, get in ((0x387, 0x983), (0x388, 0x984)):
            indexed = index + spill(put, 10, 0, 21)
            for size, overwrite in [('word', indexed), ('byte', inst(put, 255, 255, ((32, 8, 10), (73, 3, 0)))),
                                    ('half', inst(put, 255, 255, ((32, 8, 10), (40, 24, 2), (73, 3, 2))))]:
                with self.subTest(put=put, size=size):
                    body = spilled_address(put, get, other + overwrite) + store(3)
                    self.assertNotIn((abi.KIND_IMG_UBO, SLOT, 0x20), self.images(body))
            away = inst(put, 255, 255, ((32, 8, 10), (40, 24, 8), (73, 3, 2)))
            self.assertEqual(self.images(spilled_address(put, get, other + away) + store(3)), [(abi.KIND_IMG_UBO, SLOT, 0x20)])
            # R21 and R21 + 4 cannot alias even though neither address is constant.
            pair = index + entry(6, 0) + entry(7, 1) + spill(put, 6, 0, 21) + spill(put, 7, 4, 21)
            pair += reload(get, 6, 0, 21) + reload(get, 7, 4, 21) + inst(0x381, 12, 6, ((40, 24, 0x20), (72, 1, 1), (73, 3, 4)))
            self.assertEqual(self.images(pair + atomic(3)), [(abi.KIND_IMG_UBO, SLOT, 0x20)])


class ChoiceLane(run.ImageLane):
    """Each descriptor has distinct storage. Record even a read of the wrong image."""
    def exec(self, op, a):
        if op in ('OpImageWrite', 'OpImageRead', 'OpImageTexelPointer'):
            if op == 'OpImageTexelPointer':
                vid = self.v(a[1]).key
            else:
                vid = self.v(a[0] if op == 'OpImageWrite' else a[1])[1]
            slot = int(self.mod.names[vid].split('_cb')[1].split('_')[0])
            self.env.accesses.append(slot)
            self.env.texels = self.env.images[slot]
        return super().exec(op, a)


@unittest.skipUnless(XLATE and run.fixture.VAL and run.fixture.DIS, 'needs the translator and SPIR-V Tools')
class Choices(unittest.TestCase):
    def test_exactly_one_image(self):
        # P0 depends on c3[0]. The alternatives are distinct handles at c4[0x20] and c5[0x28].
        setup = b''.join(direct(i + 2, 4 * (i + 1), 3) for i in range(6)) + direct(20, 0, 3) + COMPARE
        pick = direct(10) + direct(11, 0x28, 5) + select(10, 11)
        branch = direct(12, 0x28, 5) + under_guard(direct(12))
        read = inst(0x998, 8, 2, ((64, 8, 12), (61, 3, 3), (72, 4, 15), (81, 3, 7)))
        cases = [('store', pick + store(3), 0), ('load', branch + read, 4), ('atomic', pick + atomic(3), 1),
                 ('reduce', branch + atomic(3, 255), 0)]
        for put, get in ((0x387, 0x983), (0x388, 0x984)):
            cases.append(('atomic', pick + spill(put, 12, 16) + reload(get, 12, 16) + atomic(3), 1))
        programs = [setup + code + b''.join(spill(0x388, 8 + i, 4 * (run.SINK + i)) for i in range(n)) + EXIT for _, code, n in cases]
        modules, _ = run.translate(programs, arch='sm86')
        for (op, code, n), (mod, _) in zip(cases, modules):
            for test, chosen in ((1, 4), (8, 5)):
                with self.subTest(op=op, chosen=chosen, size=len(code)):
                    data = [7, 9, 10, 11]
                    env = run.Env(mod, run.c3([test, 11, 12, *data]) | {('c4', 8): 31, ('c5', 10): 92})
                    before = {4: [3, 4, 5, 6], 5: [70, 71, 72, 73]}
                    env.images = {k: {(11, 12): list(v)} for k, v in before.items()}
                    env.texels, env.accesses = {}, []
                    for _ in ChoiceLane(env, 0).run(): pass
                    self.assertEqual(env.accesses, [chosen])
                    shared = {path[0]: v for (_, path), v in env.shared.items()}
                    self.assertEqual([shared[run.SINK + i] for i in range(n)], before[chosen][:n])
                    if op != 'load':
                        before[chosen] = data if op == 'store' else [before[chosen][0] + data[0]]
                    self.assertEqual(env.images, {k: {(11, 12): v} for k, v in before.items()})


if __name__ == '__main__': unittest.main()
