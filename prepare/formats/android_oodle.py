"""Connect the serial Prepare split to the host in the app's :oodle process."""
import os
import re
import socket
import struct
import time


def decoder_profile(game, main):
    """The modules in load order and the pack's build row of the dump's version, as GameHost.java wants them"""
    from romfs import Path
    exe, builds = Path(main).parent, {}
    for module in game.words('modules'):   # as in the rewrite, a registered build can ship fewer subsdks than its profile
        if not (exe / module).is_file(): continue
        with (exe / module).open('rb') as f: builds[module] = f.read(0x50)[0x40:].hex()
    if 'main' not in builds: raise ValueError(f'{main}: missing decoder module')
    return ' '.join(builds), '\t'.join(['v' + os.environ['NX_PACK_VERSION'], *(f'{m}={i}' for m, i in builds.items())])


class Decoder:
    TIMEOUT = 30   # maximum idle interval between transfer progress
    INIT_TIMEOUT = 90   # native module loading on the first request
    input_bytes = output_bytes = 0
    request_seconds = 0.0

    def __init__(self, game, main, log, stage, library=''):
        from _dm_pack import start_oodle
        name = os.environ.get('DM_OODLE_SOCKET')
        if not name: raise OSError('no active Prepare decoder socket')
        self.stage = stage
        self.requests, self.shown = 0, time.monotonic()
        self.gone = False
        self.last_log = None
        self.log, self.refused = log, 0
        if library:
            stage('starting the native archive decoder')
            start_oodle('', library, log.fileno())
        else:
            stage("starting the game's archive decoder")
            start_oodle(*decoder_profile(game, main), log.fileno())
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            self.sock.settimeout(self.TIMEOUT)
            self.sock.connect('\0' + name)
            cred = self.sock.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, struct.calcsize('iII'))
            _, uid, _ = struct.unpack('iII', cred)
            if uid != os.getuid(): raise PermissionError('archive decoder socket belongs to another UID')
        except BaseException:
            self.sock.close()
            raise

    def progress(self):
        self.requests += 1
        now = time.monotonic()
        if now - self.shown >= 2:
            self.stage(f"reading compressed game files ({self.requests:,} decoder requests)")
            self.shown = now

    def request(self, comp, n):
        start = time.monotonic()
        init_end = start + (self.INIT_TIMEOUT if self.requests == 0 else 0)
        def initializing():
            return max(0, init_end - time.monotonic())
        def read(size, wait):
            buf = bytearray(size)
            view = memoryview(buf)
            self.sock.settimeout(wait)
            while view:
                count = self.sock.recv_into(view)
                if not count: raise EOFError('short decoder reply')
                view = view[count:]
                self.sock.settimeout(self.TIMEOUT)
            return bytes(buf)
        try:
            for part in (struct.pack('<QQ', len(comp), n), comp):
                view = memoryview(part)
                while view:
                    self.sock.settimeout(self.TIMEOUT + initializing())
                    sent = self.sock.send(view[:1 << 20])
                    if not sent: raise EOFError('short decoder write')
                    view = view[sent:]
            compute = min(150, (len(comp) + n) / (4 << 20))
            got, = struct.unpack('<Q', read(8, self.TIMEOUT + compute + initializing()))
            if got not in (0, n): raise ValueError(f'invalid decoder reply length {got}, expected {n}')
            data = read(got, self.TIMEOUT) if got == n else None
        except TimeoutError as e:
            raise TimeoutError(f'decoder request {self.requests + 1} ({len(comp)} → {n} bytes) timed out') from e
        self.request_seconds += time.monotonic() - start
        self.input_bytes += len(comp)
        self.output_bytes += got
        self.refused += data is None
        self.progress()
        return data

    def close(self, interrupted):
        with self.sock:
            if interrupted: return
            if self.gone: raise ValueError('decoder exited before completion verification')
            self.sock.settimeout(self.TIMEOUT)
            self.sock.shutdown(socket.SHUT_WR)
            if self.sock.recv(1): raise ValueError('unexpected data after the last decoder reply')
            fd = self.log.fileno()
            end = os.fstat(fd).st_size
            tail = os.pread(fd, min(end, 1024), max(0, end - 1024))
            summary = re.search(rb'(?:^|\n)\[dm\] DM_OODLE_SERVE: (\d+) requests, (\d+) failed\n\Z', tail)
            if not summary or tuple(map(int, summary.groups())) != (self.requests, self.refused):
                raise ValueError(f'missing or incorrect decoder summary for {self.requests} requests, {self.refused} refused')
