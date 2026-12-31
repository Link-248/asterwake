"""DATNX members with raw and compressed LZHAM blocks, plus stored neighbours."""
import contextlib
import io
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch
import zlib

from test_split_pieces import g, scan, words

LZHAM = 0x04040404


def wrap(data):
    n = len(data) - 1
    check = (n ^ n >> 8 ^ n >> 16) & 255
    header = ((2 << 32 | n << 8 | check) << 6).to_bytes(5, 'big')
    return b'\x0e\x88' + header + data + b'\xc0' + zlib.adler32(data).to_bytes(4, 'big')


def archive(items, *, marker=0x12345678, shift=0):
    body, directory = bytearray(), bytearray()
    for packed, size, flags in items:
        start = 16 + len(body) + shift if packed else 0
        directory.extend(struct.pack('<QIIII', start, marker, len(packed), size, flags))
        body.extend(packed)
    index = words(0xffffffff, len(items)) + directory + bytes(4 * len(items))
    return struct.pack('<QQ', 16 + len(body), len(index)) + body + index


class Datnx(unittest.TestCase):
    vs = g.nvn1('vs', 38)
    ps = g.nvn1('ps', 39)
    data = b''.join(vs)
    stored = b''.join(ps)
    first = (wrap(data), len(data), LZHAM)
    last = (stored, len(stored), 0)
    # Independent encoding of g.nvn1('vs', 38), 15-bit dictionary, compression level 1.
    compressed = bytes.fromhex('0e4a41620d2d4341276980100ae16800800fd36fdfd53fdfd7ed4f'
                               'd4c00d51f80cdb8935dbc2b1a00091430820063583c2c0c054f603a4')

    def check(self, buf, stages, issue=False):
        found, pairs, _, log = scan(buf, rel='volume.DATNX')
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in stages], log)
        self.assertEqual(list(found.values()), stages)
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('volume.DATNX', log)

    def test_order_and_empty_entries(self):
        empty = bytes.fromhex('0e88c000000001')
        self.check(archive([(empty, 0, LZHAM), self.first, (b'', 0, 0), self.last]), [self.vs, self.ps])

    def test_wrapper_and_bounds(self):
        stream, n, flags = self.first
        for i in (0, 1, 5, len(stream) - 1):
            bad = stream[:i] + bytes([stream[i] ^ 1]) + stream[i + 1:]
            with self.subTest(at=i):
                self.check(archive([(bad, n, flags), self.last]), [self.ps], True)
        for packed, size in [(stream[:-1], n), (stream + b'junk', n), (stream, n + 1),
                             (stream, n - 1), (stream, 1 << 30)]:
            with self.subTest(size=size, stored=len(packed)):
                self.check(archive([(packed, size, flags), self.last]), [self.ps], True)

    def test_compressed(self):
        self.check(archive([(self.compressed, len(self.data), LZHAM), self.last]), [self.vs, self.ps])
        for end in range(2, len(self.compressed) - 4):
            packed = self.compressed[:end] + self.compressed[-4:]
            with self.subTest(end=end):
                self.check(archive([(packed, len(self.data), LZHAM)]), [], True)

    def test_large_archive_runs_in_ranges(self):
        log = io.StringIO()
        with tempfile.TemporaryDirectory() as temp, contextlib.redirect_stdout(log), \
                patch.object(g.split_config, 'GENERIC', True), patch.dict(os.environ, DM_SPLIT_NVN='1'), \
                patch.object(g.split_config, 'WORKER_FILE', 1), patch.object(g.scan_files.unmarked, 'STREAM_BYTES', 4096):
            file = Path(temp) / 'volume.datnx'
            file.write_bytes(archive([self.first, self.last]))
            big, loose = g.scan_jobs.scan_jobs([(str(file), file.name)])
            self.assertEqual((len(big), len(loose)), (2, 0))
            for job, stage in zip(big, [self.vs, self.ps]):
                _, found, pairs, extra = g.scan_files.scan_file(job)
                self.assertEqual(list(found), [g.shader_program.skey(*stage)])
                value = next(iter(found.values()))
                self.assertEqual((value[2], g.shader_program.entry_code(value)), stage)
                self.assertFalse(pairs or extra)
        self.assertNotIn('[RED]', log.getvalue())

    def test_stored_member_larger_than_the_decode_budget_is_mapped(self):
        with patch.object(g.scan_files.unmarked, 'STREAM_BYTES', 1024):
            self.check(archive([self.last]), [self.ps])

    def test_bad_checksum_alone_cannot_fall_back_to_raw_bytes(self):
        body, n, flags = self.first
        self.check(archive([(body[:-1] + bytes([body[-1] ^ 1]), n, flags)]), [], True)

    def test_unknown_layout_keeps_generic_search(self):
        self.check(self.data, [self.vs])
        self.check(archive([self.last], marker=0), [self.ps], True)

    def test_untrusted_directory(self):
        compact = (self.compressed, len(self.data), LZHAM)
        for buf in (archive([compact], shift=-1), archive([compact], shift=1),
                    archive([compact], marker=0), archive([compact])[:-1],
                    archive([(b'bad', 8, 0)]), archive([(b'bad', 8, 9)])):
            with self.subTest(end=buf[-28:]):
                self.check(buf, [], True)
