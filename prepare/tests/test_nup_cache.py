"""A zstd extent has one decode budget and, when needed, one anonymous file across all its names and opens."""
import concurrent.futures
import errno
import os
from pathlib import Path
import random
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'app/tests'))
from test_nup import have_zstd, nup, romfs, write_nup

BLOCK = 128 << 10
DATA = b''.join(bytes([i]) * BLOCK for i in range(8))


@unittest.skipUnless(have_zstd(), 'needs zstd')
class Readers(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        root = Path(folder.name)
        rom = root / 'base/romfs'
        rom.mkdir(parents=True)
        for name, data in [('a', DATA), ('alias', DATA), ('a.pak', DATA), ('b', DATA[::-1]), ('c', b'C' * len(DATA)), ('d', b'D' * len(DATA))]:
            (rom / name).write_bytes(data)
        cls.path = str(write_nup(root, root / 'game.nup')) + ':base/romfs/'

    def setUp(self):
        self.temp = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(patch.dict(os.environ, DM_TEMP=str(self.temp)))
        self.enterContext(patch.object(nup, 'SMALL', 1))
        self.enterContext(patch.object(nup, 'REPLAY', BLOCK))
        self.enterContext(patch('shutil.disk_usage')).return_value.free = 1 << 40
        self.enterContext(patch.object(nup, 'HOLD', 0))
        self.enterContext(nup.held())   # as the phone's search runs

    def reader(self, name='a'):
        return romfs.open(self.path + name, 'rb', buffering=0)

    def test_forward_run_and_short_table_rewinds_need_no_copy(self):
        with self.reader() as f, patch.object(tempfile, 'TemporaryFile', wraps=tempfile.TemporaryFile) as make:
            for i in range(12):
                f.seek(0)
                self.assertEqual(f.read(16), DATA[:16])
            self.assertTrue(f.streamed())
            self.assertEqual(f.read(), DATA[16:])
            self.assertTrue(f.streamed())
            make.assert_not_called()

    def archive(self, tag):
        root = self.temp / tag
        (root / 'base/romfs').mkdir(parents=True)
        (root / 'base/romfs/a').write_bytes(tag.encode() * BLOCK)
        return write_nup(root, root / 'new.nup')

    def test_overwrite_preserving_size_and_mtime(self):
        replacement = self.archive('B')
        with romfs.open(f'{replacement}:base/romfs/a', 'rb') as fresh:
            expected = fresh.read()
        for active in (False, True):
            with self.subTest(active=active):
                path = self.archive('A' if active else 'C')
                name = f'{path}:base/romfs/a'
                with romfs.open(name, 'rb', buffering=0) as old:
                    self.assertTrue(old.stage())
                    if not active: old.close()
                    before = path.stat()
                    path.write_bytes(replacement.read_bytes())
                    os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
                    after = path.stat()
                    self.assertTrue(os.path.samestat(before, after))
                    self.assertEqual((before.st_size, before.st_mtime_ns), (after.st_size, after.st_mtime_ns))
                    if before.st_ctime_ns == after.st_ctime_ns: self.skipTest('no observable file change time')
                    with romfs.open(name, 'rb') as new:
                        self.assertEqual(new.read(), expected)
                    if active: self.assertEqual(old.read(), b'A' * BLOCK)

    def test_staged_copy_cannot_mask_damage_with_preserved_mtime(self):
        path = self.archive('A')
        name = f'{path}:base/romfs/a'
        archive, node = nup.resolve(name)
        with archive.open(node) as old:
            self.assertTrue(old.stage())
        before = path.stat()
        with path.open('r+b') as out:
            out.seek(archive.record(node)[1])
            out.write(bytes(4))
        os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
        if path.stat().st_ctime_ns == before.st_ctime_ns: self.skipTest('no observable file change time')
        with self.assertRaises(nup.Error), romfs.open(name, 'rb') as new: new.read()

    def test_refresh_with_unchanged_provider_stat(self):
        path, replacement = self.archive('A'), self.archive('B')
        name = f'{path}:base/romfs/a'
        before = path.stat()
        with romfs.open(name, 'rb', buffering=0) as old:
            self.assertTrue(old.stage())
            path.write_bytes(replacement.read_bytes())
            romfs.refresh_mounts()
            with patch.object(os, 'fstat', return_value=before), patch.object(nup, 'stat', return_value=before):
                archive, node = nup.resolve(name)
            self.assertEqual(archive.read(node), b'B' * BLOCK)
            self.assertEqual(old.read(), b'A' * BLOCK)

    def test_lazy_and_rewound_reads_keep_the_open_mount(self):
        path, replacement = self.archive('A'), self.archive('B')
        name = f'{path}:base/romfs/a'
        with romfs.open(name, 'rb', buffering=0) as stream:
            self.assertEqual(stream.read(4), b'AAAA')
            with patch.object(nup, 'SMALL', BLOCK), romfs.open(name, 'rb', buffering=0) as lazy:
                replacement.replace(path)
                with self.subTest('first read'): self.assertEqual(lazy.read(4), b'AAAA')
                with self.subTest('full load'): self.assertEqual(lazy.read(), b'A' * (BLOCK - 4))
            stream.seek(0)
            with self.subTest('rewind'): self.assertEqual(stream.read(4), b'AAAA')
            with self.subTest('mapping'):
                stream.fileno()
                self.assertEqual(stream.read(4), b'AAAA')
            with romfs.open(name, 'rb') as new: self.assertEqual(new.read(), b'B' * BLOCK)

    def test_rewinds_and_mapping_use_one_source_descriptor(self):
        with self.reader() as warm: warm.read(4)
        with patch.object(nup, 'open_fd', wraps=nup.open_fd) as source, self.reader() as f:
            for _ in range(12):
                f.seek(0)
                self.assertEqual(f.read(16), DATA[:16])
            f.fileno()
            self.assertEqual(source.call_count, 1)

    def test_replaced_mount_does_not_share_a_copy(self):
        # Keep one handle to the old inode open across the replacement.
        path = self.temp / 'mount.nup'
        for tag in ('A', 'B'):
            self.archive(tag).replace(path)
            f = self.enterContext(romfs.open(f'{path}:base/romfs/a', 'rb'))
            f.fileno()
            self.assertEqual(f.read(1), tag.encode())
            if tag == 'A': first = f
        self.assertEqual(first.read(1), b'A')

    def test_cost_includes_skips_and_reopens_but_not_cheap_probes(self):
        with patch.object(tempfile, 'TemporaryFile', wraps=tempfile.TemporaryFile) as make:
            with self.reader() as f:
                self.assertEqual(f.read(), DATA)
                f.seek(0)
                self.assertEqual(f.read(8), DATA[:8])
            with self.reader('alias') as f:
                self.assertTrue(f.streamed())
                self.assertEqual(f.read(16), DATA[:16])
                make.assert_not_called()
                f.seek(-16, 2)
                self.assertEqual(f.read(), DATA[-16:])
                self.assertFalse(f.streamed())
            with self.reader() as f:
                self.assertFalse(f.streamed())
                self.assertEqual(f.read(), DATA)
            self.assertEqual(make.call_count, 1)
            self.assertEqual(make.call_args.kwargs['dir'], str(self.temp))

    def test_independent_opens_and_mappings(self):
        with self.reader() as one, self.reader() as two:
            two.seek(BLOCK + 1)
            fd = one.fileno()
            self.assertFalse(two.streamed())
            fd2 = two.fileno()
            self.assertNotEqual(fd, fd2)
            self.assertTrue(os.path.samestat(os.fstat(fd), os.fstat(fd2)))
            with romfs.mmap.mmap(fd, 0, access=romfs.mmap.ACCESS_READ) as m:
                one.close()
                self.assertEqual(m[-16:], DATA[-16:])
                self.assertEqual(two.read(15), DATA[BLOCK + 1:BLOCK + 16])
                self.assertEqual(two.tell(), BLOCK + 16)
                with self.reader('alias') as three:
                    self.assertEqual(three.tell(), 0)
                    self.assertTrue(os.path.samestat(os.fstat(fd2), os.fstat(three.fileno())))
            self.assertNotIn(fd, romfs._fd_ranges)
        self.assertNotIn(fd2, romfs._fd_ranges)

    def test_room(self):
        with patch('shutil.disk_usage') as usage, patch.object(tempfile, 'TemporaryFile', wraps=tempfile.TemporaryFile) as make:
            usage.return_value.free = nup.STAGE_SPARE + len(DATA) - 1
            with self.reader() as f:
                for off in reversed(range(0, len(DATA), BLOCK)):
                    f.seek(off)
                    self.assertEqual(f.read(BLOCK), DATA[off:off + BLOCK])
                self.assertTrue(f.streamed())
                make.assert_not_called()
                f.fileno()   # a mapping needs the whole file: it takes the spare room too
            usage.return_value.free += 1
            with self.reader('b') as f: self.assertTrue(f.stage())
            self.assertEqual(make.call_count, 2)

    def test_a_pool_worker_shares_nothing(self):
        with patch.object(nup, 'share', False), self.reader() as a, self.reader() as b:
            self.assertFalse(a.stage())
            a.fileno()
            self.assertTrue(b.streamed())
            self.assertEqual(a.read(), b.read())

    def test_two_threads_only_one_copy(self):
        both = threading.Barrier(2, timeout=5)
        def read(i):
            with self.reader() as f:
                both.wait()
                f.seek(i * BLOCK)
                with romfs.mmap.mmap(f.fileno(), 0, access=romfs.mmap.ACCESS_READ) as m:
                    both.wait()
                    self.assertEqual(f.read(BLOCK), m[i * BLOCK:(i + 1) * BLOCK])
                    return m[i * BLOCK]
        with patch.object(tempfile, 'TemporaryFile', wraps=tempfile.TemporaryFile) as make, concurrent.futures.ThreadPoolExecutor(2) as pool:
            self.assertEqual(list(pool.map(read, (1, 5))), [1, 5])
            self.assertEqual(make.call_count, 1)

    def test_out_of_space_mid_copy(self):
        temp = tempfile.TemporaryFile()
        with self.reader() as f, patch.object(tempfile, 'TemporaryFile', return_value=temp) as make, \
             patch.object(temp, 'write', side_effect=OSError(errno.ENOSPC, 'full')):
            self.assertEqual(f.read(), DATA)
            for off in (4 * BLOCK, 2 * BLOCK, BLOCK):
                f.seek(off)
                self.assertEqual(f.read(BLOCK), DATA[off:off + BLOCK])
            self.assertTrue(temp.closed)
            self.assertTrue(f.streamed())
            self.assertEqual(make.call_count, 1)

    def test_quota_is_no_space(self):
        with self.reader() as f, patch.object(tempfile, 'TemporaryFile', side_effect=OSError(errno.EDQUOT, 'quota')):
            self.assertFalse(f.stage())
            self.assertEqual(f.read(), DATA)

    def test_range_reopens_without_space(self):
        with patch.object(nup, '_free', return_value=nup.STAGE_SPARE + len(DATA) - 1), \
             patch.object(tempfile, 'TemporaryFile', wraps=tempfile.TemporaryFile) as make:
            for name, start in [('a', BLOCK), ('alias', 6 * BLOCK), ('a.pak', BLOCK - 5), ('b', 2 * BLOCK)]:
                data = DATA[::-1] if name == 'b' else DATA
                with self.reader(name) as f:
                    self.assertEqual(f.read(3), data[:3])
                    with romfs.byte_ranges(f) as view:
                        self.assertEqual(len(view), len(data))
                        for span in (slice(start, start + 4), slice(start, start + BLOCK), slice(-17, None), slice(7, 4)):
                            self.assertEqual(view[span], data[span])
                    self.assertEqual(f.read(4), data[3:7])
            make.assert_not_called()

    def test_closed_range_reader_does_not_pin_a_copy(self):
        name = f"{self.archive('Z')}:base/romfs/a"
        with patch.object(nup, 'SMALL', BLOCK), romfs.open(name, 'rb', buffering=0) as live, romfs.byte_ranges(live):
            closed = romfs.open(name, 'rb', buffering=0)
            closed.close()
            with self.assertRaises(ValueError): romfs.byte_ranges(closed)
            self.assertEqual(live.member.users, 1)
            self.assertIsNone(closed.tmp)

    def test_small_ranges_do_not_displace_a_large_copy(self):
        first, second = [f'{self.archive(tag)}:base/romfs/a' for tag in ('A', 'B')]
        for middle in (second, self.path + 'b'):
            romfs.refresh_mounts()
            with self.subTest(middle=middle), patch.object(nup, 'SMALL', BLOCK), patch.object(tempfile, 'TemporaryFile', wraps=tempfile.TemporaryFile) as make:
                with self.reader() as f, romfs.byte_ranges(f) as view: self.assertEqual(view[-4:], DATA[-4:])
                for path in (first, middle):
                    with romfs.open(path, 'rb') as f, romfs.byte_ranges(f) as view: self.assertGreater(len(view), 0)
                with self.reader() as f, romfs.byte_ranges(f) as view: self.assertEqual(view[:4], DATA[:4])
                self.assertEqual(make.call_count, 3)

    def completed_frames(self):
        read = nup._Zstd._read_frame
        checked = []
        def count(reader, frame, size):
            data = read(reader, frame, size)
            if frame.pos == reader.length: checked.append(reader.member)
            return data
        self.enterContext(patch.object(nup._Zstd, '_read_frame', count))
        return checked

    def test_range_validation_survives_a_decoder_switch(self):
        checked = self.completed_frames()
        with patch.object(nup, '_free', return_value=0):
            for name in ('a', 'b', 'alias'):
                with self.reader(name) as f, romfs.byte_ranges(f) as view:
                    self.assertEqual(view[:4], DATA[-4:] if name == 'b' else DATA[:4])
            self.assertEqual(len(checked), 2)

    def test_range_refresh_does_not_hide_frame_damage(self):
        path = self.archive('A')
        name = f'{path}:base/romfs/a'
        with patch.object(nup, '_free', return_value=0), romfs.open(name, 'rb', buffering=0) as f:
            with romfs.byte_ranges(f) as view: self.assertEqual(view[:4], b'AAAA')
            with tempfile.TemporaryFile() as damaged:
                damaged.write(path.read_bytes())
                damaged.seek(f.start)
                damaged.write(bytes(4))
                damaged.flush()
                # A new provider descriptor with the same stat and table. An open reader keeps the original.
                with patch.object(nup, 'fd_of', return_value=damaged.fileno()), patch.object(os, 'fstat', return_value=path.stat()):
                    romfs.refresh_mounts()
                    with self.assertRaises(nup.Error), romfs.open(name, 'rb') as new, romfs.byte_ranges(new) as view: view[:4]
                self.assertEqual(f.read(4), b'AAAA')

    def test_range_quota_recovery(self):
        with patch.object(tempfile, 'TemporaryFile', side_effect=OSError(errno.EDQUOT, 'quota')) as make:
            for i in range(8):
                with self.reader() as f, romfs.byte_ranges(f) as view:
                    self.assertEqual(view[i * BLOCK:(i + 1) * BLOCK], DATA[i * BLOCK:(i + 1) * BLOCK])
            self.assertEqual(make.call_count, 1)

    def test_range_replacement(self):
        path, replacement = self.archive('A'), self.archive('B')
        with patch.object(nup, '_free', return_value=0):
            for tag in (b'A', b'B'):
                with romfs.open(f'{path}:base/romfs/a', 'rb') as f, romfs.byte_ranges(f) as view:
                    self.assertEqual(view[:10], tag * 10)
                if tag == b'A': replacement.replace(path)

    def test_range_checks_the_whole_frame_before_a_prefix(self):
        path = self.temp / 'truncated'
        path.write_bytes(nup.zstd().compress(DATA)[:-1])
        with patch.object(nup, '_free', return_value=0), \
             nup._Zstd(path, 0, path.stat().st_size, len(DATA)) as f, self.assertRaises(nup.Error):
            with romfs.byte_ranges(f) as view: view[:4]

    def test_ranges_are_independent_of_the_open_stream(self):
        data = random.Random(88).randbytes(4 * BLOCK)
        path = self.temp / 'pack'
        path.write_bytes(nup.zstd().compress(data))
        with patch.object(nup, '_free', return_value=0), nup._Zstd(path, 0, path.stat().st_size, len(data)) as f:
            self.assertEqual(f.read(11), data[:11])
            with romfs.byte_ranges(f) as view:
                self.assertEqual(view[2 * BLOCK:2 * BLOCK + 4], data[2 * BLOCK:2 * BLOCK + 4])
                self.assertEqual(f.read(BLOCK), data[11:BLOCK + 11])
                self.assertEqual(view[-9:], data[-9:])
            self.assertEqual(f.read(), data[BLOCK + 11:])

    def test_ranges_follow_a_copy_made_during_the_scan(self):
        for other in (False, True):
            with self.subTest(other=other), patch.object(nup, '_free', return_value=0) as space, self.reader() as f, romfs.byte_ranges(f) as view:
                self.assertEqual(view[-4:], DATA[-4:])
                space.return_value = 1 << 40
                with self.reader('alias') as alias:
                    self.assertTrue((alias if other else f).stage())
                read = nup.pread
                with patch.object(nup, 'pread', lambda fd, n, off, read=read: read(fd, min(n, 3333), off)):
                    self.assertEqual(view[BLOCK - 1:2 * BLOCK + 1], DATA[BLOCK - 1:2 * BLOCK + 1])
                with patch.object(nup, 'pread', return_value=b''), self.assertRaises(OSError):
                    view[:4]
                space.return_value = 0

    def test_range_read_failure_does_not_move_the_saved_probe(self):
        checked = self.completed_frames()
        with patch.object(nup, '_free', return_value=0):
            with self.reader() as f, romfs.byte_ranges(f) as view:
                self.assertEqual(view[:4], DATA[:4])
                read = f._read_frame
                def fail(frame, count):
                    read(frame, count)
                    raise OSError(errno.EIO, 'read failed')
                # One bad entry is caught inside the archive scan. The next must still read its own bytes.
                with patch.object(f, '_read_frame', fail), self.assertRaises(OSError):
                    view[4:BLOCK + 4]
            with self.reader() as f, romfs.byte_ranges(f) as view:
                self.assertEqual(view[BLOCK:BLOCK + 4], DATA[BLOCK:BLOCK + 4])
            self.assertEqual(len(checked), 2)  # Check again after a source read failed.

    def test_interleaved_ranges(self):
        both = threading.Barrier(2, timeout=5)
        checked = self.completed_frames()
        def read(order):
            with self.reader() as f, romfs.byte_ranges(f) as view:
                for i in order:
                    both.wait()
                    off = i * BLOCK
                    self.assertEqual(view[off:off + 4], DATA[off:off + 4])
                    self.assertEqual(view[off:off + BLOCK], DATA[off:off + BLOCK])
        for free in (0, 1 << 40):
            with patch.object(nup, '_free', return_value=free), concurrent.futures.ThreadPoolExecutor(2) as pool, \
                 patch.object(tempfile, 'TemporaryFile', wraps=tempfile.TemporaryFile) as make:
                list(pool.map(read, [(1, 1, 5, 2), (3, 0, 2, 2)]))
                self.assertEqual(make.call_count, int(bool(free)))
                self.assertEqual(len(checked), 1)
                checked.clear()

    def test_a_copy_in_the_spare_room_goes_at_close(self):
        with patch('shutil.disk_usage') as usage:
            for free, closed in ((nup.STAGE_SPARE - 1, True), (nup.STAGE_SPARE, False)):
                usage.return_value.free = free
                with self.reader() as f: f.fileno(); tmp = f.member.tmp
                self.assertEqual(tmp.closed, closed)

    def test_partial_copy_discarded_on_error(self):
        temp = tempfile.TemporaryFile()
        with self.reader() as f, patch.object(tempfile, 'TemporaryFile', return_value=temp), \
             patch.object(temp, 'write', side_effect=OSError(errno.EIO, 'write failed')):
            with self.assertRaisesRegex(OSError, 'write failed'): f.fileno()
            self.assertTrue(temp.closed)
            self.assertTrue(f.streamed())
        with self.reader() as f:
            f.fileno()
            self.assertEqual(f.read(), DATA)

    def test_copy_goes_when_the_search_ends(self):
        with patch.object(nup, '_held', None):
            with self.assertRaisesRegex(ValueError, 'search failed'), nup.held(), self.reader() as f:
                f.fileno()
                tmp = f.member.tmp
                f.close()
                self.assertFalse(tmp.closed)   # still there for the next open
                raise ValueError('search failed')
            self.assertTrue(tmp.closed)
            with self.reader() as f:
                f.fileno()
                tmp = f.member.tmp
            self.assertTrue(tmp.closed)

    def test_copies_do_not_pile_up(self):
        with self.reader('b') as kept, patch('shutil.disk_usage') as usage:
            usage.return_value.free = 1 << 40
            kept.stage()
            idle = []
            for name in ('a', 'c'):
                with self.reader(name) as f: f.stage(); idle.append(f.member.tmp)
            self.assertEqual([t.closed for t in idle], [False, False])
            with self.reader('a.pak') as f:   # a's own bytes stored once: the same copy
                self.assertFalse(f.streamed())
            usage.return_value.free = 0
            self.enterContext(self.reader('d')).stage()
            self.assertEqual([t.closed for t in idle], [True, True])   # no room: every copy nobody reads goes
            self.assertEqual(kept.read(3), DATA[-3:][::-1])


if __name__ == '__main__': unittest.main()
