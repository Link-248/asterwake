"""VBF archives can hold either zlib or raw LZ4 shader blocks."""
import struct
import tempfile
import unittest
import zlib
from pathlib import Path

from prepare.tests.test_split_targeted import vs
import scan_files, shader_program


def archive(shader, packed):
    name = b'shaders/a.vs.bin\0'
    header_size = 16 + 64 + 4 + len(name) + 2
    return (struct.pack('<4sIQ', b'SRYK', header_size, 1) + bytes(32)
            + struct.pack('<IIQQQ', 0, 0, len(shader), header_size, 0)
            + struct.pack('<I', len(name) + 4) + name + struct.pack('<H', len(packed)) + packed)


class VbfSplit(unittest.TestCase):
    def test_both_codecs_find_the_shader(self):
        ctl, code = vs(1)
        shader = code + ctl
        # The final 256 bytes are zero. Copy 251 of them from the previous byte.
        literals = shader[:-256]
        count, rest = divmod(len(literals) - 15, 255)
        lz4 = b'\xff' * (count + 1) + bytes([rest]) + literals + b'\x01\x00\xe8\x50' + shader[-5:]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'data.vbf'
            for kind, packed in (('zlib', zlib.compress(shader)), ('lz4', lz4)):
                with self.subTest(kind=kind):
                    path.write_bytes(archive(shader, packed))
                    _, keys, _, extra = scan_files.scan_file((str(path), path.name))
                    self.assertEqual(set(keys), {shader_program.skey(ctl, code)})
                    self.assertEqual(extra, {})


if __name__ == '__main__':
    unittest.main()
