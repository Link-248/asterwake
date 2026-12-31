"""A large mapped file is searched in windows that go back to the system (Red Dead Redemption, 2026-12-24: a 6 GB archive stayed in the process whole, and Android ended the
preparation for lack of memory). The searches find what re and find do, at every place around a window's end, and every page is given back. No game files."""
import mmap, random, re, struct, tempfile, unittest
from unittest import mock

import prepare  # noqa: F401 (its folders)

with mock.patch.dict('os.environ', DM_GAME='01007BB017812000'):
    import bundle_members, decomp, scan_files, scan_windows, shader_blob, shader_generic, shader_glslc, shader_key, shader_objects, shader_program, split_config
import romfs


class Windows(unittest.TestCase):
    def setUp(self):
        self.window = 4 * mmap.PAGESIZE
        for module, name in ((split_config, 'LARGE_FILE'), (scan_windows, 'SCAN_WINDOW')):
            p = mock.patch.object(module, name, self.window); p.start(); self.addCleanup(p.stop)
        rnd = random.Random(7); data = bytearray(rnd.choices(b'ab', k=9 * self.window + 123))
        for b in range(self.window, len(data), self.window):
            at = b - rnd.randrange(0, 8); data[at:at + 8] = b'BNSH\0\0\0\0'
        self.data = bytes(data)
        self.f = tempfile.TemporaryFile(); self.addCleanup(self.f.close)
        self.f.write(b'x' * 100 + self.data); self.f.flush()

    def maps(self):
        yield romfs._Map(self.f.fileno(), 100, len(self.data))   # a file inside a .nup, not at a page's start
        g = tempfile.TemporaryFile(); self.addCleanup(g.close); g.write(self.data); g.flush()
        yield romfs.mapped_bytes(g)

    def test_finds_the_same(self):
        for d in self.maps():
            for rx in (re.escape(b'BNSH\0\0\0\0'), b'aaaa', re.compile(b'b[ab]b'), b'nowhere'):
                self.assertEqual([m.span() for m in scan_windows.finditer(rx, d)], [m.span() for m in re.finditer(rx, self.data)])
            self.assertTrue(scan_windows.holds(d, b'BNSH\0\0\0\0')); self.assertFalse(scan_windows.holds(d, b'nowhere'))
            self.assertTrue(scan_windows.holds(d, self.data[self.window - 3:self.window + 20]))   # over a window's end

    def test_places_found_in_one_pass_answer_the_searches(self):
        marker, other = b'BNSH\0\0\0\0', b'aaaa'
        for d in self.maps():
            scan_windows.locate(d, (marker, other, b'nowhere'))
            with mock.patch.object(scan_windows, 'search_windows', side_effect=AssertionError('read again')):
                for m in marker, other, b'nowhere':
                    self.assertEqual([x.span() for x in scan_windows.finditer(re.escape(m), d)], [x.span() for x in re.finditer(re.escape(m), self.data)])
                    self.assertEqual(scan_windows.holds(d, m), m in self.data)

    def test_part_of_a_mapping(self):
        for d in self.maps():
            part = romfs.mapped_part(d, 5000, 90000)
            self.assertEqual((len(part), part[:]), (85000, self.data[5000:90000]))

    def test_shared_windows_release_each_range_once(self):
        class Data(bytes):
            def madvise(self, how, start, n): released.append((start, start + n))
        d = Data(self.window * 3 + 57)
        expected = [(a, min(a + self.window, len(d))) for a in range(0, len(d), self.window)]
        released = []
        self.assertFalse(shader_blob.may_hold_shaders(d))
        self.assertEqual(released, expected)
        released.clear()
        self.assertFalse(shader_generic.gen_streams(d, '/empty', shader_generic.GenState(len(d), False), 0))
        self.assertEqual(released, expected)

    def test_shared_windows_keep_crossing_markers(self):
        class Data(bytearray):
            def madvise(self, *args): pass
        for m in (shader_key.CTL_MAGIC, b'BNSH\0\0\0\0', b'BAHS', b'\x91\x68\x86\x19', shader_objects.MGFX, shader_objects.NEEDLE, bundle_members.SUMO_NX, bundle_members.NVNSH, b'Yaz0'):
            for shift in range(len(m)):
                d = Data(self.window + 32)
                if m == b'Yaz0': d[:4] = b'SARC'
                pos = self.window - shift
                d[pos:pos + len(m)] = m
                self.assertTrue(shader_blob.may_hold_shaders(d), (m, shift))

    def test_shared_windows_merge_streams_in_order(self):
        markers = [b'\x78\x01', b'\x78\x5e', b'\x78\x9c', b'\x78\xda', b'\x1f\x8b\x08', decomp.ZSTD_MAGIC, decomp.LZ4_FRAME_MAGIC]
        data = bytearray(1 + self.window * (len(markers) * 4 + 1))
        for i, marker in enumerate(markers):
            for shift in range(4):
                pos = (1 + i * 4 + shift) * self.window - shift
                data[pos:pos + len(marker)] = marker
        expected = sorted(m.start() for r in shader_generic.GEN_STREAMS for m in r.finditer(data))
        with tempfile.TemporaryFile() as f:
            f.write(b'abc' + data); f.flush()
            with romfs._Map(f.fileno(), 3, len(data)) as d:
                self.assertEqual(list(shader_generic.gen_stream_starts(d)), expected)

    def test_gives_every_page_back(self):
        for d in self.maps():
            gone, real = [], getattr(d, 'mapping', d)
            class Map:
                def madvise(self, how, start, n, real=real, gone=gone): real.madvise(how, start, n); gone.append((how, start, start + n))
            class View:
                mapping, delta = Map(), getattr(d, 'delta', 0)
                def __len__(self, d=d): return len(d)
            last = None
            for a, b in scan_windows.search_windows(View()):
                self.assertLessEqual(b - a, self.window)
                if last is not None: self.assertGreaterEqual(gone[-1][2], View.delta + last)   # the one before is gone when the next is read
                last = b
            self.assertEqual({h for h, _, _ in gone}, {mmap.MADV_DONTNEED})
            self.assertEqual((gone[0][1], gone[-1][2]), (0, View.delta + len(d)))
            self.assertTrue(all(x[2] >= y[1] for x, y in zip(gone, gone[1:])))

    def test_range_stops_at_its_end_and_keeps_a_crossing_marker(self):
        for d in self.maps():
            for start in (0, 1, 7, self.window - 5):
                at = start + self.window - 2
                magic = self.data[at:at + 32]
                for end in (at + 31, at + 32, len(d)):
                    self.assertEqual(scan_windows.find_magic(d, magic, start, end), self.data.find(magic, start, end))

    def test_accepted_sections_outlive_the_mapping(self):
        from prepare.tests.test_split_generic import nvn1, nvn2
        from prepare.tests.test_unity_text_glslc import GLSLC_MAGIC
        for stage, count in ((nvn1, 1), (nvn1, 2), (nvn2, 1), (nvn2, 2)):
            with self.subTest(stage=stage.__name__, count=count), tempfile.TemporaryFile() as f:
                data = bytearray(self.window - 2)
                data[:4] = GLSLC_MAGIC
                size, first, stride = (0x44, 0x90, 0x90) if stage == nvn1 else (0x5c, 0xa8, 0x98)
                if stage == nvn2: struct.pack_into('<I', data, 0x30, 0xc9)
                pair = [stage('vs', 1), stage('ps', 2)][:count]
                for i, (ctl, code) in enumerate(pair):
                    s = first + stride * i
                    struct.pack_into('<3I', data, s, len(ctl) + len(code), len(data), 0)
                    struct.pack_into('<4I', data, s + 0x30, 0, len(ctl), len(code), len(ctl))
                    data += ctl + code
                struct.pack_into('<3I', data, size, len(data), 0, count)
                f.write(data); f.flush()
                with romfs.mapped_bytes(f) as d: got = shader_glslc.glslc_shaders(d, 'program')
                self.assertEqual([(c, k) for _, _, c, k in got], pair)
                self.assertEqual(shader_program.var_pairs(got), {tuple(shader_program.skey(*p) for p in pair)} if count == 2 else set())

    def test_partition_probes_do_not_copy_unrelated_data(self):
        from prepare.tests.test_split_generic import nvn1, record, zstd
        from prepare.tests.test_unity_text_glslc import GLSLC_MAGIC
        class Partition(romfs._Map):
            longest = largest_copy = 0
            def __getitem__(self, key):
                value = super().__getitem__(key)
                if isinstance(key, slice): self.largest_copy = max(self.largest_copy, len(value))
                return value
            def find(self, value, start=0, end=None):
                if end is not None: self.longest = max(self.longest, end - start)
                return super().find(value, start, end)
        pair = [nvn1('vs', 1), nvn1('ps', 2)]
        keys = tuple(shader_program.skey(*stage) for stage in pair)
        size, delta, tail = 4 << 20, 147, record(pair)
        for case in ('outside', 'inside', 'frame'):
            with self.subTest(case), tempfile.TemporaryFile() as f:
                f.seek(delta)
                if case == 'frame': f.write(b'DATA' + zstd.compress(b'payload'))
                else:
                    # Two unrelated markers, with a length that runs past the candidate or fits but has no stage.
                    f.write(GLSLC_MAGIC)
                    f.seek(delta + 0x44); f.write(struct.pack('<I', size - len(tail)))
                    c = delta + self.window - 2
                    f.seek(c); f.write(shader_key.CTL_MAGIC)
                    f.seek(c + 0x20); f.write(struct.pack('<I', size if case == 'outside' else size // 2))
                f.seek(delta + size - len(tail)); f.write(tail); f.flush()
                with Partition(f.fileno(), delta, size) as d, mock.patch.object(split_config, 'GENERIC', True):
                    _, found, pairs, _ = scan_files.scan_buffer(d, 'part.ucas', 'part.ucas', d[:16], shader_program.Shaders(), {})
                self.assertEqual((set(found), pairs), (set(keys), {keys}))
                self.assertLess(d.largest_copy, 1 << 20)
                self.assertLessEqual(d.longest, self.window + 16)


if __name__ == '__main__': unittest.main()
