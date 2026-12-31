"""Local ZIP entries with an independent stage and lengths, away from any central directory."""
import contextlib
import io
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch
import zipfile
import zlib

from test_split_apart import replace
from test_split_pieces import deflate, g, scan, words
import split_decoder


def entry(stage, kind=0, *, method=8, extra=b'', data=None):
    ctl, code = stage
    raw = words(0xc69e1ce8, kind, len(ctl), len(code), 0, 0) + ctl + code
    payload = data if data is not None else deflate(raw)
    name = (b'VS', b'HS', b'DS', b'GS', b'PS', b'CS')[kind] + b'.1212121212121212.shader'
    header = struct.pack('<4sHHH4xIIIHH', b'PK\x03\x04', 20, 0, method, zlib.crc32(raw), len(payload),
                         len(raw), len(name), len(extra))
    return header + name + extra + payload


class Local(unittest.TestCase):
    a = g.nvn1('vs', 82)
    b = g.nvn1('ps', 15)
    c = g.nvn1('cs', 94, n=512)

    def check(self, data, stages, issue=False, rel='00'):
        found, pairs, extra, log = scan(data, rel=rel)
        self.assertEqual(list(found.items()), [(g.shader_program.skey(*s), s) for s in stages], log)
        self.assertFalse(pairs)
        if issue:
            self.assertEqual(log.count('[RED]'), 1, log)
            self.assertIn(rel, log)
        else: self.assertEqual((extra, log), ({}, ''))

    def test_store_main_and_unrelated_bytes(self):
        body = bytes(58) + entry(self.a, extra=b'ignored') + bytes(391) + entry(self.b, 4) + entry(self.c, 5)
        for name in ('9B', 'path/00', 'main'):
            self.check(body, [self.a, self.b, self.c], rel=name)
        self.check(b''.join(self.a) + entry(self.b, 4), [self.a, self.b], rel='main')
        self.check(bytes(58) + b'PK\x03\x04' + bytes(500), [])

    def test_wrapped_members_in_a_complete_directory(self):
        from test_split_octane import read
        file = io.BytesIO()
        with zipfile.ZipFile(file, 'w', zipfile.ZIP_DEFLATED) as z:
            for s, t in [(self.a, 0), (self.b, 4)]:
                local = entry(s, t)
                z.writestr(local[30:56].decode('ascii'), zlib.decompress(local[56:], -15))
        jobs, found, pairs, log = read(file.getvalue())
        self.assertTrue(jobs)
        self.assertEqual(list(found.items()), [(g.shader_program.skey(*s), s) for s in [self.a, self.b]], log)
        self.assertEqual((pairs, log), (set(), ''))

    def test_directory_follows_an_independent_entry(self):
        from test_split_octane import read
        local = entry(self.a)
        file = io.BytesIO()
        with zipfile.ZipFile(file, 'w', zipfile.ZIP_DEFLATED) as z:
            z.writestr('ordinary', g.record([self.c]))
        jobs, found, pairs, log = read(local + file.getvalue())
        self.assertTrue(jobs)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in [self.c, self.a]])
        self.assertEqual((pairs, log), (set(), ''))

    def test_local_only_reports_a_bad_record_once(self):
        from test_split_octane import read
        for body, n, errors in [(entry(self.a), 1, 0), (entry(self.a)[:-1], 0, 1)]:
            with self.subTest(errors=errors):
                _, found, pairs, log = read(body)
                self.assertEqual(len(found), n)
                self.assertFalse(pairs)
                self.assertEqual(log.count('[RED]'), errors, log)

    def test_older_control_and_unavailable_decoder(self):
        stage = replace(self.a[0][:2001], 0x20, 2001), self.a[1]
        self.check(bytes(58) + entry(stage), [stage])
        with patch.object(split_decoder, 'oodle', side_effect=SystemExit('[RED] unavailable')):
            self.check(bytes(58) + entry(self.a, method=27) + entry(self.b, 4), [self.b], True)

    def test_checksums_extents_and_neighbours(self):
        ok = entry(self.a)
        n = len(ok) - 56
        for broken in (replace(ok, 14, 1), replace(ok, 18, n + 1), replace(ok, 22, 0xffffffff),
                       ok.replace(b'VS.', b'PS.'), entry(self.a, 4), entry(self.a, method=7),
                       entry((replace(self.c[0], 0x754, 0xffffffff), self.c[1]), 5),
                       entry((self.a[0], self.a[1][:4])), entry((replace(self.c[0], 0x748, 0), self.c[1]), 5)):
            self.check(bytes(58) + broken + bytes(8) + entry(self.b, 4), [self.b], True)
        self.check(bytes(58) + ok[:-1], [], True)

    def test_total_decode_is_bounded_and_short_entries_are_reported(self):
        from shader_local_zip import unmarked
        with patch.object(unmarked, 'FILE_BYTES', 24 + sum(map(len, self.a))):
            self.check(bytes(58) + entry(self.a) + entry(self.b, 4), [self.a], True)
        with patch.object(unmarked, 'FILE_TRIES', 1):
            self.check(bytes(58) + entry(self.a) + entry(self.b, 4), [self.a], True)

    def test_decoder_uses_authoritative_size_and_still_checks_crc(self):
        ok = entry(self.a, method=27, data=b'opaque')
        raw = zlib.decompress(entry(self.a)[56:], -15)
        with patch.object(split_decoder, 'oodle', return_value=raw) as decode:
            self.check(bytes(58) + ok, [self.a])
            decode.assert_called_once_with(b'opaque', len(raw))
            self.check(bytes(58) + replace(ok, 14, 0), [], True)

    def test_store_without_index_keeps_ordinary_programs(self):
        with patch.object(g.split_config, 'WORKER_FILE', 64):
            self.check(bytes(58) + entry(self.a) + bytes(99) + b''.join(self.b), [self.b, self.a], rel='2B')

    def test_local_header_owned_by_one_range(self):
        body = bytes(58) + entry(self.a) + bytes(75) + entry(self.b, 4)
        with tempfile.TemporaryDirectory() as tmp, patch.object(g.split_config, 'GENERIC', True), \
                patch.object(g.split_config, 'WORKER_FILE', 64), patch.dict(os.environ, DM_SPLIT_NVN='1'):
            path = Path(tmp) / '2B'
            path.write_bytes(body)
            index = Path(tmp) / '0A'
            index.write_bytes(bytes.fromhex('bf b3 00 aa') + bytes(64))
            files = [(str(p), p.name) for p in (path, index)]
            jobs, small = g.scan_jobs.scan_jobs(files, {path.name})
            self.assertFalse(list(small))
            self.assertGreater(len(jobs), 1)
            keys = []
            for job in jobs:
                with contextlib.redirect_stdout(io.StringIO()) as log:
                    _, found, pairs, extra = g.scan_files.scan_file(job)
                self.assertEqual((pairs, extra, log.getvalue()), (set(), {}, ''))
                keys.extend((k, v[2], g.shader_program.entry_code(v)) for k, v in found.items())
            self.assertEqual(keys, [(g.shader_program.skey(*s), *s) for s in (self.a, self.b)])
