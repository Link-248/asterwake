"""CPCK v10 shader entries on their own and inside a ZIP."""
import unittest

from test_split_pieces import g, scan, words
from test_split_zip_names import archive, scan_zip


def cpck(items):
    table, body = bytearray(), bytearray()
    for i, (packed, data) in enumerate(items):
        table += words(i, len(data) | (0x8c000000 if packed else 0), 16 + len(body))
        body += data
    return b'CPCK' + words(10, len(items), len(body) + 16) + body + table


def literals(raw):
    return words(len(raw)) + b''.join(b'\xff' + raw[i:i + 8] for i in range(0, len(raw), 8))


class Cpck(unittest.TestCase):
    stages = [g.nvn1(t, tag) for t, tag in (('vs', 171), ('ps', 172))]
    data = [b'\1\1' + bytes(106) + code + ctl for ctl, code in stages]

    def check(self, result, stages, issue=False):
        found, pairs, _, log = result
        keys = [g.shader_program.skey(*s) for s in stages]
        self.assertEqual(list(found.items()), list(zip(keys, stages)))
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('objects.bin', log)

    def test_inside_and_outside_zip(self):
        body = cpck([(True, literals(self.data[0])), (False, self.data[1])])
        self.check(scan(body), self.stages)
        self.check(scan_zip(archive(body)), self.stages)

    def test_seed_and_overlap(self):
        from shader_cpck import expand
        # Read three spaces from the initialized dictionary, write an x, then copy it five times.
        self.assertEqual(expand(b'\2\0\0x\xf1\xf2', 9), b'   xxxxxx')

    def test_damage(self):
        for bad in (literals(self.data[0])[:-1], words(1 << 30), words(1) + b'\0\0\0'):
            self.check(scan(cpck([(True, bad), (True, literals(self.data[1]))])), self.stages[1:], True)
        body = cpck([(True, literals(self.data[0]))])
        self.check(scan(body[:-4] + words(8)), [], True)


if __name__ == '__main__':
    unittest.main()
