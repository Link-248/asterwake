"""The phone's archive count advances inside a large IoStore job."""
import contextlib
import io
import sys
import unittest
from unittest.mock import patch
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_split_shared as fixture  # noqa: E402
import split_decoder, time
from test_uepak_iostore import chunk_id, container


class ArchiveProgress(unittest.TestCase):
    def test_byte_progress_has_a_fixed_total_and_moves_between_blocks(self):
        case = fixture.PrepareShared()
        case.setUp()
        self.addCleanup(case.doCleanups)
        pak = case.rom / 'Game.pak'
        global_shader = fixture.inline(fixture.pixel(1))
        fixture.pak_file(pak, [('Engine/GlobalShaderCache-GLSL_SWITCH.bin', global_shader)])
        chunk = fixture.inline(fixture.pixel(2)).ljust(6 * 4096, b'\0')
        container(case.rom, 'pakchunk1-Switch.utoc', [(chunk_id(1, fixture.uepak.IO_EXPORT_BUNDLE), chunk)], compressed=True, block_size=4096)
        container(case.rom, 'pakchunk2-Switch.utoc', [(chunk_id(2, fixture.uepak.IO_EXPORT_BUNDLE), chunk)], compressed=True, block_size=4096)
        now, emitted = 0.0, []

        def decode(data, _):
            nonlocal now
            now += 0.25
            return zlib.decompress(data)

        class Output(io.StringIO):
            def write(self, text):
                if text.startswith('progress ') and ' archives ' in text:
                    emitted.append((now, text.split(maxsplit=6)))
                return super().write(text)

        with patch.object(sys, 'argv', case.argv), patch.object(time, 'monotonic', side_effect=lambda: now), \
             patch.object(split_decoder, 'oodle', side_effect=decode), contextlib.redirect_stdout(Output()):
            fixture.split_android.main()
        total = len(global_shader) + 2 * len(chunk)
        values = [int(line[1]) for _, line in emitted]
        self.assertEqual({int(line[2]) for _, line in emitted}, {total})
        self.assertEqual(values, sorted(values))
        self.assertEqual(values[-1], total)
        self.assertTrue(all(b - a >= 0.5 for (a, _), (b, _) in zip(emitted, emitted[1:])))
        first = [int(line[1]) for _, line in emitted if line[-1] == 'pakchunk1-Switch.utoc']
        self.assertTrue(all(line[4:6] == ['2', '3'] for _, line in emitted if line[-1] == 'pakchunk1-Switch.utoc'))
        self.assertGreaterEqual(sum(len(global_shader) < n < len(global_shader) + len(chunk) for n in first), 2)
