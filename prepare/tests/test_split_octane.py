"""Indexed ZIP files have a small prefix and one complete stage per member."""
import contextlib
import io
import os
import struct
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

import split_samples as g
from split_samples import words


def archive(records, count=None):
    f = io.BytesIO()
    with zipfile.ZipFile(f, 'w', zipfile.ZIP_DEFLATED) as z:
        for i, (ctl, code) in enumerate(records):
            z.writestr('entry%d' % i, struct.pack('<Q', len(ctl)) + ctl + code)
    n = len(records)
    return b'PK\xff\xff' + words(n if count is None else count) + bytes(n * 8) + f.getvalue()


def read(data):
    with tempfile.TemporaryDirectory() as root, patch.object(g.split_config, 'GENERIC', True), \
            patch.dict(os.environ, DM_SPLIT_NVN='1', DM_SPLIT_GENERIC='1'):
        path = Path(root) / 'data.bin'
        path.write_bytes(data)
        found, pairs = {}, set()
        with contextlib.redirect_stdout(io.StringIO()) as log:
            jobs, regular = g.scan_jobs.scan_jobs([(str(path), path.name)])
            for job in [*jobs, *regular]:
                _, keys, links, _ = g.scan_files.scan_file(job)
                found.update((k, (v[2], g.shader_program.entry_code(v))) for k, v in keys.items())
                pairs |= links
        return bool(jobs), found, pairs, log.getvalue()


class Octane(unittest.TestCase):
    stages = [g.nvn1(t, i) for i, t in enumerate(('vs', 'ps'), 190)]

    def test_range_jobs(self):
        jobs, found, pairs, log = read(archive(self.stages))
        self.assertTrue(jobs)
        self.assertEqual(list(found.values()), self.stages)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in self.stages])
        self.assertFalse(pairs)
        self.assertEqual(log, '')

    def test_headerless_compute_in_complete_member(self):
        ctl, code = g.nvn1('cs', 193, n=512, own=0x838)
        ctl = ctl[:4] + bytes(4) + ctl[8:]
        code = words(0xe22007f0) + code[4:]
        jobs, found, pairs, log = read(archive([(ctl, code)]))
        self.assertTrue(jobs)
        self.assertEqual(list(found.values()), [(ctl, code)])
        self.assertFalse(pairs)
        self.assertEqual(log, '')
        jobs, found, _, log = read(archive([(ctl, bytes(len(code)))]))
        self.assertTrue(jobs)
        self.assertFalse(found)
        self.assertEqual(log.count('[RED]'), 1, log)

    def test_count(self):
        jobs, _, _, log = read(archive(self.stages, 1))
        self.assertFalse(jobs)
        self.assertEqual(log.count('[RED]'), 1, log)

    def test_short_code(self):
        a, b = self.stages
        jobs, found, pairs, log = read(archive([(a[0], a[1][:-1]), b]))
        self.assertTrue(jobs)
        self.assertEqual(list(found.values()), [b])
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), 1, log)
        self.assertIn('entry0', log)


if __name__ == '__main__':
    unittest.main()
