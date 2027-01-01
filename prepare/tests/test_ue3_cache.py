"""Unreal Engine 3 shader caches (Batman: Arkham Knight), without game data: package chunks, shader records and the key mask (shader_key_skip)."""
import io
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch
import zlib

os.environ.setdefault('DM_GAME', '010015100B514000')
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import hashlib, scan_files, shader_key, shader_program, shader_unreal, split_config, split_decoder, ue3
from test_lzo1x import END, literals


def shader(seed, code_len=0x100):
    """A pixel shader: a code area (graphics header, SPH stage 5) and its 0x880-byte control section"""
    code = bytearray(code_len); code[:4] = shader_program.GFX_MAGIC; struct.pack_into('<I', code, 0x30, 5 << 10); code[0x80:0x84] = struct.pack('<I', seed)
    ctl = bytearray(0x880); ctl[:4] = shader_key.CTL_MAGIC; struct.pack_into('<I', ctl, 0x704, code_len); ctl[0x7d0:0x7e8] = bytes([seed & 0xff]) * 0x18
    return bytes(code), bytes(ctl)


def record(code, ctl, extra=False):
    """A cache record: u32 length, u32 code area length, u32 control length (one more u32 in the global cache), the code area, then the control section"""
    head = struct.pack('<III', len(code) + len(ctl) + 0x10, len(code), len(ctl)) + (b'\0\0\0\0' if extra else b'')
    return head + code + ctl


def package(body, block=0x40, compress=None):
    """An Unreal Engine 3 package of file version 864: a summary, then one compressed chunk of the body in blocks of `block` bytes"""
    blocks = [body[i:i + block] for i in range(0, len(body), block)]
    stored = [compress(b) if compress else b for b in blocks]
    chunk = ue3.UE3_TAG + struct.pack('<III', block, sum(map(len, stored)), len(body)) + b''.join(struct.pack('<II', len(s), len(b)) for s, b in zip(stored, blocks))
    summary = ue3.UE3_TAG + struct.pack('<HH', 864, 0x80e3) + b'summary.'
    return summary + chunk + b''.join(stored), summary


def chunk(*blocks, size=None):
    """Each block is (output length, bytes on disk)."""
    raw = sum(n for n, _ in blocks)
    data = b''.join(b for _, b in blocks)
    table = b''.join(struct.pack('<II', len(b), n) for n, b in blocks)
    return ue3.UE3_TAG + struct.pack('<III', size or blocks[0][0], len(data), raw) + table + data


def cooked(flags, *chunks, version=864):
    # TotalHeaderSize, folder, package flags, names/exports/imports, dependencies,
    # optional GUID and thumbnail offsets, GUID, a generation, engine and cooker versions.
    prefix = ue3.UE3_TAG + struct.pack('<HHIi', version, 0, 0, 5) + b'None\0'
    prefix += struct.pack('<I', 0x02000000) + bytes(28 + 12 * (version >= 623) + 4 * (version >= 584))
    prefix += bytes(16) + struct.pack('<6I', 1, 0, 0, 0, 1000, 7)
    prefix += struct.pack('<II', flags, len(chunks))
    tail = bytes(8)   # package source and no additional packages to cook
    offset = raw_at = len(prefix) + 16 * len(chunks) + len(tail)
    prefix = prefix[:8] + struct.pack('<I', offset) + prefix[12:]
    for part in chunks:
        raw, = struct.unpack_from('<I', part, 12)
        prefix += struct.pack('<IIII', raw_at, raw, offset, len(part))
        offset += len(part)
        raw_at += raw
    return prefix + tail + b''.join(chunks), prefix + tail


def lzo_block(data):
    # A 256-byte match at distance one, with literal runs on either side.
    pos = data.index(bytes(257), 19) + 1
    return len(data), literals(data[:pos]) + b'\x20\xdf\0\0' + literals(data[pos + 256:]) + END


def lzo_header(first, prefix):
    # Any first byte above 17 can start a literal run. The first few literals
    # can then look like another format's header. Finish with M3 at distance one.
    data = prefix.ljust(first - 17, b'K')
    return data + b'K' * 33, bytes([first]) + data + b'\x3f\0\0' + END


class Ue3CacheTests(unittest.TestCase):
    def setUp(self):
        self.real_skip = split_config.KEY_SKIP
        self.calls = []
        def fake_oodle(comp, n):   # raw bytes behind a block header and a quantum length
            self.calls.append(len(comp)); self.assertEqual(comp[:2], b'\x8c\x0a'); return comp[5:5 + n]
        self.oodle = fake_oodle

    def tearDown(self):
        split_config.KEY_SKIP = self.real_skip

    def test_package_tag_tells_ue3_from_ue4(self):
        self.assertTrue(ue3.ue3_package(ue3.UE3_TAG + struct.pack('<HH', 864, 0x80e3)))
        self.assertFalse(ue3.ue3_package(ue3.UE3_TAG + struct.pack('<i', -7)))   # Unreal Engine 4's legacy file version

    def test_chunks_zlib_stored_and_oodle(self):
        body = b''.join(record(*shader(i)) for i in range(3))
        for compress, oodle_calls in ((zlib.compress, 0), (None, 0), (lambda b: b'\x8c\x0a' + (len(b) - 1).to_bytes(3, 'big') + b, None)):
            self.calls.clear()
            d, summary = package(body, compress=compress)
            self.assertEqual(ue3.ue3_body(d, 'p.xxx', self.oodle), summary + body)
            if oodle_calls is not None: self.assertEqual(len(self.calls), oodle_calls)
            else: self.assertTrue(self.calls)

    def test_chunks_must_run_to_the_end(self):
        d, _ = package(record(*shader(1)))
        with self.assertRaisesRegex(SystemExit, 'no compressed chunk'):
            ue3.ue3_body(d + b'trailing', 'p.xxx', self.oodle)

    def test_lzo_shader_across_blocks_and_chunks(self):
        code, ctl = shader(34)
        body = (bytes(128) + record(code, ctl)).ljust(4096, b'\0')
        blocks = [lzo_block(body[i:i + 1024]) for i in range(0, len(body), 1024)]
        d, summary = cooked(2, chunk(*blocks[:2]), chunk(*blocks[2:]))
        self.assertEqual(ue3.ue3_body(d, 'cache.xxx', self.oodle), summary + body)
        with tempfile.TemporaryDirectory() as folder, patch.object(split_decoder, 'oodle') as host:
            path = Path(folder, 'cache.xxx')
            path.write_bytes(d)
            with patch.object(split_config, 'GENERIC', True):
                _, keys, _, extra = scan_files.scan_file((str(path), path.name))
            self.assertEqual(extra, {})
            self.assertEqual(list(keys), [shader_program.skey(ctl, code)])
            self.assertIn('#UE3@', next(iter(keys.values()))[0])
            host.assert_not_called()

    def test_summary_controls_lookalike_streams(self):
        # This is also an Oodle block header with a quantum of exactly 125 bytes.
        raw, data = lzo_header(0x8c, b'\x0a\0\0\x7c')
        for version in (576, 864):
            for flags in (2, 0x12, 0x22):
                d, summary = cooked(flags, chunk((len(raw), data)), version=version)
                self.assertEqual(ue3.ue3_body(d, 'p.xxx', self.oodle), summary + raw)
        self.assertEqual(self.calls, [])

    def test_size_and_offset_must_agree_before_using_the_flags(self):
        raw, data = lzo_header(0x8c, b'\x0a\0\0\x7c')
        d, summary = cooked(2, chunk((len(raw), data)))
        # Count, raw length, physical offset and physical size. Without a
        # reliable array, the two possible interpretations must stay unresolved.
        for offset in (-28, -20, -16, -12):
            broken = bytearray(d)
            broken[len(summary) + offset] ^= 1
            with self.subTest(offset=offset), self.assertRaisesRegex(SystemExit, 'ambiguous'):
                ue3.ue3_body(broken, 'p.xxx', self.oodle)
        self.assertEqual(self.calls, [])

    def test_zlib_flag_with_a_smaller_window_and_a_stored_block(self):
        raw = bytes(512)
        data = zlib.compress(raw, wbits=11)
        self.assertNotEqual(data[0], 0x78)
        tail = b'\x8c\x0a\x07\xff\xffA'
        d, summary = cooked(1, chunk((len(raw), data), (len(tail), tail)))
        self.assertEqual(ue3.ue3_body(d, 'p.xxx', self.oodle), summary + raw + tail)
        for size in (1, len(raw) - 1, len(raw) + 1):
            with self.assertRaisesRegex(ue3.BlockError, 'invalid zlib stream or length'):
                ue3.ue3_body(cooked(1, chunk((size, data)))[0], 'p.xxx', self.oodle)
        self.assertEqual(self.calls, [])

    def test_ambiguous_block_without_summary_is_unreadable(self):
        raw, data = lzo_header(0x8c, b'\x0a\0\0\x7c')
        d = ue3.UE3_TAG + struct.pack('<I', 864) + chunk((len(raw), data))
        for decoder in (ue3.lzo1x.decoder(), None):
            with patch.object(ue3.lzo1x, 'decoder', return_value=decoder), self.assertRaisesRegex(SystemExit, 'ambiguous.*flags.*unknown'):
                ue3.ue3_body(d, 'p.xxx', self.oodle)
        self.assertEqual(self.calls, [])
        d, summary = cooked(0x80, chunk((len(raw), data)))
        with patch.object(split_decoder, 'oodle', return_value=bytes(len(raw))) as host:
            self.assertEqual(ue3.ue3_body(d, 'p.xxx', host), summary + bytes(len(raw)))
            host.assert_called_once_with(data, len(raw))

    def test_custom_oodle_and_lzx_with_the_same_header(self):
        # A complete Mermaid quantum, even though the last bytes resemble an LZO end marker.
        data = b'\x8c\x0a\0\0\x02' + END
        part = chunk((32, data))
        d, _ = cooked(4, part)
        with self.assertRaisesRegex(SystemExit, 'LZX'):
            ue3.ue3_body(d, 'p.xxx', self.oodle)
        self.assertEqual(self.calls, [])
        d, summary = cooked(0x80, part)
        with patch.object(split_decoder, 'oodle', return_value=bytes(32)) as host:
            self.assertEqual(ue3.ue3_body(d, 'p.xxx', host), summary + bytes(32))
            host.assert_called_once_with(data, 32)
            host.side_effect = split_decoder.DecoderServiceError('service stopped')
            with self.assertRaisesRegex(split_decoder.DecoderServiceError, 'service stopped'):
                ue3.ue3_body(d, 'p.xxx', host)

    def test_oodle_under_the_flag_of_the_format_it_replaced(self):
        raw = bytes([7]) * 64
        stream = b'\x8c\x0a\x03\xff\xff\x07'   # one fill block
        for flags in (ue3.ZLIB, ue3.LZO):
            with self.subTest(flags=flags):
                d, summary = cooked(flags, chunk((64, stream)))
                host = Mock(return_value=raw)
                self.assertEqual(ue3.ue3_body(d, 'p.xxx', host), summary + raw)
                host.assert_called_once_with(stream, 64)
                self.assertTrue(ue3.oodle_package(io.BytesIO(d)))

    def test_missing_flags_and_literal_prefixes(self):
        # Even a complete zlib stream of the requested output length can be
        # just the start of the literal run. The stream must consume the block.
        for first, prefix in ((0x78, b'\x9c'), (0x78, zlib.compress(bytes(136))[1:]), (0x8c, b'\x0a'), (0xcc, b'\x06')):
            raw, data = lzo_header(first, prefix)
            summary = ue3.UE3_TAG + struct.pack('<I', 864)
            d = summary + chunk((len(raw), data))
            self.assertEqual(ue3.ue3_body(d, 'p.xxx', self.oodle), summary + raw)
        data = zlib.compress(bytes(256), wbits=11)
        self.assertEqual(ue3.ue3_body(chunk((256, data)), 'p.xxx', self.oodle), bytes(256))
        self.assertEqual(self.calls, [])

    def test_whole_file_chunk(self):
        raw, data = lzo_header(0x78, b'\x9c')
        for size in (256, 0x8000, 0x20000):
            part = chunk((len(raw), data), size=size)
            self.assertTrue(ue3.ue3_package(part[:16]))
            self.assertEqual(ue3.ue3_body(part, 'p.xxx', self.oodle), raw)

    def test_unknown_lzx_and_bad_lzo_never_ask_the_host(self):
        data = bytes(range(20))
        for flags in (2, 4, 0x100):
            d, _ = cooked(flags, chunk((80, data)))
            with self.assertRaisesRegex(SystemExit, rf'p\.xxx: .*{flags:#x}.*{data[:16].hex(" ")}'):
                ue3.ue3_body(d, 'p.xxx', self.oodle)
        self.assertEqual(self.calls, [])

    def test_no_directory_requires_a_whole_stream(self):
        for data in (b'zip', b'\x8c\x0a\0\0\x20short', b'\x8c\x0a\0\0\x01more', b'\x78\x9cbad'):
            d, _ = package(bytes(32), compress=lambda _, value=data: value)
            with self.assertRaisesRegex(SystemExit, 'unknown UE3 compression, flags unknown'):
                ue3.ue3_body(d, 'p.xxx', self.oodle)
        self.assertEqual(self.calls, [])

    def test_survey_counts_oodle_packages_only(self):
        import profile_guess
        raw, data = lzo_header(0x8c, b'\x0a\0\0\x7c')
        fill = b'\x8c\x0a\x07\xff\xffA'
        with (tempfile.TemporaryDirectory() as folder,
              patch.object(profile_guess, 'nso', return_value=(b'',)),
              patch.object(profile_guess.nso_syms, 'dynsyms', return_value=[])):
            rom = Path(folder)
            (rom / 'lzo.xxx').write_bytes(cooked(2, chunk((len(raw), data)))[0])
            (rom / 'stored.xxx').write_bytes(cooked(0x80, chunk((len(fill), fill)))[0])
            (rom / 'lzx.xxx').write_bytes(cooked(4, chunk((32, fill)))[0])
            (rom / 'unknown.xxx').write_bytes(cooked(0x80, chunk((32, b'\x8c?')))[0])
            (rom / 'no_flags.xxx').write_bytes(package(raw, block=len(raw), compress=lambda _: data)[0])
            self.assertFalse(profile_guess.build_sources(rom, rom, [])['oodle_packs'][0])
            with patch.object(ue3.lzo1x, 'decoder', return_value=None):
                self.assertFalse(profile_guess.build_sources(rom, rom, [])['oodle_packs'][0])
            (rom / 'oodle.xxx').write_bytes(cooked(0x80, chunk((32, fill)))[0])
            (rom / 'mixed.xxx').write_bytes(cooked(0x80, chunk((4096, bytes(4096)), (16, fill)))[0])
            (rom / 'whole.xxx').write_bytes(chunk((32, fill), size=0x20000))
            present, why = profile_guess.build_sources(rom, rom, [])['oodle_packs']
            self.assertTrue(present)
            self.assertTrue(why.startswith('3 Unreal Engine 3 package'), why)

    def test_survey_reads_only_the_oodle_headers(self):
        class Trace(io.BytesIO):
            total = 0
            def read(self, n=-1):
                data = super().read(n)
                self.total += len(data)
                return data

        # One stored Oodle quantum followed by a fill. Its second header is
        # well outside the survey's prefix and the first UE3 chunk is stored.
        data = b'\xcc\x06' + bytes(0x40000) + b'\x0c\x0a\x07\xff\xffA'
        first = chunk((128, bytes(128)))
        package_data, _ = cooked(0x80, first, chunk((0x40040, data)))
        stream = Trace(package_data)
        self.assertTrue(ue3.oodle_package(stream))
        self.assertLessEqual(stream.total, 0x1000 + 5)
        self.assertFalse(ue3.oodle_package(Trace(package_data[:-6])))
        self.assertFalse(ue3.oodle_package(Trace(package_data[:-1])))
        self.assertFalse(ue3.oodle_package(Trace(ue3.UE3_TAG)))
        other = Trace(bytes(4096))
        self.assertFalse(ue3.oodle_package(other))
        self.assertEqual(other.total, 16)

    def test_survey_uses_the_directory_beyond_the_prefix(self):
        fill = b'\x8c\x0a\x07\xff\xffA'
        parts = [chunk((128, fill))] * 260
        for flags, expected in ((0x80, True), (4, False)):
            data, summary = cooked(flags, *parts)
            self.assertGreater(len(summary), 4096)
            self.assertEqual(ue3.oodle_package(io.BytesIO(data)), expected)
        self.assertFalse(ue3.oodle_package(io.BytesIO(cooked(0x80, parts[0])[0][:-1])))
        # A small block size looks like a file version. Only the whole file's
        # length agrees with the fully compressed wrapper, not the prefix's.
        whole = chunk((4096, bytes(4096)), (32, fill))
        self.assertTrue(ue3.oodle_package(io.BytesIO(whole)))

    def test_records_of_both_caches(self):
        shaders = [shader(i, 0x100 + 0x80 * (i % 2)) for i in range(4)]
        d = b'BMSG' + b'\0' * 12 + b''.join(record(c, k, extra=i % 2 == 0) for i, (c, k) in enumerate(shaders))
        got = shader_unreal.ue3_shaders(d, 'g.bin')
        self.assertEqual([(st, ctl, code) for _, st, ctl, code in got], [('ps', k, c) for c, k in shaders])
        self.assertTrue(all('#UE3@' in w for w, *_ in got))   # single-stage programs (separable_pairs)

    def test_key_skip_masks_the_compile_information(self):
        (c1, k1), (_, k2) = shader(1), shader(2)
        k2 = k1[:0x7d0] + k2[0x7d0:0x7e8] + k1[0x7e8:]   # the same section but its compile information
        split_config.KEY_SKIP = (0, 0)
        self.assertNotEqual(shader_program.skey(k1, c1), shader_program.skey(k2, c1))
        self.assertFalse(shader_program.same_shader((k1, c1), (k2, c1)))
        split_config.KEY_SKIP = (0x7d0, 0x18)
        self.assertEqual(shader_program.skey(k1, c1), shader_program.skey(k2, c1))
        self.assertTrue(shader_program.same_shader((k1, c1), (k2, c1)))
        self.assertEqual(shader_program.skey(k1, c1), hashlib.sha256(k1[:0x7d0] + bytes(0x18) + k1[0x7e8:] + c1).hexdigest()[:16])


if __name__ == '__main__':
    unittest.main()
