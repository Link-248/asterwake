"""Graphics and compute tables reference disjoint metadata and code pools."""
import struct
import unittest

from test_split_pieces import g, scan, words


def chunked(d, n=293):
    frames = [g.zstd.compress(bytes(d[i:i + n])) for i in range(0, len(d), n)]
    return b''.join(words(4 + len(frame)) + frame for frame in frames)


def pools(stages):
    main = bytearray(64 + 2 * 132)
    codes = bytearray()
    main[:4] = words(0x1cecf981)
    main[40:48] = words(64 - 40, 196 - 44)
    main[64:72] = words(1, 2)
    main[196:200] = words(1)
    # The vertex and pixel entries use code in reverse order.
    for k in (1, 0, 2):
        at = (72, 80, 200)[k]
        ctl, code = stages[k]
        main[at:at + 8] = words(len(codes), len(main) - at - 4)
        main += ctl
        codes += code
    main[4:8] = words(len(codes))
    return bytes(main), bytes(codes)


class Pools(unittest.TestCase):
    stages = [g.nvn1(t, i, n=512 if t == 'cs' else 256) for i, t in enumerate(('vs', 'ps', 'cs'), 209)]

    def check(self, data, stages, issue=False):
        found, pairs, _, log = scan(data)
        keys = [g.shader_program.skey(*s) for s in stages]
        self.assertEqual(list(found), keys, log)
        self.assertEqual(list(found.values()), stages)
        self.assertEqual(pairs, {tuple(keys[:2])} if stages else set())
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('objects.bin', log)

    def test_stored_and_chunked(self):
        main, code = pools(self.stages)
        self.check(main + code, self.stages)
        self.check(chunked(main) + chunked(code), self.stages)

    def test_first_frame_with_equal_lengths(self):
        main, code = pools(self.stages)
        # A stored size equal to the raw size looks like a single size-prefixed frame.
        n = next(n for n in range(12, 80) if n == len(chunked(main[:n])))
        self.check(chunked(main[:n]) + chunked(main[n:]) + chunked(code), self.stages)

    def test_bad_compute_preserves_graphics(self):
        ctl, code = self.stages[2]
        ctl = ctl[:0x748] + bytes(12) + ctl[0x754:]
        main, pool = pools(self.stages[:2] + [(ctl, code)])
        self.check(chunked(main) + chunked(pool), self.stages[:2], True)

    def test_pool_boundary_is_not_a_whole_record(self):
        # The last control has the same size and stage as the first code, but references a different slot.
        first, second = g.nvn1('vs', 230), g.nvn1('vs', 231)
        main, code = pools([first, second, g.nvn1('vs', 232)])
        main = main[:72] + words(1) + main[76:]
        self.check(main + code, [], True)
        self.check(chunked(main + code, len(main) + len(code) - 2) + chunked(code), [], True)

    def test_unrelated_record_after_marker(self):
        stage = self.stages[0]
        found, pairs, extra, log = scan(words(0x1cecf981) + bytes(60) + b''.join(stage))
        self.assertEqual(list(found.values()), [stage], log)
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), 1, log)
        self.assertEqual(extra[0], 'unreadable')

    def test_bad_range(self):
        main, code = pools(self.stages)
        for at, value in ((4, len(code) + 1), (44, 20), (72, 1), (76, 0), (200, len(code))):
            bad = bytearray(main)
            struct.pack_into('<I', bad, at, value)
            with self.subTest(at=at): self.check(chunked(bad) + chunked(code), [], True)
        self.check((chunked(main) + chunked(code))[:-1], [], True)


if __name__ == '__main__':
    unittest.main()
