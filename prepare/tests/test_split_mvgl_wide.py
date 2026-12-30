"""Wide MVGL archives and embedded NXVS containers supply shader programs."""
import importlib.util
import struct
import tempfile
import unittest
from pathlib import Path

from prepare.tests.test_split_targeted import vs
import scan_files, scan_jobs, shader_exefs, shader_program


def nxvs(ctl, code):
    return (struct.pack('<4s6I', b'NXVS', 0x40 + len(ctl) + len(code), 0, 0x40, len(ctl), 0x40 + len(ctl), len(code))
            + bytes(0x40 - 0x1c) + ctl + code)


class WideMvglSplit(unittest.TestCase):
    def check_archive(self, layout, compress):
        ctl, code = vs(1)
        shader = nxvs(ctl, code)
        stored = compress(shader)
        start = 0x20 + 16 + 0x80 + struct.calcsize(layout)
        header = struct.pack('<4sIIIQQ', b'MDB1', 1, 1, 1, start, start + len(stored))
        tree = bytes(16)
        name = b'shadfolder\\a' + bytes(0x80 - len(b'shadfolder\\a'))
        entry = struct.pack(layout, 0, len(shader), len(stored))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'data.mvgl'
            path.write_bytes(header + tree + name + entry + stored)
            jobs, loose = scan_jobs.scan_jobs([(str(path), path.name)])
            self.assertEqual(loose, [])
            job, = jobs
            _, keys, _, extra = scan_files.scan_file(job)
        self.assertEqual(set(keys), {shader_program.skey(ctl, code)})
        self.assertEqual(keys[shader_program.skey(ctl, code)][:2], ('/data.mvgl/folder/a.shad', 'vs'))
        self.assertEqual(extra, {})

    def test_both_record_sizes(self):
        for layout in ('<QII', '<QQQ'):
            with self.subTest(layout=layout):
                self.check_archive(layout, bytes)

    @unittest.skipUnless(importlib.util.find_spec('lz4'), 'lz4 is unavailable')
    def test_compressed_member(self):
        import lz4.block
        self.check_archive('<QII', lambda data: lz4.block.compress(data, store_size=False))

    def test_nxvs_in_main_uses_its_offsets(self):
        ctl, code = vs(1)
        data = bytes(0x40) + nxvs(ctl, code)
        self.assertEqual(shader_exefs.raw_shaders(data, 'main', set()), [('main#NXSH@0x40', 'vs', ctl, code)])


if __name__ == '__main__':
    unittest.main()
