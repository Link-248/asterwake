"""One deflate stream or plain Phyre cluster across named MT volumes."""
import unittest
from unittest.mock import patch
import zlib

from test_split_phyre import package, shaders
from test_split_pieces import g
from test_split_tiger import scan_parts
import unmarked


def deflated(data):
    comp = zlib.compressobj(wbits=-15)
    return comp.compress(data) + comp.flush()


def index(*names):
    return b''.join(bytes([len(name)]) + name for name in names)


def files(raw, cut):
    return {'b.mt': raw[cut:], 'part.mt.index': index(b'a.mt', b'b.mt'), 'a.mt': raw[:cut]}


class Volumes(unittest.TestCase):
    def check(self, data, stages=(), bad=False, want=None):
        jobs, found, pairs, log = scan_parts(data, want=want)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in stages], log)
        self.assertEqual(list(found.values()), list(stages))
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(bad), log)
        if bad: self.assertIn('.mt', log)
        return jobs

    def test_cuts(self):
        for data in package(), deflated(package()):
            for at in (1, 4, 12, 19, len(data) // 2, len(data) - 1):
                with self.subTest(at=at, size=len(data)):
                    self.assertEqual(self.check(files(data, at), shaders()), ['part.mt.index'])

    def test_single_and_targeted(self):
        d = deflated(package())
        self.check({'single.mt': d}, shaders())
        self.check(files(d, 3), shaders(), want={'part.mt.index'})
        self.check(files(d, 3), want={'other.mt'})
        stage = g.nvn1('vs', 57)
        self.check({'other.mt': b''.join(stage)}, [stage])

    def test_unsafe_or_missing_names(self):
        for names in ((b'../a.mt',), (b'b\\c.mt',), (b'\xff.mt',), (b'a.mt', b'a.mt'), (b'absent.mt',), (b'a.mt\0',)):
            with self.subTest(names=names):
                self.check({'part.mt.index': index(*names), 'a.mt': bytes(5)}, bad=True)
        self.check({'part.mt.index': b'\x08a.mt'}, bad=True)

    def test_incomplete_frame_and_limits(self):
        d = deflated(package())
        for bad in (d[:-1], d + b'x', d + d, bytes(35), d[:11]):
            with self.subTest(n=len(bad)): self.check(files(bad, 4), bad=True)
        with patch.object(unmarked, 'STREAM_BYTES', len(package()) - 1):
            self.check(files(d, 8), bad=True)
        with patch.object(unmarked, 'FILE_INPUT', len(d) - 1):
            self.check(files(d, 8), bad=True)

    def test_invalid_loose_deflate(self):
        d = deflated(package())
        for bad in d[:-1], d + b'extra':
            with self.subTest(n=len(bad)): self.check({'a.mt': bad}, bad=True)

    def test_many_output_chunks(self):
        d = deflated(package())
        with patch('shader_mt.STEP', 23):
            self.check(files(d, 3), shaders())

    def test_standalone_follows_index(self):
        a = files(deflated(package()), 3)
        b = g.nvn1('vs', 58)
        a['other.mt'] = b''.join(b)
        self.check(a, [*shaders(), b])
