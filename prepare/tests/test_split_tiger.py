"""TAFS collections point at CDRM libraries by part number and aligned offset."""
import contextlib
import io
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import zlib

import split_samples as g
from split_samples import words


def library(stage, version, metadata=b''):
    ctl, code = stage
    n = 24 + len(metadata) + len(code) + len(ctl)
    record = words(0xbaadf00d, n, 0, 0, len(code) << 16, len(ctl) | 0x2000000) + metadata + code + ctl
    table = words(12) if version == 1 else words(24, 0xffffffff, 24, 0xffffffff)
    return words(version, len(table), len(table) + n + 8) + table + record


def pack(data):
    left, right = data[:73], data[73:]
    compressed = zlib.compress(right)
    table = words(len(left) << 8 | 1, len(left), len(right) << 8 | 2, len(compressed))
    return b'CDRM' + words(0, 2, 0) + table + left + bytes(-len(left) % 16) + compressed


def parts(a, b, extra=b''):
    refs = words(9 << 24, 2049, len(a), 0, 9 << 24 | 1, 6145, len(b), 0) + extra
    n = len(refs) // 16
    directory = words(22, 4, 2, 0, 0, 0, n, 0) + bytes(20 * n) + b'path\0\0' + refs
    index = b'TAFS' + words(3, 2, 1, 0) + b'nx-dev'.ljust(32, b'\0') + words(0, 0, len(directory), 2048)
    return {'data.000.tiger': index.ljust(2048, b'\0') + directory,
            'data.001.tiger': (bytes(2048) + a).ljust(6144, b'\0') + b}


def scan_parts(files, want=None):
    with tempfile.TemporaryDirectory() as root, patch.object(g.split_config, 'GENERIC', True), \
            patch.dict(os.environ, DM_SPLIT_NVN='1', DM_SPLIT_GENERIC='1'):
        items, found, pairs = [], {}, set()
        for rel, data in files.items():
            path = Path(root) / rel
            path.write_bytes(data)
            items.append((str(path), rel))
        with contextlib.redirect_stdout(io.StringIO()) as log:
            jobs, rest = g.scan_jobs.scan_jobs(items, want=want)
            for job in [*jobs, *rest]:
                _, shaders, links, _ = g.scan_files.scan_file(job)
                found.update((k, (v[2], g.shader_program.entry_code(v))) for k, v in shaders.items())
                pairs |= links
        return [j[1] for j in jobs], found, pairs, log.getvalue()


class Tiger(unittest.TestCase):
    stages = [g.nvn1(st, k) for k, st in enumerate(('ps', 'vs'), 203)]
    first, second = library(stages[0], 1), library(stages[1], 2, b'attributes')

    def check(self, files, stages, issue=False, want=None):
        jobs, found, pairs, log = scan_parts(files, want)
        self.assertEqual(list(found.values()), stages, log)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in stages])
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('data.001.tiger', log)
        return jobs

    def test_multiple_parts_and_repeated_references(self):
        a, b = pack(self.first), pack(self.second)
        files = parts(a, b, words(9 << 24, 2049, len(a), 0))
        self.assertEqual(self.check(files, self.stages), ['data.001.tiger'] * 2)
        self.check(files, self.stages, want={'data.001.tiger'})
        self.check(files, [], want={'data.000.tiger'})

    def test_damaged_library_preserves_its_neighbour(self):
        bad = self.first[:12] + words(16) + self.first[16:]
        tiny = self.first[:32] + words(1 << 16) + self.first[36:]
        for body in (pack(self.first)[:-1], pack(self.first) + b'x', pack(bad), pack(tiny)):
            self.check(parts(body, pack(self.second)), self.stages[1:], True)

    def test_non_index_still_scanned(self):
        self.check({'data.000.tiger': b'other' + b''.join(self.stages[0])}, self.stages[:1])


if __name__ == '__main__':
    unittest.main()
