"""Length-delimited Haxe bytes strings containing NVN stages in an executable image."""
import base64
import contextlib
import io
import os
import unittest
from unittest.mock import patch

from test_split_pieces import g, scan, words
from shader_generic import gen_more


def item(stage, tail=b'\x01\x01r\0', delta=0):
    ctl, code = stage
    raw = words(len(ctl)) + ctl + words(len(code) + delta) + code + tail
    text = base64.b64encode(raw, altchars=b'%:').rstrip(b'=')
    return b's%d:' % len(text) + text


class Haxe(unittest.TestCase):
    stages = g.nvn1('vs', 142), g.nvn1('ps', 143)
    data = b'prefix' + item(stages[0], b'\xff\xff\xff') + item(stages[1], b'\xfe\xfe') + b'\0end'

    def check(self, data, stages, issue=False):
        actual, pairs, _, log = scan(data, rel='main')
        self.assertEqual(list(actual.values()), list(stages))
        self.assertEqual(list(actual), [g.shader_program.skey(*s) for s in stages])
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('main', log)

    def test_main(self):
        self.check(self.data, self.stages)

    def test_executable_scan(self):
        with patch.dict(os.environ, DM_SPLIT_NVN='1'), contextlib.redirect_stdout(io.StringIO()) as buf:
            found = gen_more([], self.data, 'main@partition', loose=False)
        self.assertEqual([(ctl, code) for _, _, ctl, code in found], list(self.stages))
        self.assertEqual(buf.getvalue(), '')

    def test_bad_sizes(self):
        a, b = self.stages
        self.check(item(a, delta=1000) + b'\0' + item(b), (b,), True)
        self.check(item(a)[:-100], (), True)
        self.check(b's100:AAAA' + bytes(96), ())


if __name__ == '__main__':
    unittest.main()
