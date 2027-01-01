"""Legacy MVGL tables point to stored and Doboz-compressed NX shader records."""
import contextlib
import io
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

from split_samples import old_stage
import split_samples as g
from split_samples import words


def compress(data):
    tokens = []
    pos = 0
    while pos < len(data):
        run = 0
        while pos and run < 258 and pos + run < len(data) - 8 and data[pos + run] == data[pos - 1]:
            run += 1
        if run >= 4:
            tokens.append((1, words(1 << 11 | (run - 3) << 3 | 7)))
            pos += run
        else:
            tokens.append((0, data[pos:pos + 1]))
            pos += 1
    body = bytearray()
    for i in range(0, len(tokens), 31):
        part = tokens[i:i + 31]
        body += words(1 << 31 | sum(flag << j for j, (flag, _) in enumerate(part)))
        body += b''.join(value for _, value in part)
    return b'\x18' + words(len(data), 9 + len(body)) + body


def nx(tag, stage):
    ctl, code = stage
    return tag + words(64 + len(ctl) + len(code), 0, 64, len(ctl), 64 + len(ctl), len(code)) + bytes(36) + ctl + code


def archive(entries):
    start = 20 + 72 + 84 * len(entries)
    tree, names = bytearray(b'\xff' * 4 + bytes(4)), bytearray(64)
    index, body = bytearray(), bytearray()
    for i, (ext, raw, stored) in enumerate(entries):
        tree += struct.pack('<4H', 0, i, 0, i + 1)
        names += (ext + str(i).encode()).ljust(64, b'\0')
        index += words(len(body), len(raw), len(stored))
        body += stored
    n = len(entries)
    return struct.pack('<4sHHIII', b'MDB1', n + 1, n + 1, n, start, start + len(body)) + tree + names + index + body


def read(data):
    log = io.StringIO()
    with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(log), \
            patch.object(g.split_config, 'GENERIC', True), patch.dict(os.environ, DM_SPLIT_NVN='1'):
        p = Path(tmp) / 'index.mvgl'
        p.write_bytes(data)
        big, loose = g.scan_jobs.scan_jobs([(str(p), p.name)])
        found, pairs = {}, set()
        for job in big + loose:
            _, stages, links, _ = g.scan_files.scan_file(job)
            found.update(stages)
            pairs.update(links)
    return big, {k: (v[2], g.shader_program.entry_code(v)) for k, v in found.items()}, pairs, log.getvalue()


class Narrow(unittest.TestCase):
    vs, ps = old_stage('vs', 60), old_stage('ps', 61)
    cs = g.nvn1('cs', 62, n=512)
    other = g.nvn1('vs', 63)

    def check(self, data, stages, issue=False):
        big, found, pairs, log = read(data)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in stages], log)
        self.assertEqual(list(found.values()), stages)
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('index.mvgl', log)
        return big

    def test_mixed_entries_in_archive_order(self):
        a, b, c = nx(b'NXVS', self.vs), nx(b'NXFS', self.ps), nx(b'NXCS', self.cs)
        raw = b''.join(self.other)
        data = archive([(b'shad', a, a), (b'data', raw, raw), (b'shad', b, compress(b)), (b'shad', c, compress(c))])
        jobs = self.check(data, [self.vs, self.other, self.ps, self.cs])
        self.assertTrue(jobs)

    def test_bad_stored_or_compressed_member_keeps_its_neighbor(self):
        a, b = nx(b'NXVS', self.vs), nx(b'NXPS', self.ps)
        packed = compress(a)
        bad = bytearray(a)
        bad[20:24] = words(100)
        for content in (b'NXPS' + a[4:], bytes(bad), packed[:1] + words(0xffffffff) + packed[5:], packed[:-1], packed + b'!'):
            self.check(archive([(b'shad', a, content), (b'shad', b, b)]), [self.ps], True)

    def test_tag_does_not_claim_an_independent_member(self):
        raw = b''.join(self.other)
        self.check(b'MDB1' + bytes(28) + raw, [self.other])
        self.check(b'MDB1' + bytes(range(28)) + raw, [self.other])
        self.check(archive([(b'bin ', raw, raw)]), [self.other])

    def test_large_ranges_are_split(self):
        a, b = nx(b'NXVS', self.vs), nx(b'NXPS', self.ps)
        with patch.object(g.split_config, 'WORKER_FILE', 2048):
            jobs = self.check(archive([(b'shad', a, a), (b'shad', b, b)]), [self.vs, self.ps])
        self.assertEqual(len(jobs), 2)

    def test_bad_directory_and_unrelated_extension(self):
        a = nx(b'NXVS', self.vs)
        data = archive([(b'shad', a, a)])
        for at, word in ((12, 22), (16, len(data) + 1), (30, 2), (164, len(data))):
            bad = bytearray(data)
            struct.pack_into('<I', bad, at, word)
            self.check(bad, [], True)
        self.check(b'AFS2' + b''.join(self.other), [self.other])
