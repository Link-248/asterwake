"""A resource header separates a nested stream from the start of its parent."""
import unittest
import zlib

import split_samples as g
from split_samples import program, scan, words
from shader_generic import gen_sign


def resource(data, stored=False):
    block = data if stored else zlib.compress(data)
    return b'RSC0' + words(len(block), len(data), int(not stored)) + bytes(16) + block


class Resource(unittest.TestCase):
    def test_nested(self):
        stages = g.nvn1('vs', 80), g.nvn1('ps', 81)
        keys = [g.shader_program.skey(*s) for s in stages]
        for stored in (True, False):
            data = zlib.compress(resource(b'none')) + zlib.compress(resource(program(stages), stored))
            with self.subTest(stored=stored):
                self.assertEqual(scan(data), (dict(zip(keys, stages)), {tuple(keys)}, {}, ''))

    def test_skip_false_markers(self):
        for bad in [b'RSC0', b'RSC0' + bytes(40), b'RSC0' + words(10, 15, 1) + bytes(26)]:
            self.assertFalse(gen_sign(bad))


if __name__ == '__main__':
    unittest.main()
