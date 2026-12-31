"""shader_split: the 'ADIR' chunk of Retro Studios' .pak archives (rfrm_shaders), 36, 52 and 60 bytes per entry. Metroid Prime 4: Beyond's has 60: the 52-byte entry and a u64.
A synthetic pak, no game files needed."""
import os
import struct
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '010012101468C000'   # shader_split loads a profile at import; other tests expect no default game
import shader_retro
if _had is None: del os.environ['DM_GAME']
else: os.environ['DM_GAME'] = _had


def form(kind):
    """An RFRM form without chunks: fourcc, u64 data length 0, 8 zero bytes, the form type, two versions"""
    return b'RFRM' + bytes(16) + kind + struct.pack('<II', 1, 1)


def pak(entries, size=60):
    """A little-endian PACK whose first form is a TOCC holding the ADIR chunk, then the resources. entries: [(fourcc, 16-byte GUID, data, stored length or None)]"""
    head = 0x20 + 0x20 + 0x18 + 4 + size * len(entries)
    table, res = b'', b''
    for t, g, data, stored in entries:
        off = head + len(res)
        if size == 36: table += t + g + struct.pack('<QQ', off, len(data))
        elif size < 52: table += bytes(size)
        else:
            table += t + g + struct.pack('<IIQQQ', 10, 10, off, len(data), len(data) if stored is None else stored)
            table += bytes(size - 52)
        res += data
    # the chunk's data starts at +0x18 with the count: fourcc, u64 length, then three u32 (1, 0, 0)
    adir = b'ADIR' + struct.pack('<Q', 4 + len(table)) + struct.pack('<III', 1, 0, 0) + struct.pack('<I', len(entries)) + table
    tocc = b'RFRM' + struct.pack('<Q', 0) + bytes(8) + b'TOCC' + struct.pack('<II', 4, 4)
    return form(b'PACK') + tocc + adir + res


class RetroPak(unittest.TestCase):
    MTRL = form(b'MTRL')   # an MTRL form without an SNVN chunk: no shaders

    def entries(self, stored=None):
        return [(b'ENUM', bytes(range(16)), form(b'ENUM'), None), (b'MTRL', bytes(range(16, 32)), self.MTRL, stored)]

    def test_entry_sizes_36_52_60_are_read(self):
        for size in (36, 52, 60):
            with self.subTest(size=size):
                self.assertEqual(shader_retro.rfrm_shaders(pak(self.entries(), size), '/t.pak'), [])

    def test_60_byte_entry_fields_are_found(self):
        # offset, length and stored length are read where the 52-byte layout has them: a stored length below the length is reported for that resource
        with self.assertRaisesRegex(SystemExit, r'MTRL resource 101112131415161718191a1b1c1d1e1f is stored compressed'):
            shader_retro.rfrm_shaders(pak(self.entries(len(self.MTRL) - 1), 60), '/t.pak')

    def test_other_entry_sizes_are_refused(self):
        with self.assertRaisesRegex(SystemExit, 'none of 36, 52 or 60 bytes each'):
            shader_retro.rfrm_shaders(pak(self.entries(), 44), '/t.pak')


if __name__ == '__main__':
    unittest.main()
