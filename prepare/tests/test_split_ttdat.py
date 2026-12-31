"""The split finds shaders in an indexed DAT archive."""
import struct
import tempfile
import unittest
from pathlib import Path

from prepare.tests.test_split_targeted import bnsh, ps, vs
import scan_files, scan_jobs, shader_program


class DatSplit(unittest.TestCase):
    def test_rfpk_member(self):
        shader = bnsh(vs(1), ps(2))
        # Four literal zero bytes and a 244-byte match precede the shader's literal runs.
        packed = bytearray(b'\xe0\0\0\0\0\xc0\0\0\xef')
        for start in range(0, len(shader), 0x70):
            literals = shader[start:start + 0x70]
            packed.append(0xe0 + (len(literals) - 4) // 4)
            packed.extend(literals)
        packed.append(0xfc)
        raw_size = 248 + len(shader)
        member = b'RFPK' + struct.pack('<II', len(packed), raw_size) + packed
        names = b'\0shader.nnx_shaders\0'
        index = bytearray(struct.pack('>I8siIIII', 0, b'.CC40TAD', -11, 0, 1, 2, len(names)))
        index += names + struct.pack('>HHIHH', 1, 0, 0, 0, 0) + struct.pack('>HHIHH', 0, 0, 1, 0, 0)
        index += struct.pack('>IiIQII', 0, -11, 1, 8, len(member), raw_size | 0x80000000)
        struct.pack_into('>I', index, 0, len(index) - 4)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'archive.bin'
            path.write_bytes(struct.pack('<II', 8 + len(member), len(index) - 4) + member + index)
            jobs, loose = scan_jobs.scan_jobs([(str(path), path.name)])
            self.assertEqual(loose, [])
            job, = jobs
            _, keys, pairs, extra = scan_files.scan_file(job)
        self.assertEqual(set(keys), {shader_program.skey(*vs(1)), shader_program.skey(*ps(2))})
        self.assertEqual(len(pairs), 1)
        self.assertEqual(extra, {})


if __name__ == '__main__':
    unittest.main()
