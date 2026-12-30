"""shader_split's Snowdrop reader on made-up BERG slices: NVN and NVN2 programs, both record codecs, nested chunks. No game files."""
import contextlib
import io
import os
import struct
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest import mock

from test_split_generic import nvn2, zstd
import scan_files, shader_key, shader_program, split_config


def nvn(tag):
    ctl = bytearray(0x880); ctl[:4] = shader_key.CTL_MAGIC
    code = shader_program.GFX_MAGIC + bytes(0x2c) + struct.pack('<I', 0x461) + bytes(0x4c) + bytes([tag]) * 0x100
    struct.pack_into('<I', ctl, 4, 1); struct.pack_into('<I', ctl, 0x20, len(ctl)); struct.pack_into('<I', ctl, 0x704, len(code))
    return bytes(ctl), code


def record(raw, codec=0xc6):
    body = zstd.compress(raw) if codec == 0xc6 else zlib.compress(raw)
    return struct.pack('<5I', 0xabcd0000 | codec, 0, 0, len(raw), len(body)) + body


def slice_of(*records): return b'BERG' + bytes(29) + b'\x07'.join(records) + bytes(5)


class Snowdrop(unittest.TestCase):
    def setUp(self):
        self.dir = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(mock.patch.dict(os.environ, DM_SPLIT_NVN='2'))

    def scan(self, data):
        path = self.dir / 'a.sdfdata'; path.write_bytes(data)
        with contextlib.redirect_stdout(io.StringIO()) as log: r = scan_files.scan_file((str(path), path.name))
        return set(r[1]), r[3], log.getvalue()

    def test_both_generations(self):
        reflection = b'reflection data'
        for name, stages, gen in (('nvn', [nvn(1), nvn(2)], '1'), ('nvn2', [nvn2(s, i) for i, s in enumerate(('vs', 'ps', 'cs'), 1)], '2')):
            for codec in (0xc5, 0xc6):
                with self.subTest(name, codec=codec), mock.patch.dict(os.environ, DM_SPLIT_NVN=gen):
                    want = {shader_program.skey(c, k) for c, k in stages}
                    one_each = slice_of(*(record(reflection + c + k, codec) for c, k in stages))
                    together = slice_of(record(reflection + b''.join(c + k + b'xyz' for c, k in stages), codec))
                    nested = slice_of(zstd.compress(record(reflection + b''.join(c + k for c, k in stages), codec)))
                    for data in (one_each, together, nested):
                        keys, extra, _ = self.scan(data)
                        self.assertEqual((keys, extra), (want, {}))

    def test_code_area_elsewhere_in_the_record(self):
        # Not the known layout, but one the generic finder pairs: the code area before its section, or at the next 256 bytes.
        stages = [nvn2('vs', 1), nvn2('ps', 2)]
        want = {shader_program.skey(c, k) for c, k in stages}
        for name, records in (('before', [k + c for c, k in stages]), ('aligned', [c + bytes(-len(c) % 256) + k for c, k in stages])):
            with self.subTest(name):
                keys, extra, _ = self.scan(slice_of(*map(record, records)))
                self.assertEqual((keys, extra), (want, {}))

    def test_other_generation_is_not_lost(self):
        with mock.patch.dict(os.environ, DM_SPLIT_NVN='1'):
            keys, extra, _ = self.scan(slice_of(record(b''.join(nvn2('vs', 1))), record(b''.join(nvn(2)))))
            self.assertEqual((keys, extra), ({shader_program.skey(*nvn(2))}, {}))

    def test_section_without_its_own_length(self):
        ctl, code = nvn2('vs', 4)
        ctl = ctl[:0x30] + bytes(4) + ctl[0x34:]
        self.assertEqual(self.scan(slice_of(record(ctl + code)))[0], {shader_program.skey(ctl, code)})

    def test_ray_module_costs_only_itself(self):
        ctl, code = nvn2('vs', 5); ray = bytearray(ctl); ray[0x56] = 8
        keys, extra, log = self.scan(slice_of(record(bytes(ray) + code), record(ctl + code)))
        self.assertEqual((keys, extra), ({shader_program.skey(ctl, code)}, {}))
        self.assertRegex(log, r'\[RED\].*ray tracing.*left out')

    def test_unknown_layout_is_reported(self):
        # The code area does not follow its control section: an SPH check fails, and the slice must not pass for one without shaders.
        ctl, code = nvn2('ps', 6)
        for generic in (False, True):
            with self.subTest(generic=generic), mock.patch.object(split_config, 'GENERIC', generic):
                keys, extra, log = self.scan(slice_of(record(bytes(64) + ctl + bytes(len(code)))))
                self.assertEqual((keys, extra[0]), (set(), 'unreadable'))
                self.assertRegex(extra[1], r'1 control section\(s\) with no code area')
                self.assertIn(extra[1], log)


if __name__ == '__main__': unittest.main()
