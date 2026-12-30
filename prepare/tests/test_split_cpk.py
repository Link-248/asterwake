#!/usr/bin/env python3
"""CRI CPK CRILAYLA native C decoder (prepare/formats/cpk_crilayla.c) and parallel CPK archive workers (prepare_split.py).
Verifies bit-for-bit equivalence with the Python decoder across all length/offset forms, ASan/UBSan safety on malformed streams,
held-reader reuse, and deterministic parallel CPK scanning via InterpreterPoolExecutor."""
import atexit
import concurrent.futures
import contextlib
import io
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'prepare/tests')]; import prepare  # noqa: E702 (its folders)
import cpk

_libnxcpk = []


def libnxcpk():
    """Compile prepare/formats/cpk_crilayla.c once with the host C compiler; None when cc is absent."""
    if not _libnxcpk:
        lib = None
        if shutil.which('cc'):
            tmp = tempfile.mkdtemp()
            atexit.register(shutil.rmtree, tmp, True)
            lib = os.path.join(tmp, 'libnxcpk.dylib' if sys.platform == 'darwin' else 'libnxcpk.so')
            src = os.path.join(os.path.dirname(os.path.abspath(cpk.__file__)), 'cpk_crilayla.c')
            r = subprocess.run(
                ['cc', '-dynamiclib' if sys.platform == 'darwin' else '-shared', '-fPIC', '-O3', '-Wall', '-Wextra', '-Werror', '-o', lib, src],
                capture_output=True, text=True,
            )
            if r.returncode:
                raise AssertionError(f'libnxcpk does not build:\n{r.stdout}{r.stderr}')
        _libnxcpk.append(lib)
    return _libnxcpk[0]


def encode_crilayla(raw, *, ops=None, trail=b''):
    """Encode raw (>= 0x100 bytes) into a valid CRILAYLA buffer.
    ops: optional list of ('lit', byte) or ('ref', back, ln) tokens in reverse decode order;
    when omitted, uses a greedy backwards LZ matcher covering all CRILAYLA length tiers."""
    assert len(raw) >= 0x100
    prefix = raw[:0x100]
    usz = len(raw) - 0x100
    bits = []

    def emit(val, n):
        bits.append(format(val, f'0{n}b'))

    if ops is None:
        w = len(raw) - 1
        while w >= 0x100:
            best_len, best_back = 0, 0
            max_back = min(8194, len(raw) - 1 - w)
            max_len = min(w - 0x100 + 1, 600)
            if max_back >= 3 and max_len >= 3:
                # Search a few candidate distances (small RLE + recent + far) to exercise every path.
                for back in range(3, min(max_back + 1, 96)):
                    ln = 0
                    while ln < max_len and raw[w - ln] == raw[w + back - ln]:
                        ln += 1
                    if ln > best_len:
                        best_len, best_back = ln, back
                        if best_len == max_len:
                            break
            if best_len >= 3:
                emit(1, 1)
                emit(best_back - 3, 13)
                rem = best_len - 3
                if rem < 3:
                    emit(rem, 2)
                else:
                    emit(3, 2); rem -= 3
                    if rem < 7:
                        emit(rem, 3)
                    else:
                        emit(7, 3); rem -= 7
                        if rem < 31:
                            emit(rem, 5)
                        else:
                            emit(31, 5); rem -= 31
                            while rem >= 255:
                                emit(255, 8); rem -= 255
                            emit(rem, 8)
                w -= best_len
            else:
                emit(0, 1)
                emit(raw[w], 8)
                w -= 1
    else:
        for op in ops:
            if op[0] == 'lit':
                emit(0, 1)
                emit(op[1], 8)
            else:
                _, back, ln = op
                emit(1, 1)
                emit(back - 3, 13)
                rem = ln - 3
                if rem < 3:
                    emit(rem, 2)
                else:
                    emit(3, 2); rem -= 3
                    if rem < 7:
                        emit(rem, 3)
                    else:
                        emit(7, 3); rem -= 7
                        if rem < 31:
                            emit(rem, 5)
                        else:
                            emit(31, 5); rem -= 31
                            while rem >= 255:
                                emit(255, 8); rem -= 255
                            emit(rem, 8)

    bitstr = ''.join(bits)
    if len(bitstr) % 8:
        bitstr += '0' * (8 - len(bitstr) % 8)
    comp = bytes(int(bitstr[i:i + 8], 2) for i in range(0, len(bitstr), 8))[::-1]
    return b'CRILAYLA' + struct.pack('<II', usz, len(comp)) + comp + prefix + trail


def make_utf_table(table_name, columns, rows):
    """Build a minimal big-endian CRI @UTF table (storage 0x50 per-row, types 4/6/0xa)."""
    strings = bytearray(b'<NULL>\0')
    str_off = {}

    def intern(s):
        if s not in str_off:
            str_off[s] = len(strings)
            strings.extend(s.encode('utf-8') + b'\0')
        return str_off[s]

    tn = intern(table_name)
    col_defs = bytearray()
    row_width = 0
    fmts = {4: ('>I', 4), 6: ('>Q', 8), 0xa: ('>I', 4)}
    for name, typ in columns:
        col_defs.append(0x50 | typ)
        col_defs.extend(struct.pack('>I', intern(name)))
        row_width += fmts[typ][1]
    row_bytes = bytearray()
    for r in rows:
        for name, typ in columns:
            val = r[name]
            if typ == 0xa:
                val = intern(val)
            row_bytes.extend(struct.pack(fmts[typ][0], val))
    rows_off = 0x18 + len(col_defs)
    strings_off = rows_off + len(row_bytes)
    data_off = strings_off + len(strings)
    body = struct.pack('>HHIIIHHI', 0, rows_off, strings_off, data_off, tn, len(columns), row_width, len(rows))
    body += bytes(col_defs) + bytes(row_bytes) + bytes(strings)
    return b'@UTF' + struct.pack('>I', len(body)) + body


def make_cpk(entries):
    """Build a valid CRI CPK archive from [(dir_name, file_name, stored_bytes, extract_size), ...]."""
    content_off = 0x800
    toc_rows = []
    content = bytearray()
    for dname, fname, stored, esize in entries:
        off = len(content)
        content.extend(stored)
        if len(content) % 16:
            content.extend(bytes(16 - len(content) % 16))
        toc_rows.append({
            'DirName': dname,
            'FileName': fname,
            'FileSize': len(stored),
            'ExtractSize': esize,
            'FileOffset': off,
        })
    toc_off = content_off + len(content)
    hdr_utf = make_utf_table('CpkHeader', [('TocOffset', 6), ('ContentOffset', 6)], [{'TocOffset': toc_off, 'ContentOffset': content_off}])
    toc_utf = make_utf_table(
        'CpkTocInfo',
        [('DirName', 0xa), ('FileName', 0xa), ('FileSize', 4), ('ExtractSize', 4), ('FileOffset', 6)],
        toc_rows,
    )
    out = bytearray(toc_off + 0x10 + len(toc_utf))
    out[0:4] = b'CPK '
    struct.pack_into('<II', out, 4, 0xff, len(hdr_utf))
    out[0x10:0x10 + len(hdr_utf)] = hdr_utf
    out[content_off:content_off + len(content)] = content
    out[toc_off:toc_off + 4] = b'TOC '
    struct.pack_into('<II', out, toc_off + 4, 0xff, len(toc_utf))
    out[toc_off + 0x10:toc_off + 0x10 + len(toc_utf)] = toc_utf
    return bytes(out)


def make_pgdat(members):
    """Build a PlatinumGames DAT container holding [(name, data), ...] (bundle_members.pgdat_members)."""
    n = len(members)
    name_len = max((len(nm) for nm, _ in members), default=4) + 1
    offs_at = 0x20
    exts_at = offs_at + 4 * n
    names_at = exts_at + 4 * n
    sizes_at = names_at + 4 + name_len * n
    data_at = (sizes_at + 4 * n + 0xf) & ~0xf
    offs, sizes, exts, names = [], [], bytearray(), bytearray(struct.pack('<I', name_len))
    blob = bytearray()
    for nm, data in members:
        offs.append(data_at + len(blob))
        sizes.append(len(data))
        ext = os.path.splitext(nm)[1].lstrip('.').encode('ascii')[:3]
        exts.extend(ext.ljust(4, b'\0'))
        names.extend(nm.encode('ascii').ljust(name_len, b'\0'))
        blob.extend(data)
        if len(blob) % 16:
            blob.extend(bytes(16 - len(blob) % 16))
    out = bytearray(data_at)
    struct.pack_into('<4sIIIIII', out, 0, b'DAT\0', n, offs_at, exts_at, names_at, sizes_at, 0)
    struct.pack_into(f'<{n}I', out, offs_at, *offs)
    out[exts_at:exts_at + len(exts)] = exts
    out[names_at:names_at + len(names)] = names
    struct.pack_into(f'<{n}I', out, sizes_at, *sizes)
    return bytes(out) + bytes(blob)


class NativeCrilayla(unittest.TestCase):
    def setUp(self):
        self.lib = libnxcpk()
        if not self.lib:
            self.skipTest('no C compiler for libnxcpk')

    def both(self, stream):
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop(cpk.CPK_LIB_ENV, None)
            py = cpk.crilayla(stream)
        with mock.patch.dict(os.environ, {cpk.CPK_LIB_ENV: self.lib}):
            c = cpk.crilayla(stream)
        return py, c

    def test_edge_lengths_offsets_and_overlaps(self):
        cases = []
        # 1. Empty tail (usz == 0)
        cases.append(('empty_tail', bytes(range(256)), encode_crilayla(bytes(range(256)), ops=[])))
        # 2. Trailing alignment bytes after raw 0x100 prefix
        raw_pad = bytes((i * 37) & 0xff for i in range(0x100 + 64))
        cases.append(('trailing_pad', raw_pad, encode_crilayla(raw_pad, trail=b'\xaa\xbb\xcc\xdd')))
        # 3. Pure literals (random bytes)
        rng = random.Random(12345)
        lit_raw = bytes(rng.randrange(256) for _ in range(0x100 + 513))
        cases.append(('all_literals', lit_raw, encode_crilayla(lit_raw, ops=[('lit', b) for b in reversed(lit_raw[0x100:])])))
        # 4. Exact length tiers: 3, 4, 5, 6, 12, 13, 16, 17, 43, 44, 298, 299, 600 (multi-255)
        for ln in (3, 4, 5, 6, 12, 13, 16, 17, 43, 44, 298, 299, 600):
            tail = b'ABCD' * ((ln + 32) // 4 + 2)
            raw = bytes(range(256)) + tail
            cases.append((f'tier_ln_{ln}', raw, encode_crilayla(raw)))
        # 5. Overlapping RLE matches (back < ln) including period 3, 4, 5, 7, 15
        for back in (3, 4, 5, 7, 15):
            seed = bytes(range(10, 10 + back))
            raw = bytes(range(256)) + seed * 80
            ops = [('lit', b) for b in reversed(seed)] + [('ref', back, len(raw) - 0x100 - back)]
            cases.append((f'rle_back_{back}', raw, encode_crilayla(raw, ops=ops)))
        # 6. Maximum offset (back == 8194 = 0x1fff + 3)
        block = bytes((i * 19 + 3) & 0xff for i in range(40))
        mid = bytes((i * 73 + 11) & 0xff for i in range(8194 - len(block)))
        raw_max = bytes(range(256)) + block + mid + block
        ops_max = [('lit', b) for b in reversed(mid + block)] + [('ref', 8194, len(block))]
        cases.append(('max_offset_8194', raw_max, encode_crilayla(raw_max, ops=ops_max)))
        # 7. Exact back == ln boundary (ln=16 and ln=17)
        for ln in (16, 17):
            pat = bytes((i * 29 + 5) & 0xff for i in range(ln))
            raw = bytes(range(256)) + pat + pat
            ops = [('lit', b) for b in reversed(pat)] + [('ref', ln, ln)]
            cases.append((f'back_eq_ln_{ln}', raw, encode_crilayla(raw, ops=ops)))

        for name, expected, stream in cases:
            with self.subTest(case=name):
                py, c = self.both(stream)
                self.assertEqual(py, expected)
                self.assertEqual(c, expected)
                self.assertIsInstance(c, bytes)

    def test_random_fuzz_parity(self):
        rng = random.Random(20261230)
        for i in range(150):
            prefix = rng.randbytes(0x100)
            parts = []
            for _ in range(rng.randint(1, 25)):
                kind = rng.randrange(4)
                if kind == 0:
                    parts.append(rng.randbytes(rng.randint(1, 32)))
                elif kind == 1:
                    pat = rng.randbytes(rng.randint(1, 8))
                    parts.append(pat * rng.randint(2, 40))
                elif kind == 2:
                    parts.append(bytes([rng.randrange(256)]) * rng.randint(4, 350))
                else:
                    if parts:
                        parts.append(rng.choice(parts)[:64])
            raw = prefix + b''.join(parts)
            stream = encode_crilayla(raw)
            py, c = self.both(stream)
            self.assertEqual(py, raw, f'python mismatch on case {i}')
            self.assertEqual(c, raw, f'C mismatch on case {i}')

    def test_native_is_used_and_errors_do_not_fallback(self):
        with mock.patch.dict(os.environ, {cpk.CPK_LIB_ENV: os.path.join(tempfile.gettempdir(), 'no-such-libnxcpk.so')}):
            with self.assertRaises(ValueError):
                cpk.crilayla(encode_crilayla(bytes(0x110)))

    def test_malformed_streams_raise_value_error(self):
        good = encode_crilayla(bytes(range(256)) + b'hello world!' * 20)
        bad_cases = [
            b'',
            b'NOTCRILAYLA' + bytes(300),
            b'CRILAYLA' + bytes(4),
            b'CRILAYLA' + struct.pack('<II', 10, 0xffffffff) + bytes(300),
            b'CRILAYLA' + struct.pack('<II', 10, 0) + bytes(0xff),   # short raw prefix
            b'CRILAYLA' + struct.pack('<II', 10, 0) + bytes(0x100),  # 0 comp bytes for usz=10
            good[:0x10] + b'\xff' * 4 + bytes(0x100),                # OOB backreference
        ]
        # Match running past 0x100 into raw prefix (ln=10 with usz=4)
        overrun = encode_crilayla(bytes(0x104), ops=[('lit', 1), ('ref', 3, 10)])
        bad_cases.append(overrun)
        with mock.patch.dict(os.environ, {cpk.CPK_LIB_ENV: self.lib}):
            for idx, bad in enumerate(bad_cases):
                with self.subTest(idx=idx):
                    with self.assertRaises(ValueError):
                        cpk.crilayla(bad)

    def test_asan_ubsan_c_harness(self):
        src = os.path.join(os.path.dirname(os.path.abspath(cpk.__file__)), 'cpk_crilayla.c')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
int cpk_crilayla(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len);
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; p[2] = (v >> 16) & 0xff; p[3] = (v >> 24) & 0xff;
}
int main(void) {
    uint8_t dst[512];
    uint8_t buf[512];
    memset(buf, 0, sizeof(buf));
    /* NULL and bad headers */
    assert(cpk_crilayla(NULL, 300, dst, 256) < 0);
    assert(cpk_crilayla(buf, 300, NULL, 256) < 0);
    assert(cpk_crilayla(buf, 8, dst, 256) < 0);
    memcpy(buf, "CRILAYLA", 8);
    /* csz overflow & short prefix */
    wr32(buf + 8, 16); wr32(buf + 12, 0xffffffffu);
    assert(cpk_crilayla(buf, 300, dst, 0x110) < 0);
    wr32(buf + 8, 0); wr32(buf + 12, 0);
    assert(cpk_crilayla(buf, 0x10f, dst, 0x100) < 0);
    /* Valid empty tail */
    for (int i = 0; i < 0x100; i++) buf[0x10 + i] = (uint8_t)i;
    assert(cpk_crilayla(buf, 0x110, dst, 0x100) == 0);
    assert(memcmp(dst, buf + 0x10, 0x100) == 0);
    /* Wrong dst_len */
    assert(cpk_crilayla(buf, 0x110, dst, 0x101) < 0);
    /* Truncated bitstream */
    wr32(buf + 8, 4); wr32(buf + 12, 0);
    assert(cpk_crilayla(buf, 0x110, dst, 0x104) < 0);
    /* OOB backreference (top bit 1, offset 0 -> back=3 at first output byte w=dst_len-1) */
    wr32(buf + 8, 10); wr32(buf + 12, 2);
    buf[0x10] = 0x00; buf[0x11] = 0x80;
    assert(cpk_crilayla(buf, 0x112, dst, 0x10a) < 0);
    /* Multi-255 extended length overrun into raw prefix */
    wr32(buf + 8, 6); wr32(buf + 12, 16);
    memset(buf + 0x10, 0xff, 16);
    assert(cpk_crilayla(buf, 0x120, dst, 0x106) < 0);
    puts("ASAN_OK");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            driver = Path(tmp) / 'driver.c'
            exe = Path(tmp) / 'driver'
            driver.write_text(harness)
            r = subprocess.run(
                ['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                 str(driver), src, '-o', str(exe)],
                capture_output=True, text=True,
            )
            if r.returncode != 0:
                self.skipTest(f'ASan/UBSan unavailable: {r.stderr[:200]}')
            run = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
            self.assertIn('ASAN_OK', run.stdout)

    def test_held_reuses_single_open_and_ignores_mocked_read(self):
        raw = bytes(range(256)) + b'shader-data' * 30
        comp = encode_crilayla(raw)
        archive = make_cpk([('dir', 'a.dat', comp, len(raw)), ('dir', 'b.dat', comp, len(raw))])
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.cpk'
            p.write_bytes(archive)
            ents = cpk.files(str(p))
            opens = 0
            real_open = cpk.open

            def counting_open(*a, **kw):
                nonlocal opens
                opens += 1
                return real_open(*a, **kw)

            with mock.patch.dict(os.environ, {cpk.CPK_LIB_ENV: self.lib}), mock.patch.object(cpk, 'open', counting_open):
                with cpk.held(str(p)):
                    self.assertEqual(cpk.read(str(p), ents[0]), raw)
                    self.assertEqual(cpk.read(str(p), ents[1]), raw)
            self.assertEqual(opens, 1)
            # Mocked read never opens the non-existent path inside held()
            with mock.patch.object(cpk, 'read', lambda path, e: b'ok'):
                with cpk.held('/nonexistent/mocked.cpk'):
                    self.assertEqual(cpk.read('/nonexistent/mocked.cpk', ('x',)), b'ok')


class ParallelCpkWorkers(unittest.TestCase):
    def setUp(self):
        with mock.patch.dict(os.environ, DM_GAME='0400486024DEC000'):
            import prepare_split
            from test_split_targeted import bnsh, ps, vs
        self.prepare_split = prepare_split
        self.bnsh, self.ps, self.vs = bnsh, ps, vs
        self.lib = libnxcpk()

    def build_cpks(self, root):
        cpks = []
        for idx in range(4):
            entries = []
            for j in range(6):
                if j == 2:
                    dat = make_pgdat([(f's{idx}_{j}.bnsh', self.bnsh(self.vs(idx * 10 + j), self.ps(idx * 10 + j)))])
                    if len(dat) < 0x120:
                        dat += bytes(0x120 - len(dat))
                    entries.append(('shader', f'shader_{idx}_{j}.dat', encode_crilayla(dat), len(dat)))
                else:
                    blob = bytes(((idx * 31 + j * 17 + k) & 0xff) for k in range(0x100 + 200))
                    entries.append(('data', f'junk_{idx}_{j}.dat', encode_crilayla(blob), len(blob)))
            p = root / f'data{idx:02d}.cpk'
            p.write_bytes(make_cpk(entries))
            cpks.append((str(p), p.name))
        return cpks

    @unittest.skipUnless(hasattr(concurrent.futures, 'InterpreterPoolExecutor'), 'needs interpreters (Python 3.14)')
    def test_parallel_cpk_matches_serial_in_order(self):
        ps = self.prepare_split
        import scan_cache, scan_pool, shader_archives, shader_zip, split_config
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / 'romfs'
            root.mkdir()
            files = self.build_cpks(root)
            jobs, _ = shader_archives.cpk_jobs(files, parts=8)
            self.assertGreaterEqual(len(jobs), 4)
            self.assertTrue(all(shader_archives.is_cpk_job(j) for j in jobs))

            env = {'DM_GAME': '0400486024DEC000'}
            if self.lib:
                env[cpk.CPK_LIB_ENV] = self.lib
            with mock.patch.dict(os.environ, env), mock.patch.object(sys, 'argv', ['shader_split.py', str(root), 'main']):
                def run(width):
                    scan = ps.PrepareScan(None, width, None)
                    said = io.StringIO()
                    with mock.patch.object(split_config, 'PREPARE_SCAN', scan), contextlib.redirect_stdout(said):
                        serial = scan_pool.InProcess(split_config._pool_init, (None, {}, {}))
                        workers = scan.archive_workers(jobs, None, {})
                        self.assertEqual(workers is not None, width > 1)
                        with workers or serial as ex:
                            res = scan_pool.pooled(ex, jobs, len(jobs))
                    return res, said.getvalue()

                one, _ = run(1)
                many, said = run(3)
                self.assertEqual(many, one)
                self.assertEqual(sum(len(r[1]) for r in many), 8)   # 4 CPKs × (1 VS + 1 PS)
                self.assertIn(f'progress: {len(jobs)}/{len(jobs)}', said)
                self.assertNotIn('the file workers stopped', said)

    @unittest.skipUnless(hasattr(concurrent.futures, 'InterpreterPoolExecutor'), 'needs interpreters (Python 3.14)')
    def test_cpk_large_entry_handoff_avoids_duplicate_red(self):
        ps = self.prepare_split
        import scan_cache, scan_pool, shader_archives, shader_zip, split_config
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / 'romfs'
            root.mkdir()
            # Chunk 0 has a broken entry followed by a huge entry (> WORKER_FILE); chunk 1 is normal.
            bad = b'CRILAYLA' + struct.pack('<II', 50, 0) + bytes(0x100)   # corrupt stream
            big_raw = bytes(0x100 + 2048)
            big_comp = encode_crilayla(big_raw)
            good_dat = make_pgdat([('ok.bnsh', self.bnsh(self.vs(77), self.ps(77)))])
            if len(good_dat) < 0x120:
                good_dat += bytes(0x120 - len(good_dat))
            p0 = root / 'a.cpk'
            p0.write_bytes(make_cpk([('d', 'bad.dat', bad, 50), ('d', 'huge.dat', big_comp, len(big_raw))]))
            p1 = root / 'b.cpk'
            p1.write_bytes(make_cpk([('d', 'good.dat', encode_crilayla(good_dat), len(good_dat))]))
            jobs = [(str(p0), p0.name, tuple(cpk.files(str(p0)))), (str(p1), p1.name, tuple(cpk.files(str(p1))))]

            env = {'DM_GAME': '0400486024DEC000'}
            if self.lib:
                env[cpk.CPK_LIB_ENV] = self.lib
            with mock.patch.dict(os.environ, env), mock.patch.object(sys, 'argv', ['shader_split.py', str(root), 'main']), \
                 mock.patch.object(split_config, 'WORKER_FILE', 1024):
                scan1 = ps.PrepareScan(None, 1, None)
                s1 = io.StringIO()
                with mock.patch.object(split_config, 'PREPARE_SCAN', scan1), contextlib.redirect_stdout(s1):
                    one = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {}, {})), jobs, len(jobs))

                scan2 = ps.PrepareScan(None, 2, None)
                s2 = io.StringIO()
                with mock.patch.object(split_config, 'PREPARE_SCAN', scan2), contextlib.redirect_stdout(s2):
                    with scan2.archive_workers(jobs, None, {}) as ex:
                        many = scan_pool.pooled(ex, jobs, len(jobs))

                self.assertEqual(many, one)
                self.assertEqual([l for l in s2.getvalue().splitlines() if '[RED]' in l],
                                 [l for l in s1.getvalue().splitlines() if '[RED]' in l])

    @unittest.skipUnless(hasattr(concurrent.futures, 'InterpreterPoolExecutor'), 'needs interpreters (Python 3.14)')
    def test_mixed_cpk_and_non_cpk_archive_jobs(self):
        import zipfile
        ps = self.prepare_split
        import scan_cache, scan_pool, shader_archives, shader_zip, split_config
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / 'romfs'
            root.mkdir()
            cpk_files = self.build_cpks(root)
            zpath = root / 'extra.zip'
            with zipfile.ZipFile(zpath, 'w') as zf:
                zf.writestr('z.bnsh', self.bnsh(self.vs(901), self.ps(901)))
            cpk_j, _ = shader_archives.cpk_jobs(cpk_files, parts=4)
            zip_j, _ = shader_zip.zip_jobs([(str(zpath), zpath.name)])
            jobs = cpk_j + zip_j
            self.assertTrue(any(not shader_archives.is_cpk_job(j) for j in jobs))

            env = {'DM_GAME': '0400486024DEC000'}
            if self.lib:
                env[cpk.CPK_LIB_ENV] = self.lib
            with mock.patch.dict(os.environ, env), mock.patch.object(sys, 'argv', ['shader_split.py', str(root), 'main']):
                scan1 = ps.PrepareScan(None, 1, None)
                with mock.patch.object(split_config, 'PREPARE_SCAN', scan1), contextlib.redirect_stdout(io.StringIO()):
                    one = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {}, {})), jobs, len(jobs))
                scan2 = ps.PrepareScan(None, 3, None)
                said = io.StringIO()
                with mock.patch.object(split_config, 'PREPARE_SCAN', scan2), contextlib.redirect_stdout(said):
                    with scan2.archive_workers(jobs, None, {}) as ex:
                        many = scan_pool.pooled(ex, jobs, len(jobs))
            self.assertEqual(many, one)
            self.assertEqual(sum(len(r[1]) for r in many), 10)   # 8 from CPKs + 2 from ZIP
            self.assertNotIn('the file workers stopped', said.getvalue())

    def test_archive_workers_skips_when_not_needed(self):
        ps = self.prepare_split
        import scan_cache, scan_pool, shader_archives, shader_zip, split_config
        cpk_job = ('/game/data00.cpk', 'data00.cpk', (('a.dat', 0, 10, 10),))
        other_job = ('/game/data.pak', 'data.pak', ('UE_LEGACY', ()))
        scan = ps.PrepareScan(None, 3, None)
        with mock.patch.object(sys, 'argv', ['shader_split.py', '/game/romfs', 'main']):
            self.assertIsNone(scan.archive_workers([], None, {}))
            self.assertIsNone(scan.archive_workers([cpk_job], None, {}))
            self.assertIsNone(scan.archive_workers([other_job, other_job], None, {}))
            # Resume cache leaves only 1 CPK job uncached: skip starting workers
            cache = scan_cache.ScanCache(None)
            cache.have = {0: ('data00.cpk', {}, set(), {})}
            self.assertIsNone(scan.archive_workers([cpk_job, cpk_job], None, {}, cache=cache))


if __name__ == '__main__':
    unittest.main()
