"""The split reads a VFS3 shader member and a single-stage NNDXDHSC object."""
import struct
import tempfile
import unittest
from pathlib import Path

from prepare.tests.test_split_targeted import vs
from prepare.tests.test_unity_text_glslc import glslc_output
import decomp, scan_files, shader_blob, shader_program


def vfs3(shader):
    frame = decomp.zstd_mod().compress(shader)
    # A single-segment frame with a two-byte content size and one compressed block.
    assert frame[4] == 0x60
    block = int.from_bytes(frame[7:10], 'little')
    assert block & 7 == 5 and block >> 3 == len(frame) - 10
    stored = frame[10:]
    chunks = struct.pack('<3I', 8, 4, len(stored))
    dictionaries = bytes(8)
    names = struct.pack('<II', 1, 6) + b'a.vfxo' + struct.pack('<II', 1, 0)
    head = b'VFS3\x10\0\0\0\x01\0\0\0' + struct.pack('<I', 1) + bytes(28) + struct.pack('<I', 1)
    member = struct.pack('<QQQIIIhh', 0, len(stored), len(shader), 0, 0, 0, 3, -1)
    end = 0x70 + len(stored)
    index = struct.pack('<3Q', end, end + len(chunks), end + len(chunks) + len(dictionaries))
    return head + member + index + stored + chunks + dictionaries + names


class Level5Split(unittest.TestCase):
    def test_vfs3_rebuilds_zstd_frame(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'data.vfs'
            path.write_bytes(vfs3(glslc_output()))
            _, keys, _, extra = scan_files.scan_file((str(path), path.name))
        entry, = keys.values()
        self.assertEqual(entry[:2], ('/data.vfs/a.vfxo#GLSLC@0x0', 'vs'))
        self.assertEqual(extra, {})

    def test_nndx_is_a_single_stage_program(self):
        ctl, code = vs(1)
        head = bytearray(0x80)
        head[:8] = b'NNDXDHSC'
        struct.pack_into('<II', head, 8, 1, 1)
        struct.pack_into('<4I', head, 0x48, len(head), len(code), len(head) + len(code), len(ctl))
        found = []
        shader_blob.scan_blob(bytes(head) + code + ctl, '/shader.bin', found)
        self.assertEqual(found, [('/shader.bin#NNDX', 'vs', ctl, code)])
        self.assertIn('#NNDX', shader_program.SINGLE_STAGE)


if __name__ == '__main__':
    unittest.main()
