"""The split reads a GLSLC shader from an encrypted DRPF member."""
import struct
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest.mock import patch

from prepare.tests.test_unity_text_glslc import glslc_output
import scan_files, split_decoder
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import drp


class DrpSplit(unittest.TestCase):
    def test_encrypted_oodle_member(self):
        shader = glslc_output()
        packed = b'packed'
        payload = struct.pack('<I', drp.OODL_MAGIC) + packed
        table = bytes(range(0x80))
        tail = struct.pack('<I', 1) + table
        seed = zlib.crc32(tail)
        head = bytearray(struct.pack('<4I', drp.MAGIC, seed, drp.CHECK_MAGIC, drp.CRYPTO_BLOCK) + tail)
        drp.crypt(memoryview(head).cast('I'), 2, 5, drp.rng_state(seed, table))
        seed = zlib.crc32(shader)
        body = b'shader\0\0' + payload + bytes(-len(payload) % 4)
        chunk = bytearray(struct.pack('<6I', seed, drp.CHUNK_MAGIC, 24 + len(body), 0x2F6D9B0B,
                                      len(payload), len(shader)) + body)
        drp.crypt(memoryview(chunk).cast('I'), 1, len(chunk) // 4, drp.rng_state(seed, table))
        with tempfile.TemporaryDirectory() as tmp, patch.object(split_decoder, 'oodle', return_value=shader) as decode:
            path = Path(tmp) / 'shaders.drp'
            path.write_bytes(head + chunk)
            _, keys, _, extra = scan_files.scan_file((str(path), path.name))
        decode.assert_called_once_with(packed, len(shader))
        entry, = keys.values()
        self.assertEqual(entry[:2], ('/shaders.drp#shader.nushdb#GLSLC@0x0', 'vs'))
        self.assertEqual(extra, {})


if __name__ == '__main__':
    unittest.main()
