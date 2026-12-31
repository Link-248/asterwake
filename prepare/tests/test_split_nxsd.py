"""NXSD keeps table, control and code orders independent."""
import struct
import unittest

from test_split_legacy import stage
from test_split_pieces import g, scan, words


def package(stages, order, code_order):
    n, table = len(stages), 80
    controls = table + 24 * n
    start = controls + n * 0x880
    data = bytearray(start)
    offsets = {}
    for i in code_order:
        offsets[i] = len(data) - start
        data += stages[i][1]
    data[:32] = b'NXSD' + words(256, len(data), start, 0, n, start - controls, len(data) - start)
    data[40:64] = struct.pack('<3Q', table, controls, start)
    for i, index in enumerate(order):
        data[table + 24 * i:table + 24 * (i + 1)] = words(index * 2176, 0, offsets[index], 0, 0, 0)
        data[controls + 2176 * i:controls + 2176 * (i + 1)] = stages[i][0]
    return data


class Separate(unittest.TestCase):
    stages = [stage('vs', 36), stage('ps', 37), stage('cs', 38, 512)]
    order = (2, 0, 1)

    def check(self, data, stages, bad=False):
        found, pairs, extra, log = scan(data)
        self.assertEqual(list(found.values()), stages, log)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in stages])
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(bad), log)
        if bad:
            self.assertIn('objects.bin', log)
            self.assertEqual(extra[0], 'unreadable')

    def test_permutation(self):
        data = package(self.stages, self.order, (1, 2, 0))
        self.check(data, [self.stages[i] for i in self.order])
        self.assertEqual(scan(data, '2'), ({}, set(), {}, ''))

    def test_versioned_invalid_index(self):
        stages = [g.nvn1('vs', 36, 256, 2176), g.nvn1('ps', 37, 256, 2176)]
        self.check(package(stages, (1, 0), (0, 1)), stages[::-1])
        data = package(stages, (1, 0), (0, 1))
        data[88:92] = words(0)
        self.check(data, [], True)

    def test_unrelated_record_after_marker(self):
        stage = g.nvn1('vs', 36, 256, 2176)
        self.check(b'NXSD' + bytes(60) + b''.join(stage), [stage], True)

    def test_invalid_table(self):
        for at, wrong in ((4, 128), (8, 16), (12, 64), (20, 0xffffffff), (24, 3), (28, 1),
                          (40, 48), (48, 9), (56, 32), (80, 0), (88, 1), (104, 2048), (112, 0)):
            data = package(self.stages, self.order, (1, 2, 0))
            data[at:at + 4] = words(wrong)
            with self.subTest(at=at): self.check(data, [], True)

    def test_bad_compute(self):
        ctl, code = self.stages[-1]
        stages = self.stages[:2] + [(ctl[:0x748] + bytes(12) + ctl[0x754:], code)]
        self.check(package(stages, self.order, (1, 2, 0)), stages[:2], True)
