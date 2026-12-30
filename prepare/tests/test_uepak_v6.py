"""Compact pak entries and standalone Oodle shader records."""
import contextlib
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: E702 (its folders)
from test_split_shared import pixel
import scan_jobs, shader_unreal, split_decoder
from test_uepak_v7 import fstr
import uepak


def make_pak(path, files):
    data = bytearray()
    index = bytearray(fstr('../../../') + struct.pack('<i', len(files)))
    for name, raw, compressed in files:
        blocks = [zlib.compress(raw[i:i + 0x10000]) for i in range(0, len(raw), 0x10000)] if compressed else [raw]
        entry = struct.pack('<QIIB', len(data), sum(map(len, blocks)), len(raw), compressed)
        if compressed:
            at = 22 + 16 * len(blocks)
            entry += struct.pack('<I', len(blocks))
            for block in blocks:
                entry += struct.pack('<QQ', at, at + len(block))
                at += len(block)
        entry += bytes(1)
        data += entry + b''.join(blocks)
        index += fstr(name) + entry
    footer = struct.pack('<BIIQQ', 0, uepak.PAK_MAGIC, 6, len(data), len(index)) + bytes(20)
    path.write_bytes(data + index + footer)


class PakV6(unittest.TestCase):
    def test_stored_and_multiblock_members(self):
        compressed = b'A' * 0x10000 + b'B' * 123
        files = [('stored.bin', b'hello', False), ('Content/Global.ushaderbytecode', compressed, True)]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'Game.pak'
            make_pak(path, files)
            self.assertIs(uepak.inline_shaders(path), False)
            pak = uepak.Pak(path)
            with pak.f:
                for name, raw, _ in files:
                    self.assertEqual(pak.read(name), raw)
                    self.assertTrue(uepak.source_digest(tmp, (pak, name), []))
                stored_digest = uepak.source_digest(tmp, (pak, 'stored.bin'), [])
            make_pak(path, [('stored.bin', b'world', False), *files[1:]])
            pak = uepak.Pak(path)
            with pak.f:
                self.assertNotEqual(uepak.source_digest(tmp, (pak, 'stored.bin'), []), stored_digest)

    def test_targeted_jobs_and_inline_oodle(self):
        raw = pixel(7)
        stream = bytes.fromhex('8c0600000a') + b'x' * 11
        cooked = struct.pack('<QI', len(raw), len(stream)) + stream
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'Game.pak'
            name = 'Content/First.uexp'
            make_pak(path, [(name, cooked, False), ('Content/Second.uexp', b'other', True),
                            ('Content/audio.dat', b'opaque', False)])
            files = [(str(path), path.name)]
            with patch.object(scan_jobs, 'map_sources', return_value={f'{path.name}#{name}#UEc', f'{path.name}#BNSH@0xa3d#var0'}):
                names = scan_jobs.ue_map_entries(files)
            self.assertEqual(names, {path.name: {name}})
            with contextlib.redirect_stdout(io.StringIO()):
                jobs, taken = shader_unreal.ue_legacy_jobs(files, names=names)
                full, _ = shader_unreal.ue_legacy_jobs(files, names={path.name: {'Content/Missing.uexp'}})
            self.assertEqual(taken, {str(path)})
            self.assertEqual([n for _, _, (_, members) in jobs for n in members], [name])
            self.assertEqual([n for _, _, (_, members) in full for n in members], [name, 'Content/Second.uexp'])
            shaders = []
            with patch.dict(shader_unreal._PAKS), patch.object(split_decoder, 'oodle_supposed', return_value=raw) as decode:
                try:
                    self.assertIsNone(shader_unreal.ue_legacy_shaders(str(path), path.name, (name,), shaders))
                finally:
                    shader_unreal._PAKS[str(path)].f.close()
                decode.assert_called_once_with(stream, len(raw))
            self.assertEqual([(label, stage) for label, stage, _, _ in shaders], [(f'/{path.name}#{name}#UEc', 'ps')])
