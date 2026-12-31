"""Run a serial Prepare split over the worker protocol with a synthetic Unreal pak."""
import contextlib
import io
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch
import launcher_src

sys.path[:0] = [str(Path(__file__).resolve().parents[2] / 'prepare/tests'), str(Path(__file__).resolve().parents[2] / 'app/tests')]
from test_split_shared import archive, packed, pak_file, pixel, shader_table, split_android
import scan_jobs, shader_program, shader_split, shader_unreal, split_config, split_decoder
from test_unoodle import build, LOAD

GAME_WORKER = """
import struct, sys
raw = open(sys.argv[1], 'rb').read()
src, dst = sys.stdin.buffer, sys.stdout.buffer
count = 0
while head := src.read(16):
    size, n = struct.unpack('<QQ', head)
    assert len(src.read(size)) == size and len(raw) == n
    dst.write(struct.pack('<Q', n) + raw)
    dst.flush()
    count += 1
print(f'[dm] DM_OODLE_SERVE: {count} requests, 0 failed', file=sys.stderr)
"""


class NativeSplit(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.lib, _ = build(tmp.name, True)

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.rom = self.root / 'romfs'
        self.rom.mkdir()
        profile = self.root / 'profile'
        profile.mkdir()
        (profile / 'game.tsv').write_text('modules\tmain\n')
        self.game = split_android.game.Game(profile)
        main = self.root / 'main'
        main.write_bytes(b'NSO0' + bytes(252))
        self.outputs = [self.root / n for n in split_android.TABLES]
        args = ['split', str(self.rom), str(main), str(self.root / 'pkg'), *map(str, self.outputs)]
        self.enterContext(patch.object(sys, 'argv', args))
        self.enterContext(patch.object(sys, 'platform', 'android'))
        self.enterContext(patch.object(split_config, 'GAME', self.game))
        self.enterContext(patch.object(split_decoder, '_PROBE_DECODER', True))
        self.enterContext(patch.object(split_decoder, 'possible_decoder', return_value=True))
        self.enterContext(patch.dict(os.environ, J='1', DM_SPLIT_TARGETED='0', DM_OODLE_SOCKET='test', NX_PACK_VERSION='0',
                                    DM_OODLE_OOZ_LIB=str(self.lib), DM_SPLIT_RESUME=str(self.root / 'scan')))
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))
        self.raw = pixel(1)
        self.reference = self.root / 'record'
        self.reference.write_bytes(self.raw)
        self.pak(self.raw)
        shader_split.main()
        for path in self.outputs:
            self.game.table(path.name).write_bytes(path.read_bytes())
            path.unlink()

        self.starts = []
        self.processes = []
        self.enterContext(patch.dict(sys.modules, _dm_pack=Mock(start_oodle=self.start)))
        def connect(sock, address):
            self.assertEqual(address, '\0test')
            with self.client: os.dup2(self.client.fileno(), sock.fileno())
        self.enterContext(patch.object(socket.socket, 'connect', connect))
        self.enterContext(patch.object(socket, 'SO_PEERCRED', 17, create=True))
        self.enterContext(patch.object(socket.socket, 'getsockopt',
                                      return_value=struct.pack('iII', 0, os.getuid(), os.getgid())))
        self.addCleanup(self.reap)

    def pak(self, data):
        body = bytearray(archive(self.raw))
        at = len(body) - len(self.raw)
        struct.pack_into('<I', body, at - struct.calcsize('<IIBII'), len(data))
        body[at:] = data
        pak_file(self.rom / 'Game.pak', [('Global.ushaderbytecode', body)])

    def start(self, modules, stamp, log):
        self.starts.append(modules or 'native')
        if not modules:
            self.assertEqual(stamp, str(self.lib))
            cmd = [sys.executable, '-I', '-c', LOAD, stamp]
        else:
            cmd = [sys.executable, '-I', '-c', GAME_WORKER, self.reference]
            self.assertFalse(any(path.exists() for path in self.outputs))
        self.client, peer = socket.socketpair()
        with peer:
            self.processes.append(subprocess.Popen(cmd, stdin=peer, stdout=peer, stderr=log))

    def reap(self):
        for proc in self.processes:
            try: proc.wait(5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                self.fail('decoder did not exit on EOF')

    def run_split(self):
        shader_split.main()
        for path in self.outputs:
            self.assertEqual(path.read_bytes(), self.game.table(path.name).read_bytes())

    def test_verified_native_output(self):
        self.pak(b'\xcc\x0a' + self.raw)
        self.run_split()
        self.assertEqual(self.starts, ['native'])

    def test_native_inline_scan_needs_no_decoder_in_main(self):
        table = shader_table([(packed(self.raw), self.raw)])
        found = []
        with patch.object(split_decoder, '_PROBE_DECODER', False), patch.object(split_decoder, '_OOZ', object()), \
             patch.object(split_decoder, 'oodle_supposed', return_value=self.raw) as ask:
            shader_unreal.ue_inline_shaders(table, 'Global.ushaderbytecode', found, 'global')
        ask.assert_called_once()
        self.assertEqual(len(found), 1)

    def test_export_without_oodle_does_not_probe_unknown_compression(self):
        table = shader_table([(b'unknown compression', self.raw)])
        with patch.object(split_decoder, '_PROBE_DECODER', False), patch.object(split_decoder, '_OOZ', object()), \
             patch.object(split_decoder, 'oodle_supposed', return_value=None) as ask:
            shader_unreal.ue_inline_shaders(table, 'export', [], 'export')
        ask.assert_not_called()

    def test_different_shader_restarts_and_remembers(self):
        self.pak(b'\xcc\x0c' + pixel(2))
        compare = scan_jobs.profile_differs
        def with_scan_state(*args):
            shader_program._BYTES[b'native'] = b'native'
            shader_program.BAHS_VAR['native'] = 'native'
            return compare(*args)
        with patch.dict(shader_program._BYTES), patch.dict(shader_program.BAHS_VAR), \
             patch.object(shader_split, 'profile_differs', side_effect=with_scan_state):
            self.run_split()
            self.assertNotIn(b'native', shader_program._BYTES)
            self.assertNotIn('native', shader_program.BAHS_VAR)
        self.assertEqual(self.starts, ['native', 'main'])
        self.assertTrue((self.root / 'scan/ooz.refused').is_file())
        for path in self.outputs: path.unlink()
        # Change the supplier so the repeated split has to request the stream again.
        self.pak(b'\xcc\x06' + pixel(3))
        self.run_split()
        self.assertEqual(self.starts, ['native', 'main', 'main'])

    def test_refusal_retries(self):
        self.pak(b'bad header')
        self.run_split()
        self.assertEqual(self.starts, ['native', 'main'])

    def test_worker_exit_retries(self):
        self.pak(b'\xcc\x06' + self.raw)
        with patch(f'{__name__}.LOAD', 'import sys; sys.exit(3)'): self.run_split()
        self.assertEqual(self.starts, ['native', 'main'])

    def test_cached_native_rows_still_need_matching_tables(self):
        self.pak(b'\xcc\x06' + self.raw)
        self.run_split()
        for path in self.outputs: path.unlink()
        # The same dump now has a reference for a different shader. All native groups are cached.
        self.game.table('shader_facts.tsv').write_text('different facts\n')
        shader_split.main()
        self.assertEqual(self.starts, ['native', 'main'])

    def test_targeted_mismatch_uses_game_decoder(self):
        self.pak(b'\xcc\x06' + pixel(2))
        with patch.dict(os.environ, DM_SPLIT_TARGETED='1'), patch.object(scan_jobs, 'profile_files', return_value=(set(), None)):
            self.run_split()
        self.assertEqual(self.starts, ['native', 'main'])

    def test_interrupt_does_not_retry(self):
        self.pak(b'\xcc\x06' + self.raw)
        with patch.object(shader_split, 'profile_differs', side_effect=KeyboardInterrupt), self.assertRaises(KeyboardInterrupt):
            shader_split.main()
        self.assertEqual(self.starts, ['native'])
        self.assertFalse(any(path.exists() for path in self.outputs))

    def test_resume_without_decoder_summary_retries_once_with_game(self):
        self.pak(b'\xcc\x06' + self.raw)
        with patch.object(shader_split, 'profile_differs', side_effect=KeyboardInterrupt), self.assertRaises(KeyboardInterrupt):
            shader_split.main()
        resume = self.root / 'scan'
        self.assertTrue((resume / 'decoder.active').is_file())
        self.assertTrue(list((resume / 'shared').glob('*/*.pkl')))
        self.run_split()
        self.assertEqual(self.starts, ['native', 'main'])
        self.assertFalse((resume / 'ooz.used').exists())
        self.assertFalse((resume / 'ooz.refused').exists())

    def test_failed_game_retry_does_not_publish_or_remember_refusal(self):
        self.pak(b'bad header')
        with patch(f'{__name__}.GAME_WORKER', 'import sys; sys.exit(3)'), self.assertRaises(split_decoder.DecoderServiceError):
            shader_split.main()
        self.assertEqual(self.starts, ['native', 'main'])
        self.assertFalse(any(path.exists() for path in self.outputs))
        self.assertFalse((self.root / 'scan/ooz.refused').exists())

    def test_unused_decoder_does_not_require_matching_tables(self):
        self.game.table('shader_map.tsv').write_text('different map\n')
        shader_split.main()
        self.assertEqual(self.starts, [])
        self.assertNotEqual(self.outputs[0].read_text(), 'different map\n')

    def test_explicit_empty_uses_game(self):
        self.pak(b'\xcc\x06' + self.raw)
        with patch.dict(os.environ, DM_OODLE_OOZ_LIB=''): self.run_split()
        self.assertEqual(self.starts, ['main'])

    def test_no_reference_uses_game(self):
        self.game.table('shader_map.tsv').unlink()
        self.pak(b'bad header')
        shader_split.main()
        self.assertEqual(self.starts, ['main'])


class PhoneBuild(unittest.TestCase):
    def test_packaged_default_and_override(self):
        root = Path(__file__).resolve().parents[2]
        gradle = (root / 'app/build.gradle').read_text()
        targets = next(line for line in gradle.splitlines() if 'targets(' in line)
        self.assertIn("'unoodle'", targets)
        host = (root / 'platform/android/host/CMakeLists.txt').read_text()
        self.assertIn('add_subdirectory(${TP}/ooz', host)
        rules = (root / 'third_party/ooz/CMakeLists.txt').read_text()
        self.assertIn('add_library(unoodle SHARED kraken.cpp unoodle.cpp)', rules)
        self.assertIn('-fno-strict-aliasing -fwrapv -fno-strict-overflow', rules)
        service = (launcher_src.APP / 'ondevice/java/dev/nxnative/android/PackService.java').read_text()
        self.assertLess(service.index('setenv("DM_OODLE_OOZ_LIB", "libunoodle.so")'),
                        service.index('File envFile = new File(od, "env.txt")'))
