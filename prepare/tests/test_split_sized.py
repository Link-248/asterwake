"""Two lengths around a single NVN control section."""
import unittest
import zlib

import split_samples as g
from split_samples import scan, words


def sized(stage):
    ctl, code = stage
    return words(len(ctl)) + ctl + words(len(code)) + code


class Lengths(unittest.TestCase):
    def setUp(self):
        self.stage = g.nvn1('ps', 42)
        self.data = sized(self.stage)

    def exact(self, data, stage, path='objects.bin'):
        key = g.shader_program.skey(*stage)
        self.assertEqual(scan(data, rel=path), ({key: stage}, set(), {}, ''))

    def test_whole_program(self):
        for kind in ('vs', 'ps', 'gs', 'cs'):
            with self.subTest(kind=kind):
                stage = g.nvn1(kind, 12, n=0x200)
                self.exact(sized(stage), stage, 'shader.ncso')
                self.exact(sized(stage), stage)
                self.exact(zlib.compress(sized(stage)), stage)
        self.assertEqual(scan(self.data, '2'), ({}, set(), {}, ''))

    def test_declared_control_suffix(self):
        for extra in (4, 24):
            stage = g.nvn1('vs', 17, extra=extra)
            self.exact(sized(stage), stage)

    def test_invalid(self):
        ctl, code = self.stage
        at = len(ctl) + 4
        for bad in (self.data[:-1], self.data + b'\0', self.data[:at], self.data[:at + 2],
                    words(0xffffffff) + self.data[4:], words(len(ctl) - 4) + self.data[4:],
                    self.data[:at] + words(0xffffffff) + code, self.data[:at] + words(len(code) - 4) + code,
                    sized((ctl, bytes(len(code)))), sized((ctl, code + code)),
                    sized((ctl + bytes(4), code))):
            with self.subTest(size=len(bad), last=bad[-6:]):
                found, pairs, _, log = scan(bad)
                self.assertFalse(found or pairs)
                self.assertEqual(log.count('[RED]'), 1, log)
                self.assertIn('/objects.bin', log)

    def test_independent_adjacent_layout(self):
        ctl, code = self.stage
        self.exact(words(len(ctl)) + ctl + code, self.stage)
        self.exact(b'name' + ctl + code, self.stage)
        self.exact(ctl + code, self.stage)
        for n in (0x760, 0x884, 0x900, 0x1000, 0x4100):
            with self.subTest(n=n):
                self.exact(words(n) + ctl + code, self.stage)


if __name__ == '__main__':
    unittest.main()
