"""Exercise the native decoder's stream protocol with synthetic blocks."""
import hashlib
import os
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

OOZ = Path(__file__).resolve().parents[2] / 'third_party/ooz'
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
LOAD = 'import ctypes, sys; sys.exit(ctypes.CDLL(sys.argv[1]).unoodle_main())'


def build(directory, library):
    cxx = shutil.which('clang++')
    arch = platform.machine().lower()
    if not cxx or sys.platform == 'win32' or arch not in ('aarch64', 'arm64', 'x86_64', 'amd64'):
        raise unittest.SkipTest('requires clang++ on arm64 or x86-64 Unix')
    flags = ['-O2', '-g0', '-UNDEBUG', '-fno-strict-aliasing', '-fwrapv', '-fno-strict-overflow', '-w']
    if arch in ('x86_64', 'amd64'): flags.append('-msse4.1')
    if arch == 'arm64' and sys.platform == 'darwin': flags += ['-arch', 'arm64']
    if library: flags += ['-shared', '-fPIC', '-fvisibility=hidden', '-DUNOODLE_LIBRARY']
    sources = ('kraken.cpp', 'stdafx.h', 'ooz_neon.h', 'unoodle.cpp', 'CMakeLists.txt')
    hashes = ''.join(hashlib.sha256((OOZ / s).read_bytes()).hexdigest() for s in sources)
    digest = hashlib.sha256(hashes.encode()).hexdigest()
    out = Path(directory) / ('libunoodle.so' if library else 'unoodle')
    subprocess.run([cxx, *flags, f'-DUNOODLE_SOURCE="{digest}"', 'kraken.cpp', 'unoodle.cpp', '-o', out],
                   cwd=OOZ, check=True)
    return out, digest


def frame(data, size):
    return struct.pack('<QQ', len(data), size) + data


def reply(data):
    return struct.pack('<Q', len(data)) + data


def leviathan():
    # Eight 8-byte matches at distance 8, then 64 literal deltas at the same distance.
    def table(data): return len(data).to_bytes(3, 'big') + data
    seed, deltas = b'abcdefgh', bytes(range(64))
    body = seed + table(b'') + table(b'') + table(deltas) + table(bytes([6]) * 8) + b'\x80'
    chunk = (0x800000 | len(body)).to_bytes(3, 'big') + body
    raw = bytearray(seed * 9)
    for delta in deltas: raw.append((delta + raw[-8]) & 255)
    return b'\x8c\x0c' + (len(chunk) - 1).to_bytes(3, 'big') + chunk, bytes(raw)


class Unoodle(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.program, cls.digest = build(tmp.name, False)
        cls.lib, _ = build(tmp.name, True)
        cls.commands = ([cls.program], [sys.executable, '-I', '-c', LOAD, cls.lib])

    def test_blocks_refusal_and_completion(self):
        stream, raw = leviathan()
        cases = [(stream, len(raw), raw), (b'', 0, b'')]
        for kind in (6, 10, 12):
            body = bytes(range(255))
            cases += [(bytes((0xcc, kind)) + body, len(body), body),
                      (bytes((0x8c, kind, 7, 255, 255, 65)), 65536, b'A' * 65536)]
        cases += [(b'bad header', 259, b''), (b'\xcc\x06abc', 2, b''), (b'\xcc\x06abc', 4, b''),
                  (b'\xcc\x06ok', 2, b'ok')]
        for cmd in self.commands:
            with self.subTest(cmd=cmd[0]):
                p = subprocess.run(cmd, input=b''.join(frame(s, n) for s, n, _ in cases), capture_output=True)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertEqual(p.stdout, b''.join(reply(r) for _, _, r in cases))
                self.assertTrue(p.stderr.endswith(f'{len(cases)} requests, 3 failed\n'.encode()))

    def test_over_limit_and_incomplete_body(self):
        for cmd in self.commands:
            for data in (bytes(9), struct.pack('<QQ', 1 << 31, 2), struct.pack('<QQ', 7, 5) + b'\xcc\x06'):
                p = subprocess.run(cmd, input=data, capture_output=True)
                self.assertNotEqual(p.returncode, 0)
                self.assertEqual(p.stdout, b'')

    def test_stats_and_source(self):
        for path, cmd in zip((self.program, self.lib), self.commands):
            self.assertIn(b'unoodle_source=' + self.digest.encode(), path.read_bytes())
            with tempfile.TemporaryDirectory() as tmp:
                stats = Path(tmp) / 'stats'
                subprocess.run(cmd, input=frame(b'\xcc\x060123456789', 10), capture_output=True,
                               env=dict(os.environ, DM_OODLE_STATS=str(stats)), check=True)
                self.assertIn('type=6(kraken) ok=1 failed=0 in=12 out=10', stats.read_text())

    def test_desktop_host_command(self):
        import split_decoder
        env = dict(DM_OODLE_HOST=str(self.program), DM_OODLE_MODULES='modules', DM_OODLE_OOZ_LIB='libunoodle.so')
        with patch.dict(os.environ, env), patch.object(split_decoder, '_OODLE', None):
            try:
                self.assertEqual(split_decoder.oodle(b'\xcc\x06abc', 3), b'abc')
                self.assertEqual(split_decoder._OODLE[0].args, [str(self.program), 'modules'])
            finally:
                if split_decoder._OODLE:
                    proc, log = split_decoder._OODLE
                    proc.stdin.close()
                    proc.wait(5)
                    proc.stdout.close()
                    log.close()
