"""CPCK v10 shader entries on their own and inside a ZIP."""
import unittest

import split_samples as g
from split_samples import scan, words
from test_split_zip_names import archive
from split_samples import scan_zip


def cpck(items):
    table, body = bytearray(), bytearray()
    for i, (packed, data) in enumerate(items):
        table += words(i, len(data) | (0x8c000000 if packed else 0), 16 + len(body))
        body += data
    return b'CPCK' + words(10, len(items), len(body) + 16) + body + table


def literals(raw):
    return words(len(raw)) + b''.join(b'\xff' + raw[i:i + 8] for i in range(0, len(raw), 8))


class Cpck(g.ScanCase):
    stages = [g.nvn1(t, tag) for t, tag in (('vs', 171), ('ps', 172))]
    data = [b'\1\1' + bytes(106) + code + ctl for ctl, code in stages]

    def test_inside_and_outside_zip(self):
        body = cpck([(True, literals(self.data[0])), (False, self.data[1])])
        self.assert_records(scan(body), self.stages)
        self.assert_records(scan_zip(archive(body)), self.stages)

    def test_seed_and_overlap(self):
        from shader_cpck import expand
        # Read three spaces from the initialized dictionary, write an x, then copy it five times.
        self.assertEqual(expand(b'\2\0\0x\xf1\xf2', 9), b'   xxxxxx')

    def test_damage(self):
        for bad in (literals(self.data[0])[:-1], words(1 << 30), words(1) + b'\0\0\0'):
            self.assert_records(scan(cpck([(True, bad), (True, literals(self.data[1]))])), self.stages[1:], True)
        body = cpck([(True, literals(self.data[0]))])
        self.assert_records(scan(body[:-4] + words(8)), [], True)


if __name__ == '__main__':
    unittest.main()
