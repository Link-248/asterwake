"""Prepare's decoder handoff and Unreal archive path, with synthetic records only."""
import weakref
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
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
import android_oodle
with patch.dict(os.environ, DM_GAME='01007BB017812000'):
    import scan_cache, shader_key, shader_program, shader_shared, shader_split, shader_unreal, split_decoder, ue3, uepak

from split_packages import PackageCase, archive, inline, packed, pak_file, pixel, shader_table, shared, unpacked
from test_uepak_iostore import LIB, GROUP, OTHER, chunk_id, container, library
import split_android, split_config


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
        from prepare.tests.split_samples import block
        code, ctl = bytes(128), bytearray(216)
        ctl[:8] = uepak.CTL_NVN2
        struct.pack_into('<I', ctl, 0x44, len(code))
        ctl[0x56] = 5
        raw = b'Global/Test\0' + struct.pack('<I', len(code)) + code + struct.pack('<I', len(ctl)) + ctl
        stored = block(raw)
        self.assertEqual((len(stored), len(raw)), (49, 364))
        start = Mock(side_effect=AssertionError('unexpected decoder request'))
        compressed = list(shader_unreal.ue_shaders(archive(raw, frequency=5, stored=stored), '/ue_shaders/Test', start))
        self.assertEqual(compressed, list(shader_unreal.ue_shaders(archive(raw, frequency=5), '/ue_shaders/Test')))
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


def oodle_cache():
    """A UE3 package with one Oodle fill block producing eight zeroes."""
    from test_ue3_cache import chunk, cooked
    return cooked(0x80, chunk((8, b'\x8c\x0a\x07\xff\xff\0')))[0]


class DecoderCheckpoints(PackageCase):
    def test_missing_decoder_summary_blocks_publication(self):
        shared(self.rom, 'Game.utoc', LIB, pixel(1), compressed=True)
        for verified in (False, True):
            client, host = socket.socketpair()
            calls = []
            # Start the peer only when the retry actually opens a new decoder.
            thread = None
            def start_client(p, game, main, log, stage, library=''):
                nonlocal thread
                p.sock, p.log, p.stage = client, log, stage   # noqa: B023  # called within this iteration
                p.requests, p.refused, p.shown, p.gone, p.last_log = 0, 0, 0, False, None
                def serve():
                    with host, host.makefile('rb') as src:   # noqa: B023  # called within this iteration
                        while head := src.read(16):
                            size, raw = struct.unpack('<QQ', head)
                            host.sendall(struct.pack('<Q', raw) + zlib.decompress(src.read(size)))   # noqa: B023  # called within this iteration
                            calls.append(raw)   # noqa: B023  # called within this iteration
                        if verified:   # noqa: B023  # called within this iteration
                            log.write(f'[dm] DM_OODLE_SERVE: {len(calls)} requests, 0 failed\n'.encode())   # noqa: B023  # called within this iteration
                            log.flush()
                thread = threading.Thread(target=serve)
                thread.start()
            with client, host, patch.object(split_decoder, 'oodle', self.strict_decode), patch.object(android_oodle.Decoder, '__init__', start_client):
                if verified:
                    self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
                else:
                    with self.assertRaisesRegex(split_decoder.DecoderServiceError, 'summary for 3 requests, 0 refused'): self.publish()
                    self.assertFalse(self.marker.exists())
                    self.assertFalse(self.pkg.exists())
            if thread: thread.join(2)
            self.assertEqual(len(calls), 3, 'Retry must reissue the unverified requests')

    def test_kill_after_last_checkpoint_requires_fresh_session(self):
        shared(self.rom, 'Game.utoc', LIB, pixel(1), compressed=True)
        profile = self.profile / 'game.tsv'
        profile.write_text(profile.read_text().replace('graphics\tunknown', 'graphics\tnvn'))
        expected = self.publish()
        # On disk at the kill point: every part persisted, session started, no final handshake.
        (self.root / 'resume/decoder.active').touch()
        self.decode.reset_mock()
        class Tables(dict): pass
        previous, sort = [], shader_split.split_tables
        def check(*args, **kwargs):
            if previous: self.assertIsNone(previous[-1](), 'unverified shader tables still live during retry')
            tables = Tables(sort(*args, **kwargs))
            previous.append(weakref.ref(tables))
            return tables
        with patch.object(shader_split, 'split_tables', check):
            self.assertEqual(self.publish(), expected)
        self.assertEqual(len(previous), 2)
        self.assertEqual(self.decode.call_count, 3)

    def decoder_replies(self, replies):
        """One socket pair and host log per service. None cuts the stream in the middle of its reply."""
        services = []
        def connect(proc, game, main, log, stage, library=""):
            responses = replies[len(services)]
            proc.sock, host = socket.socketpair()
            self.addCleanup(host.close)
            self.addCleanup(proc.sock.close)
            proc.log, proc.stage, proc.gone, proc.last_log = log, stage, False, None
            proc.requests, proc.refused, proc.shown = 0, 0, 0
            services.append(proc)
            for reply in responses:
                if reply == 'killed':   # by Android: half a reply, and no word from the host
                    host.sendall(b'\x01')
                    log.write(b'host started\n')
                    break
                if reply is None:
                    host.sendall(b'\x01')
                    log.write(b'host started\n' + b'loading modules\n' * 150 + f'game called nn::diag abort (service {len(services)})\n'.encode()
                              + b'thread dump\n' * 400 + b'end of dump\n')
                    break
                host.sendall(struct.pack('<Q', len(reply)) + reply)
            else:
                log.write(f'[dm] DM_OODLE_SERVE: {len(responses)} requests, 0 failed\n'.encode())
            log.flush()
            host.shutdown(socket.SHUT_WR)
        self.enterContext(patch.object(android_oodle.Decoder, '__init__', connect))
        self.enterContext(patch.object(split_decoder, 'oodle', self.strict_decode))
        return services

    def test_verify_before_loose_scan_reuses_only_matching_archive_checkpoints(self):
        import prepare_split
        a, b = inline(pixel(1)), inline(pixel(2))
        services = self.decoder_replies([[a], [a], [b]])
        archive = self.rom / 'Game.pak'
        pak_file(archive, [('A.uexp', a)], compressed=['A.uexp'])
        (self.rom / 'loose.bin').write_bytes(b'plain')
        scan = prepare_split.PrepareScan(None, 1, None)
        with patch.object(split_config, 'PREPARE_SCAN', scan), patch.dict(os.environ, DM_PACKER_COMMIT='first'):
            with patch.object(scan, 'file_workers', side_effect=KeyboardInterrupt):
                for version, expected in [('first', 1), ('first', 1), ('second', 2), ('second', 3)]:
                    os.environ['DM_PACKER_COMMIT'] = version
                    if expected == 3: pak_file(archive, [('A.uexp', b)], compressed=['A.uexp'])
                    with self.assertRaises(KeyboardInterrupt): self.publish()
                    self.assertFalse(self.marker.exists())
                    self.assertFalse(list((self.root / 'resume').glob('decoder.*')))
                    self.assertEqual([p.requests for p in services], [1] * expected)
            self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])
        self.assertEqual(len(services), 3)

    def test_verify_before_loose_scan_rejects_an_extra_reply(self):
        import prepare_split
        a, b = inline(pixel(1)), inline(pixel(2))
        pak_file(self.rom / 'Game.pak', [('A.uexp', a)], compressed=['A.uexp'])
        # The loose package needs the decoder again after the archive is verified.
        (self.rom / 'Cache.xxx').write_bytes(oodle_cache())
        services = self.decoder_replies([[a, a], [b], [bytes(8)]])
        scan = prepare_split.PrepareScan(None, 1, None)
        with patch.object(split_config, 'PREPARE_SCAN', scan):
            with patch.object(scan, 'file_workers', wraps=scan.file_workers) as workers:
                with self.assertRaisesRegex(split_decoder.DecoderServiceError, 'unexpected data'): self.publish()
                workers.assert_not_called()
            self.assertFalse(self.marker.exists())
            self.assertTrue((self.root / 'resume/decoder.pending').exists())
            self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])
        self.assertEqual([p.requests for p in services], [1, 1, 1])
        self.assertTrue(all(p.log.closed for p in services))

    def test_decoder_exit_then_a_fresh_service(self):
        raw = inline(pixel(2))
        container(self.rom, 'PJ045-Sage.utoc', [(chunk_id(1, 1), inline(pixel(1))), (chunk_id(2, 1), raw)], compressed=True, names=['A.uexp', 'B.uexp'])
        services = self.decoder_replies([[None], [None], [raw]])
        with self.assertRaisesRegex(split_decoder.DecoderServiceError, 'exited or sent an incomplete reply') as failure:
            self.publish()
        self.assertFalse(self.marker.exists())
        self.assertTrue(split_android.reading)
        self.assertIn('host started', str(failure.exception))
        self.assertIn('game called nn::diag abort (service 1)', str(failure.exception))
        self.assertIn('\n...\n', str(failure.exception))
        self.assertIn('end of dump', str(failure.exception))
        resume = self.root / 'resume'
        self.assertTrue((resume / 'decoder.pending').exists())

        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'), patch.object(sys, 'argv', self.argv), contextlib.redirect_stdout(io.StringIO()) as out:
            split_android.main()
        self.assertFalse(split_android.reading)
        self.assertEqual([row[3] for row in list(split_android.records(self.profile / 'shader_map.tsv'))[1:]], ['e90e3cb8c17e5da5'])
        self.assertIn('unreadable\t1\n', self.marker.read_text())
        log = out.getvalue()
        self.assertIn('unreadable: /PJ045-Sage.utoc#A.uexp:', log)
        self.assertIn('game called nn::diag abort (service 2)', log)
        summary = '[RED] The split left out 1 unreadable file or part.'
        self.assertEqual(log.count(summary), 1)
        self.assertLess(log.index(summary), log.index('shaders: published'))
        self.assertEqual([p.gone for p in services], [True, True, False])
        self.assertTrue(all(p.log.closed and p.sock.fileno() == -1 for p in services))
        self.assertIsNone(services[-1].last_log)
        self.assertIsNone(split_decoder._OODLE)
        self.assertEqual(list(resume.iterdir()), [])

    def test_retry_rescans_checkpoints_from_the_exited_decoder(self):
        a, b, replacement = [inline(pixel(i)) for i in (1, 2, 3)]
        entries = [('A.uexp', a), ('B.uexp', b)]
        pak_file(self.rom / 'Game.pak', entries, compressed=dict(entries))
        services = self.decoder_replies([[a, None], [replacement, b]])
        with self.assertRaises(split_decoder.DecoderServiceError): self.publish()
        self.assertTrue(list((self.root / 'resume/full').glob('*.pkl')))
        self.assertEqual([r[3] for r in self.publish()], ['4fe2c422709c7437', 'e90e3cb8c17e5da5'])
        self.assertEqual([proc.requests for proc in services], [1, 2])

    def test_last_decoder_stream_can_be_left_out(self):
        pak_file(self.rom / 'Game.pak', [('A.uexp', inline(pixel(1)))])
        # A loose Unreal 3 package with one compressed block reaches scan_file after the pak job.
        (self.rom / 'Cache.xxx').write_bytes(oodle_cache())
        services = self.decoder_replies([[None]])
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1', DM_PACKER_COMMIT='old', NX_SPLIT_READER='1234567890abcdef'), patch.object(split_config, 'GENERIC', True):
            self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
        self.assertEqual(len(services), 1)
        self.assertIn('unreadable\t1\nreader\told\n', self.marker.read_text())
        self.assertEqual(list((self.root / 'resume').iterdir()), [])

    def test_unsupported_ue3_block_is_an_unreadable_file(self):
        from test_ue3_cache import chunk, cooked
        pak_file(self.rom / 'Game.pak', [('A.uexp', inline(pixel(1)))])
        data = bytes(range(20))
        (self.rom / 'Cache.xxx').write_bytes(cooked(4, chunk((64, data)))[0])
        with patch.object(split_config, 'GENERIC', True):
            with self.assertRaisesRegex(SystemExit, 'complete shader survey: 1 unreadable.*Cache.xxx'):
                self.publish()
            self.assertFalse(self.marker.exists())
            with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1', DM_PACKER_COMMIT='old'):
                self.assertEqual(len(self.publish()), 1)
        self.decode.assert_not_called()
        self.assertIn('unreadable\t1\nreader\told\n', self.marker.read_text())
        lines = [line for line in self.log.getvalue().splitlines() if 'LZX' in line]
        self.assertEqual(len(lines), 1)
        self.assertIn('unreadable: /Cache.xxx:', lines[0])
        self.assertIn('0x4', lines[0])
        self.assertIn(data[:16].hex(' '), lines[0])
        self.assertNotIn(data[:17].hex(' '), lines[0])

    def test_a_killed_decoder_costs_no_file(self):
        a, b = inline(pixel(1)), inline(pixel(2))
        entries = [('A.uexp', a), ('B.uexp', b)]
        pak_file(self.rom / 'Game.pak', entries, compressed=dict(entries))
        services = self.decoder_replies([['killed'], [a, 'killed'], [b]])
        with self.assertRaisesRegex(split_decoder.DecoderServiceError, 'exited or sent an incomplete reply'): self.publish()
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'):
            self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48', 'e90e3cb8c17e5da5'])
        self.assertEqual([p.requests for p in services], [0, 1, 1])
        self.assertNotIn('unreadable', self.marker.read_text())

    def test_native_decoder_for_a_game_without_one(self):
        a = inline(pixel(1))
        pak_file(self.rom / 'Game.pak', [('A.uexp', a)], compressed=['A.uexp'])
        libraries = []
        self.decoder_replies([[a], [a]])
        connect = android_oodle.Decoder.__init__
        def record(proc, game, main, log, stage, library=''):
            libraries.append(library)
            connect(proc, game, main, log, stage, library)
        with patch.object(android_oodle.Decoder, '__init__', record), patch.dict(os.environ, DM_OODLE_OOZ_LIB='libunoodle.so'):
            for own in (False, True):
                with patch.object(split_decoder, 'possible_decoder', return_value=own): self.publish()
        self.assertEqual(libraries, ['libunoodle.so', ''])

    def test_decoder_restart_limit(self):
        limit = split_decoder.DECODER_RESTART_LIMIT
        entries = [(f'{i}.uexp', inline(pixel(i))) for i in range(limit + 2)]
        pak_file(self.rom / 'Game.pak', entries, compressed=dict(entries))
        services = self.decoder_replies([[None]] * (limit + 1))
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'), self.assertRaises(split_decoder.DecoderServiceError) as failure:
            self.publish()
        self.assertIn(f'game called nn::diag abort (service {limit + 1})', str(failure.exception))
        self.assertEqual(len(services), limit + 1)
        self.assertIsNone(split_decoder._OODLE)
        self.assertFalse(self.marker.exists())
        self.assertTrue((self.root / 'resume/decoder.pending').exists())

    def test_damaged_shared_group_keeps_the_next_group(self):
        raw = pixel(2)
        groups = [(GROUP, pixel(1), b'bad'), (OTHER, raw, b'good')]
        container(self.rom, 'Game.utoc', [(LIB, library(groups)), (GROUP, b'bad'), (OTHER, b'good')])
        self.decoder_replies([[None], [raw]])
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'):
            self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])
        self.assertIn('unreadable\t1\n', self.marker.read_text())

    def test_the_decoder_gets_only_whole_streams(self):
        # Test small rows in each table and an embedded marker far inside a package.
        small = [(bytes(range(256)), bytes(n)) for n in (259, 511, 512, 768, 38144)]
        marked = [(b'\x8c' + bytes((kind,)) + bytes(range(1, 255)), bytes(n)) for kind in (6, 10, 12, 0x86) for n in (768, 0x40000, 0x40001, 0x90000)]
        real = packed(pixel(1))
        for name in ('Engine/GlobalShaderCache-X.bin', 'Content/M.uexp', 'Content/M.uasset'):
            rows = small if 'Global' in name else small + marked
            data = b'field' + b''.join(shader_table([row]) for row in rows)
            for decoder in (True, False):
                with self.subTest(name=name, decoder=decoder), patch.object(sys, 'platform', 'android'), patch.object(split_decoder, '_PROBE_DECODER', decoder), \
                        patch.object(split_decoder, 'oodle_ask', side_effect=lambda code, n: (unpacked(code), False)) as ask:
                    out = []
                    shader_unreal.ue_inline_shaders(data + (shader_table([(real, pixel(1))]) if decoder else b''), name, out, shader_unreal.ue_member_kind(name))
                    self.assertEqual([shader_program.skey(*r[2:]) for r in out], ['39bded2c92589b48'] * decoder)
                    self.assertEqual([c.args[0] for c in ask.call_args_list], [real] * decoder)

    def test_oodle_stream_headers(self):
        block = lambda n, kind=6, first=0x8c: bytes((first, kind)) + (n - 1).to_bytes(3, 'big') + bytes(3 * (kind >> 7)) + bytes(n)
        fill = b'\x8c\x06\x07\xff\xff\0'
        for raw, *good in ((900, block(700), block(700, 0x8a), block(900, 12), fill, b'\xcc\x06' + bytes(900)),
                           (0x40001, block(700) + b'\x4c\x06\0', fill + block(1, first=0x0c)), (0x80000, fill * 2, block(700) + block(0x3fff0, first=0x0c))):
            for b in good:
                with self.subTest(raw=raw, size=len(b), head=b[:5].hex()):
                    self.assertTrue(uepak.oodle_stream(b, raw))
                    self.assertTrue(uepak.oodle_stream(lambda at, data=b: data[at:at + 5], raw, stored=len(b)))
                    for bad in (b[:-1], b + b'\0', b'\0' + b, b'\x0c' + b[1:], b[:1] + b'\x0b' + b[2:]):
                        self.assertFalse(uepak.oodle_stream(bad, raw))
                        self.assertFalse(uepak.oodle_stream(lambda at, data=bad: data[at:at + 5], raw, stored=len(bad)))
        self.assertFalse(uepak.oodle_stream(block(901), 900))


if __name__ == '__main__':
    unittest.main()
