"""The native search for a shader table's count (aes_ecb.c) finds what the pattern finds, at every place, and is faster."""
import os
from pathlib import Path
import platform
import random
import subprocess
import tempfile
import time
import unittest
from unittest.mock import patch

from prepare.tests.test_uepak_aes import REPO, uepak


def by_pattern(d, pos, start):   # the pattern, then the tests shader_map_entries makes on its match
    while m := uepak.SHADER_COUNT.search(d, pos):
        at, pos = m.start() - 3, m.start() + 1
        count = int.from_bytes(d[at:at + 4], 'little'); first = at - 20 * count - 4
        if count <= 1 << 20 and first >= start and d[first:first + 4] == d[at:at + 4]: return m.start()
    return -1


def table(r, count, zero=0):
    rows = b''
    for _ in range(count):
        n = r.randrange(1, 90)
        rows += n.to_bytes(4, 'little') + r.randbytes(n) + (n + r.randrange(200)).to_bytes(4, 'little') + bytes([r.randrange(6)])
    c = count.to_bytes(4, 'little')
    return c + bytes(0 if r.random() < zero else r.randrange(256) for _ in range(20 * count)) + c + rows


@unittest.skipUnless(platform.system() == 'Darwin' and platform.machine() == 'arm64', 'requires arm64 macOS')
class NativeCount(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(); self.addCleanup(tmp.cleanup)
        lib = Path(tmp.name) / 'libnxaes.dylib'
        subprocess.run(['cc', '-dynamiclib', '-O2', '-Wall', '-Werror', '-march=armv8-a+crypto', '-o', str(lib), str(REPO / 'prepare/formats/aes_ecb.c')], check=True)
        env = patch.dict(os.environ, DM_AES_LIB=str(lib)); env.start(); self.addCleanup(env.stop)
        uepak._native_count.cache_clear(); self.addCleanup(uepak._native_count.cache_clear)
        self.find = uepak._native_count()
        self.assertIsNotNone(self.find)

    def test_same_places(self):
        r, found = random.Random(7), 0
        kinds = ([0, 0, 0, 1, 2, 0x10, 0x11, 255], [0, 1], [0, 0, 0, 0, 0, 3], range(256), [0, 1, 2, 3, 4, 0x10, 0x20, 0x80, 0xff])
        for i in range(6000):
            d = bytes(r.choices(kinds[i % len(kinds)], k=r.randrange(0, 400)))
            if i % 3 == 0:
                d += table(r, r.randrange(1, 12), r.choice([0, .1, .6])) + bytes(r.choices(kinds[i // 3 % len(kinds)], k=r.randrange(0, 60)))
                if i % 2: d = d[:len(d) - r.randrange(0, 40)]
            start = r.choice([0, 0, 0, r.randrange(0, 90)]); pos = start + 27
            while True:
                want, got = by_pattern(d, pos, start), self.find(d, len(d), pos, start)
                self.assertEqual(got, want, (i, len(d), pos, start))
                if want < 0: break
                found += 1; pos = want + 1
        self.assertGreater(found, 2000)

    def test_same_tables_and_speed(self):
        r = random.Random(11)
        for i in range(300):
            d = r.randbytes(r.randrange(24, 90)) + b''.join(table(r, r.choice([1, 2, 5, 40, 70])) + bytes(r.choices([0, 1, 7, 200], k=r.randrange(0, 50))) for _ in range(3))
            native = uepak.shader_map_entries(d)
            with patch.object(uepak, '_native_count', lambda: None): self.assertEqual(uepak.shader_map_entries(d), native)
            self.assertTrue(native)
        words = b''.join(r.choice([0, 0, 1, 3, 90, 5000, r.getrandbits(32)]).to_bytes(4, 'little') for _ in range(1 << 20))
        def took():
            t = time.perf_counter(); self.assertEqual(uepak.shader_map_entries(words, lambda rows: False), []); return time.perf_counter() - t
        fast = took()
        with patch.object(uepak, '_native_count', lambda: None): slow = took()
        print(f'\n4 MiB of small numbers: native {fast * 1e3:.1f} ms, pattern {slow * 1e3:.1f} ms')
        self.assertLess(fast, slow)

    def test_other_buffers_use_the_pattern(self):
        d = bytes(range(1, 60)) + table(random.Random(3), 5)
        self.assertEqual(uepak.shader_map_entries(bytearray(d)), uepak.shader_map_entries(d))


if __name__ == '__main__':
    unittest.main()
