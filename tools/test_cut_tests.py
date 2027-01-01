"""python3 tools/test_cut_tests.py: a test that cuts a function out of a source file is found, one that includes a file is not"""
import unittest
import cut_tests


class CutTests(unittest.TestCase):
    def test_signs(self):
        for text in ("from tools.parts import take", "i = text.index('static int f(')", "text.index('\\n}', i)", "return text[text.index(start):]"):
            self.assertTrue(cut_tests.CUT.search(text), text)
        for text in ('#include "vulkan/vka_bind.h"', "names.index('draw')", "out.index('end of list')"):
            self.assertFalse(cut_tests.CUT.search(text), text)


if __name__ == '__main__': unittest.main()
