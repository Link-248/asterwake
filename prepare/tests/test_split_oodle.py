"""Prepare's decoder handoff and Unreal archive path, with synthetic records only."""
import contextlib
import io
import os
from pathlib import Path
import socket
import struct
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import MagicMock, Mock, patch
import zlib

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: E702 (its folders)
import android_oodle
with patch.dict(os.environ, DM_GAME='01007BB017812000'):
    import scan_cache, shader_key, shader_program, shader_shared, shader_split, shader_unreal, split_decoder, ue3, uepak


class SplitDecoder(unittest.TestCase):
    def test_build_and_module_order(self):
        g = Mock()
        g.words.return_value = ['main', 'subsdk0', 'sdk']   # this build has no subsdk0
        with tempfile.TemporaryDirectory() as td, patch.dict(os.environ, NX_PACK_VERSION='65536'):
            main = Path(td) / 'main'
            for path, build in (main, 0x11), (main.parent / 'sdk', 0x33): path.write_bytes(bytes(0x40) + bytes([build]) * 0x20 + bytes(0xa0))
            self.assertEqual(android_oodle.decoder_profile(g, main), ('main sdk', 'v65536\tmain=' + '11' * 16 + '\tsdk=' + '33' * 16))

    def test_socket_split_starts_once_and_finishes_at_eof(self):
        # Darwin has neither Linux abstract addresses nor SO_PEERCRED. Substitute connection
        # establishment, and use a real Unix stream for both requests, both replies and EOF.
        bridge = Mock()
        with contextlib.ExitStack() as stack:
            client, host = socket.socketpair()
            stack.enter_context(client)
            stack.enter_context(host)
            client.settimeout(2)
            host.settimeout(2)
            sock = MagicMock(wraps=client)
            sock.connect.side_effect = lambda address: self.assertEqual(address, '\0nxoodle.test')
            sock.getsockopt.return_value = struct.pack('iII', os.getpid(), os.getuid(), os.getgid())
            stack.enter_context(patch.object(socket, 'socket', return_value=sock))
            stack.enter_context(patch.object(socket, 'SO_PEERCRED', 17, create=True))
            stack.enter_context(patch.dict(sys.modules, _dm_pack=bridge))
            stack.enter_context(patch.dict(os.environ, DM_OODLE_SOCKET='nxoodle.test', DM_LOG='all'))
            stack.enter_context(patch.object(sys, 'platform', 'android'))
            stack.enter_context(patch.object(sys, 'argv', ['split', 'romfs', 'main']))
            stack.enter_context(patch.object(android_oodle, 'decoder_profile', return_value=('main sdk', 'stamp')))
            def start(modules, build, fd):
                self.assertEqual((modules, build), ('main sdk', 'stamp'))
                os.write(fd, b'current host diagnostics\n[dm] DM_OODLE_SERVE: 2 requests, 1 failed\n')
            bridge.start_oodle.side_effect = start
            host.sendall(struct.pack('<QQ', 0, 3) + b'raw')
            host.shutdown(socket.SHUT_WR)
            def run(_):
                bridge.start_oodle.assert_not_called()
                self.assertIsNone(split_decoder.oodle_supposed(b'probe', 7))
                split_decoder._OODLE[0].shown -= 3
                self.assertEqual(split_decoder.oodle(b'zip', 3), b'raw')
            stack.enter_context(patch.object(shader_split, 'split', side_effect=run))
            with contextlib.redirect_stdout(io.StringIO()) as out: shader_split.main()
            bridge.start_oodle.assert_called_once()
            sock.connect.assert_called_once()
            sock.getsockopt.assert_called_once_with(socket.SOL_SOCKET, socket.SO_PEERCRED, 12)
            self.assertIn("starting the game's archive decoder", out.getvalue())
            self.assertIn('reading compressed game files (2 decoder requests)', out.getvalue())
            self.assertIn('current host diagnostics', out.getvalue())
            self.assertIn('decoder 2 replies, 8 bytes in, 3 bytes out', out.getvalue())
            self.assertIsNone(split_decoder._OODLE)
            with host.makefile('rb') as requests:
                self.assertEqual(requests.read(), struct.pack('<QQ', 5, 7) + b'probe' + struct.pack('<QQ', 3, 3) + b'zip')

    def test_interrupted_split_closes_without_waiting_for_a_decoder_reply(self):
        client, peer = socket.socketpair()
        with client, peer:
            client.setblocking(False)   # a wait for an answer would raise; the service is still busy
            decoder = android_oodle.Decoder.__new__(android_oodle.Decoder)
            decoder.sock, decoder.gone = client, False
            decoder.close(interrupted=True)
            self.assertEqual(peer.recv(1), b'')

    def test_foreign_socket_peer_never_receives_a_request(self):
        peer = Mock()
        peer.getsockopt.return_value = struct.pack('iII', 123, os.getuid() + 1, 0)
        with patch.dict(sys.modules, _dm_pack=Mock()), patch.dict(os.environ, DM_OODLE_SOCKET='nxoodle.test'), \
             patch.object(sys, 'platform', 'android'), patch.object(sys, 'argv', ['split', 'romfs', 'main']), \
             patch.object(android_oodle, 'decoder_profile', return_value=('main', '')), \
             patch.object(socket, 'socket', return_value=peer), patch.object(socket, 'SO_PEERCRED', 17, create=True), \
             patch.object(split_decoder, 'stage'), self.assertRaisesRegex(split_decoder.DecoderServiceError, r'^\[RED\].*another UID'):
            split_decoder.oodle(b'zip', 3)
        peer.sendall.assert_not_called()
        peer.close.assert_called_once()
        self.assertIsNone(split_decoder._OODLE)

    def test_dead_service_and_speculative_no_decoder(self):
        for reply in (b'', b'x', struct.pack('<Q', 8) + b'short'):
            with self.subTest(reply=reply), tempfile.TemporaryFile() as err:
                client, host = socket.socketpair()
                self.addCleanup(client.close)
                self.addCleanup(host.close)
                host.sendall(reply)
                host.shutdown(socket.SHUT_WR)
                p = android_oodle.Decoder.__new__(android_oodle.Decoder)
                p.sock, p.gone, p.last_log, p.requests = client, False, None, 0
                with patch.object(sys, 'platform', 'android'), patch.object(split_decoder, '_OODLE', (p, err)):
                    with self.assertRaisesRegex(split_decoder.DecoderServiceError, r'^\[RED\] archive decoder service'):
                        shader_unreal.ue_packages([('cooked package', lambda: split_decoder.oodle(b'zip', 8), 'export')], [])
                    with self.assertRaises(split_decoder.DecoderServiceError): split_decoder.oodle_supposed(b'probe', 8)
        with tempfile.TemporaryFile() as err:
            err.write(b'[dm] FATAL DM_OODLE_JOB: no streaming decoder to find\n')
            err.flush()
            p = Mock(gone=True, last_log=None)
            with patch.object(sys, 'platform', 'android'), patch.object(split_decoder, '_OODLE', (p, err)):
                with self.assertRaises(split_decoder.DecoderServiceError): split_decoder.oodle_supposed(b'probe', 8)
                with self.assertRaises(split_decoder.DecoderServiceError): split_decoder.oodle(b'known', 8)

    def test_decoder_diagnostic_keeps_a_fault_cut_by_the_head_limit(self):
        fault = '[dm] fault: code 1 (SEGV_MAPERR), read'
        log = 'host started\n' + 'x' * 1470 + '\n' + fault + '\n' + 'y' * 2000 + '\nhost ended\n'
        with patch.object(sys, 'platform', 'android'), patch.object(split_decoder, 'oodle_said', return_value=log), \
                self.assertRaises(split_decoder.DecoderServiceError) as stopped:
            split_decoder.oodle_red(b'zip', 8, True)
        self.assertIn('\n' + fault + '\n', str(stopped.exception))
        self.assertIn('host started\n', str(stopped.exception))
        self.assertIn('host ended\n', str(stopped.exception))

    def test_pak_member_and_shader_have_separate_compression(self):
        ctl = bytearray(0x880)
        ctl[:4] = shader_key.CTL_MAGIC
        code = shader_program.GFX_MAGIC + bytes(48)
        struct.pack_into('<I', ctl, 0x704, len(code))
        raw = b'LSLGSP' + struct.pack('<I', len(code)) + code + struct.pack('<I', len(ctl)) + ctl
        stored = zlib.compress(raw)
        archive = (struct.pack('<III', 2, 0, 1) + bytes(20) + struct.pack('<II', 0, 1) +
                   struct.pack('<QIIBII', 0, len(stored), len(raw), 3, 0, 0) + stored)
        calls = []
        def decode(blob, size):
            out = zlib.decompress(blob)
            self.assertEqual(len(out), size)
            calls.append(size)
            return out
        pak = Mock(mount='../../../', files={'Content/Global.ushaderbytecode': 1}, deleted=set())
        pak.copy_to.side_effect = lambda member, out, decode: out.write(decode(zlib.compress(archive), len(archive)))
        pak.path = 'Game.pak'; pak.f = MagicMock()   # (kept open by the reader stack)
        with patch.object(uepak, 'Pak', return_value=pak), patch.object(uepak, 'Keys'), \
             patch.object(uepak, 'inline_shaders', return_value=False), patch.object(split_decoder, 'oodle', decode):
            uniq = {}
            taken = shader_shared.shared_shaders('.', 'main', [('Game.pak', 'Game.pak')], None, '', uniq)
        self.assertEqual(taken, {'Game.pak'})
        self.assertEqual([v[:4] for v in uniq.values()], [('/ue_shaders/Global.ushaderbytecode#UE0', 'ps', ctl, code)])
        self.assertEqual(calls, [len(archive), len(raw)])

    def test_completion_requires_eof_and_matching_summary(self):
        good = b'[dm] DM_OODLE_SERVE: 2 requests, 1 failed\n'
        for tail, reply in ((b'', b''), (good, b'x'), (good.replace(b'2 requests', b'1 requests'), b''),
                            (good.replace(b'1 failed', b'0 failed'), b''), (good, b'')):
            with self.subTest(tail=tail, reply=reply), tempfile.TemporaryFile() as log:
                client, host = socket.socketpair()
                self.addCleanup(host.close)
                host.sendall(reply)
                host.shutdown(socket.SHUT_WR)
                log.write(tail)
                log.flush()
                p = android_oodle.Decoder.__new__(android_oodle.Decoder)
                p.sock, p.log, p.gone, p.requests, p.refused = client, log, False, 2, 1
                p.stdin = self.enterContext(client.makefile('rwb'))
                if tail == good and not reply: p.close(False)
                else:
                    with self.assertRaises((ValueError, ConnectionError)): p.close(False)

    def test_request_deadline_covers_write_and_reply(self):
        for size in (4, 4 << 20):
            client, host = socket.socketpair()
            with client, host, tempfile.TemporaryFile() as log:
                client.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
                p = android_oodle.Decoder.__new__(android_oodle.Decoder)
                client.settimeout(0.25)
                p.sock, p.TIMEOUT, p.requests, p.gone, p.last_log = client, 0.03, 6, False, None
                p.stdin = p.stdout = self.enterContext(client.makefile('rwb'))
                with patch.object(sys, 'platform', 'android'), patch.object(split_decoder, '_OODLE', (p, log)):
                    with self.assertRaisesRegex(split_decoder.DecoderServiceError, 'request 7 .*timed out'):
                        split_decoder.oodle(bytes(size), 8)

    def test_paced_reply_keeps_transfer_alive(self):
        client, peer = socket.socketpair()
        with client, peer:
            p = android_oodle.Decoder.__new__(android_oodle.Decoder)
            p.sock, p.TIMEOUT, p.requests, p.refused, p.shown = client, 0.12, 1, 0, time.monotonic()
            def feed():
                with peer.makefile('rb') as src:
                    src.read(17)
                    peer.sendall(struct.pack('<Q', 8))
                    for _ in range(8):   # 8 gaps of 25 ms: 200 ms in all, past the 120 ms idle timeout, each gap well inside it
                        # A spin, not time.sleep: macOS timer coalescing (background QoS, as on GitHub's runners) stretched each 25 ms sleep to ~125 ms there
                        end = time.monotonic() + 0.025
                        while time.monotonic() < end: pass
                        peer.sendall(b'x')
            t = threading.Thread(target=feed)
            t.start()
            try: self.assertEqual(p.request(b'y', 8), b'x' * 8)
            finally: t.join(2)

    def test_lz4_sage_record_matches_predecoded_key(self):
        import lz4.block
        code, ctl = bytes(128), bytearray(216)
        ctl[:8] = uepak.CTL_NVN2
        struct.pack_into('<I', ctl, 0x44, len(code))
        ctl[0x56] = 5
        raw = b'Global/Test\0' + struct.pack('<I', len(code)) + code + struct.pack('<I', len(ctl)) + ctl
        stored = lz4.block.compress(raw, store_size=False)
        self.assertEqual((len(stored), len(raw)), (49, 364))
        def archive(data):
            return (struct.pack('<III', 2, 0, 1) + bytes(20) + struct.pack('<II', 0, 1) +
                    struct.pack('<QIIBII', 0, len(data), len(raw), 5, 0, 0) + data)
        start = Mock(side_effect=AssertionError('unexpected decoder request'))
        compressed = list(shader_unreal.ue_shaders(archive(stored), '/ue_shaders/Test', start))
        self.assertEqual(compressed, list(shader_unreal.ue_shaders(archive(raw), '/ue_shaders/Test')))
        self.assertEqual(shader_program.skey(*compressed[0][2:]), '1f941fd14c940bb0')
        start.assert_not_called()

    def test_inline_export_table_and_missing_decoder_do_not_start_service(self):
        export = struct.pack('<I', 1) + bytes(range(1, 21)) + struct.pack('<IIQQ', 1, 8, 0xb8c, 30650)
        header = ue3.UE3_TAG + struct.pack('<6i', -7, 0, 0, 0, 0, 28 + len(export))
        with patch.object(sys, 'platform', 'android'), patch.object(split_decoder, 'oodle_ask', return_value=(None, False)) as ask:
            for version in (-6, -7):
                head = header[:4] + struct.pack('<i', version) + header[8:]
                shader_unreal.ue_inline_shaders(head + export, '/Game.uasset', [], 'package')
                ask.assert_not_called()
                found = []
                shader_unreal.ue_inline_shaders(head + export + export, '/Game.uasset', found, 'package')
                self.assertEqual(found, [])
                ask.assert_not_called()   # an export's offset and size are no Oodle stream, whatever their first bytes
            with patch.object(split_decoder, '_PROBE_DECODER', split_decoder.possible_decoder(b'program without codec')):
                shader_unreal.ue_inline_shaders(export, 'unclassified package', [])
                shader_unreal.ue_inline_shaders(export, 'material.uexp', [], 'export')
                stream = b'\x8c\x06\0\1\xf3' + bytes(500)
                table = struct.pack('<I', 1) + bytes(range(1, 21)) + struct.pack('<II', 1, len(stream)) + stream + struct.pack('<IB', 900, 3)
                with self.assertRaisesRegex(SystemExit, 'possible compressed shader table'):
                    shader_unreal.ue_inline_shaders(table, 'material.uexp', [], 'export')
                ask.assert_not_called()
                with patch.object(split_decoder, 'oodle_red', side_effect=ValueError('strict request')):
                    with self.assertRaisesRegex(ValueError, 'strict request'): split_decoder.oodle(b'known', 8)
                ask.assert_called_once()
        self.assertTrue(split_decoder.possible_decoder(b'OodleLZ_Decompress\0'))
        self.assertTrue(split_decoder.possible_decoder(b'LZ5_decompress_safe\0'))

    def test_short_body_is_a_dead_host(self):
        proc = Mock(stdin=io.BytesIO(), stdout=io.BytesIO(struct.pack('<Q', 8) + b'short'))
        with patch.object(split_decoder, '_OODLE', (proc, None)):
            self.assertEqual(split_decoder.oodle_ask(b'zip', 8), (None, True))

    def test_failed_decode_can_resume(self):
        with tempfile.TemporaryDirectory() as td:
            c = scan_cache.ScanCache(td, 'survey')
            c.add(0, [('archive', {}, set(), ('unreadable', 'decoder exited')), ('ok', {}, set(), {})])
            c.flush()
            retry = scan_cache.ScanCache(td, 'survey')
            self.assertIsNone(retry.cached(0, 1))
            self.assertEqual(retry.cached(1, 1)[0][0], 'ok')


if __name__ == '__main__': unittest.main()
