"""Stream version 2 shader libraries from synthetic pak members."""
import hashlib
import io
import json
import os
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
import tracemalloc
import unittest
from unittest.mock import patch

import lz4.block

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
import uepak
with patch.dict(os.environ, DM_GAME='0400245021D2C000'):
    import shader_program, shader_shared, shader_unreal


NAME = 'Global.ushaderbytecode'


def pak(path, data):
    def string(value):
        return struct.pack('<i', len(value) + 1) + value + b'\0'
    entry = struct.pack('<qqqi20xBI', 0, len(data), len(data), 0, 0, 0)
    index = string(b'../../../') + struct.pack('<i', 1) + string(NAME.encode()) + entry
    footer = struct.pack('<BIIQQ20x', 0, uepak.PAK_MAGIC, 4, len(entry) + len(data), len(index))
    with path.open('wb') as f:
        for part in (entry, data, index, footer):
            f.write(part)


def library(rows, payload):
    n = len(rows)
    return (struct.pack('<II20sI', 2, 1, b'map', n) + b'h' * (20 * n)
            + struct.pack('<6I', 1, 0, n, 0, 1, n)
            + b''.join(struct.pack('<QIIB', *row) for row in rows)
            + struct.pack('<I16sI', 1, b'preload', n) + struct.pack(f'<{n}I', *reversed(range(n)))
            + payload)


def shader(tag, code):
    ctl = bytearray(0x880)
    struct.pack_into('<I', ctl, 0, 0x98761234)
    struct.pack_into('<I', ctl, 0x704, len(code))
    return b'LSLG' + tag + struct.pack('<I', len(code)) + code + struct.pack('<I', len(ctl)) + ctl


def peak_bytes(call):
    tracemalloc.start()
    try:
        call()
        return tracemalloc.get_traced_memory()[1]
    finally:
        tracemalloc.stop()


class Lz4Archive(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.rom = self.root / 'rom'
        self.rom.mkdir()
        self.work = self.root / 'job'
        self.out = self.root / 'out'

    def job(self, data):
        pak(self.rom / 'Game.pak', data)
        return uepak.job(str(self.rom), 'unused', str(self.work))

    def prepare(self, uniq):
        path = str(self.rom / 'Game.pak')
        with patch.dict(os.environ, DM_SPLIT_RESUME=''):
            return shader_shared.shared_shaders(str(self.rom), 'unused', [(path, 'Game.pak')], str(self.out), '', uniq)

    def test_prepare_rows_match_for_pak_and_predecoded_copy(self):
        raw = shader(b'SP', shader_program.GFX_MAGIC + b'pixel' * 100)
        compressed = lz4.block.compress(raw, store_size=False)
        stored = shader(b'SV', shader_program.GFX_MAGIC + b'vertex')
        row = (len(stored) + 3, len(compressed), len(raw), 3)
        data = library([row, (0, len(stored), len(stored), 0), row], stored + b'gap' + compressed + b'tail')
        label = f'/ue_shaders/{NAME}'
        expected = shader_program.last_entries([shader_unreal.ue_record(label, 1, 0, stored), shader_unreal.ue_record(label, 2, 3, raw)])
        self.job(data)
        for copy in (False, True):
            with self.subTest(predecoded=copy):
                if copy: uepak.finish(str(self.work), str(self.out))
                uniq = {}
                self.assertEqual(self.prepare(uniq), {str(self.rom / 'Game.pak')})
                self.assertEqual(list(uniq.items()), list(expected.items()))

    def test_prepare_truncated_last_row(self):
        raw = shader(b'SP', shader_program.GFX_MAGIC + b'pixel' * 100)
        block = lz4.block.compress(raw, store_size=False)
        data = library([(0, len(raw), len(raw), 3), (len(raw), len(block), len(raw), 3)], raw + block)
        pak(self.rom / 'Game.pak', data[:-1])
        uniq = {}
        with self.assertRaisesRegex(SystemExit, r'Global\.ushaderbytecode: shader 1 ends early'):
            self.prepare(uniq)
        self.assertEqual(uniq, {})

    def test_prepare_peak_memory_does_not_grow_with_member(self):
        # Repeat one key to hold the retained output constant as the packed member grows.
        body_size = (64 << 10) - len(shader(b'SP', shader_program.GFX_MAGIC))
        body = (random.Random(1).randbytes(40 << 10) * 2)[:body_size]
        raw = shader(b'SP', shader_program.GFX_MAGIC + body)
        block = lz4.block.compress(raw, store_size=False)
        peaks = []
        for count in (64, 512):
            rows = [(i * len(block), len(block), len(raw), 3) for i in range(count)]
            pak(self.rom / 'Game.pak', library(rows, block * count))
            uniq = {}
            peaks.append(peak_bytes(lambda uniq=uniq: self.prepare(uniq)))
            last = shader_unreal.ue_record(f'/ue_shaders/{NAME}', count - 1, 3, raw)
            self.assertEqual(uniq, shader_program.last_entries([last]))
            print(f'\nPrepare, {count * len(raw) / 2**20:.0f} MiB decoded: {peaks[-1] / 2**20:.2f} MiB peak')
        self.assertLess(max(peaks), 3 << 20)
        self.assertLess(abs(peaks[1] - peaks[0]), 256 << 10)

    def test_mixed_rows_match_in_memory_output(self):
        raw = shader(b'SP', b'pixel' * 100)
        compressed = lz4.block.compress(raw, store_size=False)
        stored = shader(b'SV', b'vertex')
        row = (len(stored) + 3, len(compressed), len(raw), 3)
        data = library([row, (0, len(stored), len(stored), 0), row], stored + b'gap' + compressed + b'tail')
        expected = uepak.decoded_archive(data, uepak.lz4_shaders(data, uepak.archive(data)))
        [entry], requests = self.job(data)
        self.assertEqual((entry['compression'], entry['shaders'], entry['compressed'], requests), ('LZ4', 3, 0, 0))
        self.assertEqual((self.work / 'oodle.job').read_bytes(), struct.pack('<II', uepak.JOB_MAGIC, 0))
        self.assertEqual((self.work / 'archives' / NAME).read_bytes(), expected)
        self.assertEqual(uepak.finish(str(self.work), str(self.out)), [NAME])
        self.assertEqual((self.out / NAME).read_bytes(), expected)
        self.assertEqual(json.loads((self.out / 'sources.json').read_text()),
                         {NAME: dict(source=entry['source'], groups=[], decoded=hashlib.sha256(expected).hexdigest())})

    def test_other_codec_after_lz4_retains_original_and_job_order(self):
        raw = b'LSLG' + bytes(1024)
        block = lz4.block.compress(raw, store_size=False)
        other = b'\x8c\x0aother'
        data = library([(0, len(block), len(raw), 0), (len(block), len(other), 200, 3)], block + other)
        [entry], requests = self.job(data)
        self.assertEqual((entry['compression'], requests), ('Oodle', 2))
        self.assertEqual((self.work / 'archives' / NAME).read_bytes(), data)
        self.assertEqual((self.work / 'oodle.job').read_bytes(),
                         struct.pack('<4I', uepak.JOB_MAGIC, 2, len(block), len(raw)) + block
                         + struct.pack('<II', len(other), 200) + other)
        self.assertEqual(list((self.work / 'archives').iterdir()), [self.work / 'archives' / NAME])

    def test_record_limit_precedes_read_and_decode(self):
        for size, raw in ((65, 65), (1, 65), (65, 1)):
            data = library([(0, size, raw, 3)], bytes(size))
            with self.subTest(size=size, raw=raw), patch.object(uepak, 'MAX_SHADER_RECORD', 64, create=True):
                src = io.BytesIO(data)
                with self.assertRaisesRegex(ValueError, 'shader 0.*limit'):
                    list(shader_unreal.ue_records(data, NAME, lambda *_: self.fail('oversized shader reached decoder'), src=src))
                self.assertEqual(src.tell(), 0)
                with self.assertRaisesRegex(ValueError, 'shader 0.*limit'):
                    self.job(data)

    def test_repeated_oodle_extent_has_bounded_job_memory(self):
        payload = b'\x8c\x0a' + bytes(32 * 1024 - 2)
        count = 256
        data = library([(0, len(payload), 65536, 3)] * count, payload)
        peak = peak_bytes(lambda: self.job(data))
        self.assertLess(peak, 3 << 20)
        self.assertEqual((self.work / 'oodle.job').stat().st_size, 8 + count * (8 + len(payload)))

    def test_compressed_block_extents_checked_before_read(self):
        # A legacy block table uses absolute offsets before version 5.
        name, off, head = 'member', 16, 89
        def string(v): return struct.pack('<I', len(v) + 1) + v + b'\0'
        for first, second, size, space in [(0, 16, 32, 32), (0, 16, 14, 32), (16, 0, 32, 32),
                                           (0, 0, 32, 32), (-1, 16, 32, 32), (0, 32, 32, 32),
                                           (0, 16, 16, 32), (0, 16, 32, 31)]:
            valid = first == 0 and second == 16 and size in (14, 32) and space == 32
            with self.subTest(first=first, second=second, size=size, space=space):
                entry = (struct.pack('<qqqi20xi', off, size, 16, 4, 2) +
                         b''.join(struct.pack('<qq', off + head + s, off + head + s + 7) for s in (first, second)) +
                         struct.pack('<BI', 1, 8))
                neighbor = struct.pack('<qqqi20xBI', off + head + space, 1, 1, 0, 0, 0)
                member = bytes(off + head + space) + neighbor + b'x'
                index = string(b'/') + struct.pack('<i', 2) + string(name.encode()) + entry + string(b'next') + neighbor
                path = self.rom / 'Test.pak'
                path.write_bytes(member + index + struct.pack('<BIIQQ20x', 0, uepak.PAK_MAGIC, 4, len(member), len(index)))
                p = uepak.Pak(str(path))
                with patch.object(p, 'read_at', return_value=b'encoded') as read:
                    if valid: self.assertEqual(p.read(name, lambda b, n: bytes(n)), bytes(16))
                    else:
                        with self.assertRaisesRegex(ValueError, 'member'):
                            p.read(name, lambda b, n: bytes(n))
                        read.assert_not_called()
                p.f.close()

    def test_failed_batch_preserves_complete_generation(self):
        def data(value):
            return library([(0, 1, 1, 3)], bytes([value]))
        old = data(1)
        self.job(old)
        uepak.finish(str(self.work), str(self.out))
        manifest = (self.out / 'sources.json').read_bytes()
        [entry], _ = self.job(data(2))
        second = 'Second.ushaderbytecode'
        job = self.work / 'job.json'
        meta = json.loads(job.read_text())
        meta['archives'].append(dict(entry, name=second))
        job.write_text(json.dumps(meta))
        later = self.work / 'archives' / second
        later.write_bytes(data(3)[:-1])
        with self.assertRaises(ValueError):
            uepak.finish(str(self.work), str(self.out))
        self.assertEqual((self.out / NAME).read_bytes(), old)
        self.assertEqual((self.out / 'sources.json').read_bytes(), manifest)
        self.assertEqual(sorted(os.listdir(self.out)), sorted([NAME, 'sources.json']))
        later.write_bytes(data(3))
        uepak.finish(str(self.work), str(self.out))
        stamps = json.loads((self.out / 'sources.json').read_text())
        for name, payload in ((NAME, data(2)), (second, data(3))):
            self.assertEqual((self.out / name).read_bytes(), payload)
            self.assertEqual(stamps[name]['decoded'], hashlib.sha256(payload).hexdigest())

    @unittest.skipUnless(os.name == 'posix', 'directory exchange and process-death recovery')
    def test_interrupted_manifest_write_is_reaped_on_restart(self):
        old = library([(0, 1, 1, 3)], b'a')
        new = library([(0, 1, 1, 3)], b'b')
        self.job(old)
        uepak.finish(self.work, self.out)
        before = set(self.root.iterdir())
        manifest = (self.out / 'sources.json').read_bytes()
        self.job(new)
        code = """import os, sys
import uepak
def interrupt(stamps, file):
    file.write('{')
    file.flush()
    os._exit(77)
uepak.json.dump = interrupt
uepak.finish(*sys.argv[1:])
"""
        child = subprocess.run([sys.executable, '-c', code, self.work, self.out],
                               cwd=Path(uepak.__file__).parent)
        self.assertEqual(child.returncode, 77)
        self.assertEqual((self.out / NAME).read_bytes(), old)
        self.assertEqual((self.out / 'sources.json').read_bytes(), manifest)
        uepak.finish(self.work, self.out)
        self.assertEqual((self.out / NAME).read_bytes(), new)
        self.assertEqual(set(self.root.iterdir()), before)

    def test_oodle_finish_consumes_exactly_one_result_per_compressed_row(self):
        stored = b'stored'
        raw = b'LSLG-raw'
        payload = b'\x8c\x0a'
        row = (len(stored), len(payload), len(raw), 3)
        self.job(library([row, (0, len(stored), len(stored), 0), row], stored + payload))
        result = struct.pack('<I', len(raw)) + raw
        complete = struct.pack('<II', uepak.OUT_MAGIC, 2) + result * 2
        output = self.work / 'oodle.job.out'
        for malformed in (complete[:-1], complete + b'extra'):
            output.write_bytes(malformed)
            with self.assertRaises(ValueError):
                uepak.finish(self.work, self.out)
            self.assertFalse((self.out / 'sources.json').exists())
        output.write_bytes(complete)
        uepak.finish(self.work, self.out)
        expected = uepak.decoded_archive((self.work / 'archives' / NAME).read_bytes(), [raw, stored, raw])
        self.assertEqual((self.out / NAME).read_bytes(), expected)

    def test_truncated_input_and_work_copy(self):
        raw = b'LSLG' + bytes(1024)
        block = lz4.block.compress(raw, store_size=False)
        data = library([(0, len(block), len(raw), 0)], block)
        with self.assertRaisesRegex(ValueError, 'shader 0 ends early'):
            self.job(data[:-1])
        self.assertEqual(list((self.work / 'archives').iterdir()), [])
        self.job(data)
        path = self.work / 'archives' / NAME
        path.write_bytes(path.read_bytes()[:-1])
        with self.assertRaisesRegex(ValueError, 'decoded archive length'):
            uepak.finish(str(self.work), str(self.out))
        self.assertEqual(list(self.out.iterdir()), [])

    def test_interrupted_decode_preserves_previous_archive(self):
        raw = shader(b'SP', b'code')
        block = lz4.block.compress(raw, store_size=False)
        row = (0, len(block), len(raw), 3)
        data = library([row, row], block)
        previous = library([(0, len(raw), len(raw), 3)], raw)
        [entry], requests = self.job(previous)
        self.assertEqual((entry['compression'], requests), ('', 0))
        with patch.object(uepak, 'lz4_shader', side_effect=[raw, OSError('interrupted')]):
            with self.assertRaisesRegex(OSError, 'interrupted'):
                self.job(data)
        target = self.work / 'archives' / NAME
        self.assertEqual(list(target.parent.iterdir()), [target])
        self.assertEqual(target.read_bytes(), previous)

    def test_peak_memory_does_not_grow_with_payload(self):
        raw = b'LSLG' + random.Random(1).randbytes(16384) * 4
        block = lz4.block.compress(raw, store_size=False)
        for count in (64, 512):
            data = library([(i * len(block), len(block), len(raw), 3) for i in range(count)], block * count)
            pak(self.rom / 'Game.pak', data)
            def stream():
                [entry], n = uepak.job(str(self.rom), 'unused', str(self.work))
                self.assertEqual((entry['compression'], n), ('LZ4', 0))
                uepak.finish(str(self.work), str(self.out))
            peak = peak_bytes(stream)
            old = peak_bytes(lambda data=data: uepak.decoded_archive(data, uepak.lz4_shaders(data, uepak.archive(data))))
            self.assertGreaterEqual(old, count * len(raw))
            self.assertLess(peak, 4 << 20)
            self.assertEqual((self.out / NAME).stat().st_size, uepak.archive(data)['code'] + count * len(raw))
            print(f'\n{count} rows, {count * len(raw) / 2**20:.1f} MiB decoded: '
                  f'{peak / 2**20:.2f} MiB streaming peak, {old / 2**20:.2f} MiB in memory')


if __name__ == '__main__':
    unittest.main()
