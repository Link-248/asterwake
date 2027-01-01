"""Synthetic Unreal packages and an isolated Android preparation with a private profile."""
import contextlib
import hashlib
import io
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'prepare/tests'), str(REPO / 'app/tests')]; import prepare  # noqa: F401 (its folders)
from test_nup import npdm
from test_uepak_iostore import GROUP, chunk_id, container, library
import split_android
with patch.dict(os.environ, DM_GAME='0400245021D2C000'):
    import scan_cache, shader_key, shader_program, split_config, split_decoder
import uepak


def pixel(seed):
    ctl = bytearray(0x880)
    ctl[:4] = shader_key.CTL_MAGIC
    code = shader_program.GFX_MAGIC + bytes([seed]) * 256
    struct.pack_into('<I', ctl, 0x704, len(code))
    return b'LSLGSP' + inline(code) + inline(ctl)


def sage(stage, code=bytes(256)):
    ctl = bytearray(0xd8)
    ctl[:8] = uepak.CTL_NVN2
    struct.pack_into('<I', ctl, 0x44, len(code))
    ctl[0x56] = stage
    if stage == 5: struct.pack_into('<3I', ctl, 0x58, 32, 1, 1)
    return b'Global/Test\0' + inline(code) + inline(ctl)


def archive(raw, *, frequency=3, stored=None):
    data = raw if stored is None else stored
    return (struct.pack('<III', 2, 0, 1) + bytes(20) + struct.pack('<II', 0, 1) +
            struct.pack('<QIIBII', 0, len(data), len(raw), frequency, 0, 0) + data)


def shared(root, name, lib, raw, compressed=False):
    stored = zlib.compress(raw) if compressed else raw
    return container(root, name, [(lib, library([(GROUP, raw, stored)])), (GROUP, stored)], compressed=compressed)


def pak_file(path, entries, *, mount=b'../../../', listed=None, key=None, compressed=()):
    # Stored version-11 members, a full directory and the encoded index.
    def u32(*v): return struct.pack(f'<{len(v)}I', *v)
    def string(v): return u32(len(v) + 1) + v + b'\0'
    def block(v):
        if key is None: return v
        from test_uepak_key import aes_encrypt
        return aes_encrypt(key, v + bytes(-len(v) % 16))
    data, encoded = bytearray(), bytearray()
    directory = u32(1) + string(b'') + u32(len(entries) if listed is None else listed)
    for name, body in entries:
        directory += string(name.encode()) + u32(len(encoded))
        enc = int(key is not None) << 22
        if name in compressed:
            packed = zlib.compress(body)
            encoded += u32(7 << 29 | 1 << 23 | enc | 1 << 6, len(data), len(body), len(packed))
            if enc: encoded += u32(len(packed))
            data += bytes(73) + block(packed)
        else:
            encoded += u32(3 << 30 | enc, len(data), len(body))
            data += bytes(53) + block(body)
    doff = len(data)
    data += block(directory)
    index = (string(mount) + u32(len(entries)) + bytes(8) + u32(0, 1) + struct.pack('<QQ', doff, len(directory))
             + bytes(20) + u32(len(encoded)) + encoded + u32(0))
    footer = bytes(16) + bytes([int(key is not None)]) + u32(uepak.PAK_MAGIC, 11) + struct.pack('<QQ', len(data), len(index))
    path.write_bytes(data + block(index) + footer + bytes(20) + b'Oodle' + bytes(155))


def inline(raw): return struct.pack('<I', len(raw)) + raw


def hashes(n): return hashlib.sha1(b'shader').digest() * n   # (a table of zeros is no table: uepak.shader_map_entries)


def shader_table(rows):
    count = struct.pack('<I', len(rows))
    return count + hashes(len(rows)) + count + b''.join(
        inline(code) + struct.pack('<IB', len(raw), *(fr or [3])) for code, raw, *fr in rows)


def packed(raw, kind=6):
    """A made-up Oodle stream: the block and quantum headers of a real one (uepak.oodle_stream), around zlib data"""
    data = zlib.compress(raw)
    return bytes((0x8c, kind)) + (len(data) - 1).to_bytes(3, 'big') + bytes(3 * (kind >> 7)) + data


def unpacked(code): return zlib.decompress(code[8 if code[1] >> 7 else 5:])


def zen(cls, payload, declared=None):
    head = bytearray(144)
    struct.pack_into('<II', head, 0, 0, len(head))
    struct.pack_into('<5I', head, 24, 48, 48, 48, 120, 136)
    class_id = 1 << 62 | uepak.city64(('/script/engine/' + cls).encode('utf-16-le')) & ((1 << 62) - 1)
    struct.pack_into('<Q', head, 56, len(payload) if declared is None else declared)
    struct.pack_into('<Q', head, 80, class_id)
    struct.pack_into('<4I', head, 120, 0, 0, 0, 1)
    return head + payload


class PackageCase(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.rom = self.root / 'romfs'
        self.rom.mkdir()
        exe = self.root / 'exefs'
        exe.mkdir()
        self.main = exe / 'main'
        self.main.write_bytes(b'NSO0' + bytes(252))
        title = '0100ACED00001000'
        (exe / 'main.npdm').write_bytes(npdm(int(title, 16)))
        self.profile = self.root / 'games' / title
        self.profile.mkdir(parents=True)
        bid = '00' * 16
        (self.profile / 'game.tsv').write_text(
            f'title_id\t{title}\nprovisional\t1\nsource_build\tmain={bid}\nbuild\tv0\t1.0.0\tmain={bid}\n'
            f'survey_revision\t{split_android.android_profile.generator_revision()}\n'
            'modules\tmain\ngraphics\tunknown\nshader_groups\t\nshader_note\tsynthetic\n')
        self.enterContext(patch.dict(os.environ, J='1', DM_GAME=title, DM_GAMES_FIRST='1',
                                      DM_GAMES_DIR=str(self.profile.parent), DM_SPLIT_RESUME=str(self.root / 'resume'),
                                      DM_UE_SHADERS=str(self.root / 'ue_shaders'), NX_PACK_VERSION='0', DM_SPLIT_DUMP=''))
        self.enterContext(patch.object(split_config, 'GAME', split_android.game.load()))
        # These scans change packages and profiles. Reader source invalidation runs in test_split_resume.
        self.enterContext(patch.object(scan_cache, 'digest_sources', lambda: [split_config.GAME.table('game.tsv')]))
        self.enterContext(patch.object(sys, 'platform', 'android'))
        self.enterContext(patch.object(split_decoder, '_PROBE_DECODER', True, create=True))
        self.strict_decode = split_decoder.oodle
        self.decode = self.enterContext(patch.object(split_decoder, 'oodle', side_effect=lambda data, n: zlib.decompress(data)))
        self.pkg = self.root / 'pkg'
        self.argv = ['split_android.py', str(self.rom), str(self.main), str(self.pkg),
                     *[str(self.root / n) for n in split_android.TABLES]]
        self.marker = self.profile / 'split.tsv'

    def publish(self, dlc=None):
        with patch.object(sys, 'argv', self.argv + ([str(dlc)] if dlc else [])), contextlib.redirect_stdout(io.StringIO()) as self.log:
            split_android.main()
        return list(split_android.records(self.profile / 'shader_map.tsv'))[1:]

    def predecode(self, root, out):
        work = self.root / 'desktop'
        entries, n = uepak.job(str(root), str(self.main), str(work), decode=lambda data, n: zlib.decompress(data))
        self.assertEqual(n, 0)
        uepak.finish(str(work), str(out))
        return entries

    def global_and_inline(self):
        pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', inline(pixel(1)))])
        return container(self.rom, 'Game.utoc', [(chunk_id(7, 1), inline(pixel(2)))])

    def lost_shader(self, reads, name):
        """One shader (seed 1) reads, and name does not: refused as a whole, and published short of that one alone where that is asked for."""
        with self.assertRaisesRegex(SystemExit, 'complete shader survey: 1 unreadable.*' + name): self.publish()
        self.assertFalse(self.marker.exists())
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'): self.assertEqual({r[3] for r in self.publish()}, reads)
        self.assertIn('unreadable\t1\n', self.marker.read_text())
        self.marker.unlink()
