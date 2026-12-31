"""Adjacent code pairs with an aligned or unaligned control section."""
import unittest
from unittest import mock

from prepare.tests.test_split_generic import nvn2
from prepare.tests.test_split_targeted import ps, vs
import shader_exefs


class AdjacentRawSplit(unittest.TestCase):
    def test_code_before_control_without_address_evidence(self):
        ctl, code = vs(1)
        for start in (0x20, 0x21):
            with self.subTest(start=start):
                data = bytes(start) + code + ctl
                expected = [(f'main#RAW@{start + len(code):#x}', 'vs', ctl, code)]
                self.assertEqual(shader_exefs.raw_shaders(data, 'main', set()), expected)

    def test_two_neighbors_are_ambiguous(self):
        ctl, code = vs(1)
        _, other = ps(2)
        data = bytes(0x21) + code + ctl + bytes(15) + other
        self.assertEqual(shader_exefs.raw_shaders(data, 'main', set()), [])

    def test_switch_2_programs_at_any_offset(self):
        # Red Dead Redemption's main: each control section right behind its code area, most at odd offsets, no pointer to either
        a, b = nvn2('vs', 11), nvn2('ps', 12)
        data = bytes(0x21) + a[1] + a[0] + bytes(5) + b[1] + b[0] + bytes(0x40)
        with mock.patch.dict('os.environ', {'DM_SPLIT_NVN': '2'}):
            got = shader_exefs.raw_shaders(data, 'main', set())
            self.assertEqual([p[1:] for p in got], [('vs', *a), ('ps', *b)])
            self.assertEqual(shader_exefs.raw_shaders(data, 'main', {a[0], b[0]}), [])   # taken by another reader of main

    def test_both_generations_in_one_program(self):
        ctl, code = vs(1); two = nvn2('ps', 12)
        with mock.patch.dict('os.environ', {'DM_SPLIT_NVN': ''}):
            got = shader_exefs.raw_shaders(bytes(0x20) + code + ctl + bytes(0x100) + two[1] + two[0], 'main', set())
        self.assertCountEqual([p[1:] for p in got], [('vs', ctl, code), ('ps', *two)])


if __name__ == '__main__':
    unittest.main()
