"""Differential and correctness tests for libnxfastprep (dm/tools/nxfastprep.c & nxfastprep.py)."""
import concurrent.futures
import importlib.util
import mmap
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[3]
TOOLS = REPO / 'dm/tools'
GFX_TOOLS = REPO / 'dm/gfx/tools'
sys.path[:0] = [str(TOOLS), str(GFX_TOOLS)]
import capstone  # noqa: E402
import nxfastprep  # noqa: E402
with patch.dict(os.environ, DM_GAME='0400486024DEC000'):
    import shader_split as split  # noqa: E402

_LIB = []


def build_lib():
    if not _LIB:
        cc = shutil.which('clang') or shutil.which('cc') or shutil.which('gcc')
        if not cc:
            _LIB.append(None)
        else:
            tmp = tempfile.mkdtemp(prefix='nxfastprep_test_')
            ext = 'dylib' if sys.platform == 'darwin' else 'so'
            out = os.path.join(tmp, f'libnxfastprep.{ext}')
            flag = '-dynamiclib' if sys.platform == 'darwin' else '-shared'
            cmd = [cc, '-O3', '-std=c11', '-fPIC', flag, '-pthread', str(TOOLS / 'nxfastprep.c'), '-o', out]
            r = subprocess.run(cmd, capture_output=True, text=True)
            if r.returncode != 0:
                raise AssertionError(f'libnxfastprep build failed:\n{r.stdout}{r.stderr}')
            _LIB.append(out)
    return _LIB[0]


def make_synthetic_nro():
    """Construct a valid ARM64 NRO exercising x18, svc, tpidr, cntpct/cntvct, ctr, sp_align,
    exclusive_order, store_load, flag_store, ring push/pop, NaN fill, odd_sp, spin waits, and branch_entries."""
    NOP = 0xD503201F
    RET = 0xD65F03C0
    text_sz, ro_sz, data_sz = 0x4000, 0x1000, 0x1000
    raw = bytearray(text_sz + ro_sz + data_sz)
    # NRO0 header at +0x10, MOD0 offset at +0x04
    mod0 = text_sz + ro_sz + 0x800
    struct.pack_into('<I', raw, 4, mod0)
    raw[0x10:0x14] = b'NRO0'
    struct.pack_into('<I', raw, 0x18, len(raw))
    struct.pack_into('<7I', raw, 0x20, 0, text_sz, text_sz, ro_sz, text_sz + ro_sz, data_sz, 0)
    raw[0x40:0x60] = bytes(range(0x20))
    # Minimal MOD0 header (magic + dynamic/bss/eh_frame offsets relative to MOD0)
    raw[mod0:mod0 + 4] = b'MOD0'
    struct.pack_into('<iiiiii', raw, mod0 + 4, 0x100, 0, 0, 0, 0, 0)

    # Fill code area [0x100, text_sz) with NOPs
    for o in range(0x100, text_sz, 4):
        struct.pack_into('<I', raw, o, NOP)

    def put(off, words):
        for i, w in enumerate(words):
            struct.pack_into('<I', raw, off + 4 * i, w)

    # 1. Exclusive order sites (ldxr / stxr / ldxp / stxp) + exclusive window with x18
    put(0x100, [
        0x085F7C08,  # ldxr w8, [x0] (upgraded to ldaxr)
        0x08027C08,  # stxr w2, w8, [x0] (upgraded to stlxr)
        0x887F0008,  # ldxp w8, w0, [x0]
        0x88220008,  # stxp w2, w8, w0, [x0]
        RET,
    ])

    # 2. Store-load site: stlr w8, [x0]; ldr w9, [x1]
    put(0x140, [
        0x889FFC08,  # stlr w8, [x0]
        0xB9400029,  # ldr w9, [x1] -> ldar w9, [x1]
        RET,
    ])

    # 3. Flag store site: mov w8, #1; str w8, [x0]; ldar w9, [x1]; cbz w9, +8
    put(0x180, [
        0x52800028,  # movz w8, #1
        0xB9000008,  # str w8, [x0]
        0x88DFFC29,  # ldar w9, [x1]
        0x34000049,  # cbz w9, +8
        NOP,
        RET,
    ])

    # 4. Ring push & pop sites
    put(0x200, [
        0xB940002A,  # ldr w10, [x1]
        0x12001D4B,  # and w11, w10, #0xff
        0xF82B7808,  # str x8, [x0, w11, uxtw #3]  (push site!)
        0x1100054C,  # add w12, w10, #1
        0xB900002C,  # str w12, [x1]
        RET,
    ])
    put(0x240, [
        0xB940002A,  # ldr w10, [x1, #0]  (head)
        0xB940042D,  # ldr w13, [x1, #4]  (tail -> pop site!)
        0x6B0D015F,  # cmp w10, w13
        0x54000080,  # b.eq +16
        0x12001D4B,  # and w11, w10, #0xff
        0xF86B7808,  # ldr x8, [x0, w11, uxtw #3]
        RET,
    ])

    # 5. NaN fill site: ldrb w8, [x0]; cbnz w8, +16; mov w9, #0x7fbfffff; str w9, [x1]; ret
    put(0x280, [
        0x39400008,  # ldrb w8, [x0]
        0x35000068,  # cbnz w8, +12 (-> 0x290)
        0x12B00809,  # mov w9, #0x7fbfffff
        0xB9000029,  # str w9, [x1]
        RET,
    ])

    # 6. Odd SP frame: sub sp, sp, #0x28; str x0, [sp, #0x10]; add sp, sp, #0x28; ret
    put(0x2C0, [
        0xD100A3FF,  # sub sp, sp, #0x28
        0xF9000BE0,  # str x0, [sp, #0x10]
        0x9100A3FF,  # add sp, sp, #0x28
        RET,
    ])

    # 7. System regs, svc, ctr, sp_align, x18 sites
    put(0x300, [
        0xAA0003F2,  # mov x18, x0
        0xD53BD040,  # mrs x0, tpidr_el0
        0xD51BD040,  # msr tpidr_el0, x0
        0xD53BD060,  # mrs x0, tpidrro_el0
        0xD53BE021,  # mrs x1, cntpct_el0
        0xD53BE042,  # mrs x2, cntvct_el0
        0xD53B0023,  # mrs x3, ctr_el0
        0xCB2563FF,  # sub sp, sp, x5
        0xD4000041,  # svc #2
        0xAA1203E0,  # mov x0, x18
        RET,
    ])

    # 8. Real spin wait loop (plain poll: ldr w8, [x0]; cbz w8, -4) + non-spin counted loop (add x8, x8, #1; cbnz x8, -4)
    put(0x380, [
        0xB9400008,  # ldr w8, [x0]
        0x34FFFFE8,  # cbz w8, 0x380
        RET,
    ])
    put(0x3C0, [
        0x91000508,  # add x8, x8, #1
        0xB5FFFFE8,  # cbnz x8, 0x3C0
        RET,
    ])
    # Spin wait with constant store (str wzr, [x1]; ldr w8, [x0]; cbnz w8, -8)
    put(0x400, [
        0xB900003F,  # str wzr, [x1]
        0xB9400008,  # ldr w8, [x0]
        0x35FFFFC8,  # cbnz w8, 0x400
        RET,
    ])
    # Spin wait with exclusive RMW + non-spin with store of changing value
    put(0x440, [
        0xB9400008,  # ldr w8, [x0]
        0x11000508,  # add w8, w8, #1
        0xB9000028,  # str w8, [x1]
        0x35FFFFA8,  # cbnz w8, 0x440
        RET,
    ])
    return bytes(raw)


_SUBINTERP_LZ4_CODE = '''
import os, sys
os.environ['DM_NXFASTPREP_LIB'] = lib_path
os.environ['DM_NXFASTPREP'] = '1'
if tools_dir not in sys.path:
    sys.path.insert(0, tools_dir)
import nxfastprep as fp
fast = fp.reload()
assert fast is not None, 'libnxfastprep failed to load in sub-interpreter'
assert fast.lz4_decompress(block_comp, len(payload)) == payload
assert fast.lz4_decompress_frame(frame_comp) == payload
'''


@unittest.skipUnless(build_lib(), 'no C compiler for libnxfastprep')
class NxFastPrep(unittest.TestCase):
    def setUp(self):
        self.lib = build_lib()
        self.addCleanup(nxfastprep.reload)

    def _fast(self):
        with patch.dict(os.environ, {'DM_NXFASTPREP': '1', 'DM_NXFASTPREP_LIB': self.lib}):
            f = nxfastprep.reload()
            self.assertIsNotNone(f)
            return f

    def test_arm64_x18_classifier_matches_capstone(self):
        fast = self._fast()
        md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
        r18 = re.compile(r'\b[xw]18\b')
        rng = random.Random(2026)
        for _ in range(100_000):
            w = rng.getrandbits(32)
            if rng.random() < 0.5:
                sh = rng.choice((0, 5, 10, 16))
                w = (w & ~(31 << sh)) | (18 << sh)
            cr = fast.lib.nx_arm64_x18_classify(w)
            if cr == 2:
                continue
            ins = list(md.disasm_lite(struct.pack('<I', w), 0x1000))
            has18 = 1 if (ins and r18.search(ins[0][3])) else 0
            self.assertEqual(cr, has18, f'mismatch on word {w:#010x}: c={cr}, cs={ins}')

    def test_end_to_end_patch_nso_byte_identical(self):
        nro = make_synthetic_nro()
        with tempfile.TemporaryDirectory(prefix='nxfp_e2e_') as tmp:
            src = Path(tmp) / 'mod.nro'
            src.write_bytes(nro)
            out_py = Path(tmp) / 'out_py'
            out_c = Path(tmp) / 'out_c'

            def run(out_dir, env_extra):
                env = dict(os.environ, DM_REWRITE_J='4', **env_extra)
                r = subprocess.run(
                    [sys.executable, str(TOOLS / 'patch_nso.py'), str(src), str(out_dir), 'mod', '--target', 'android'],
                    env=env, capture_output=True, text=True,
                )
                self.assertEqual(r.returncode, 0, f'patch_nso failed:\n{r.stdout}\n{r.stderr}')
                return r.stdout

            log_py = run(out_py, {'DM_NXFASTPREP': '0'})
            log_c = run(out_c, {'DM_NXFASTPREP': '1', 'DM_NXFASTPREP_LIB': self.lib})

            expected_files = sorted(p.name for p in out_py.iterdir())
            actual_files = sorted(p.name for p in out_c.iterdir())
            self.assertEqual(actual_files, expected_files)
            for name in expected_files:
                self.assertEqual(
                    (out_c / name).read_bytes(),
                    (out_py / name).read_bytes(),
                    f'{name} differed between Python and C\nPY:\n{log_py}\nC:\n{log_c}',
                )
            # Confirm real sites were actually discovered and patched
            sites = (out_c / 'mod.sites.tsv').read_text()
            self.assertIn('0x380\tS', sites)
            self.assertIn('0x400\tS', sites)
            self.assertNotIn('0x3c0\tS', sites)
            self.assertNotIn('0x440\tS', sites)
            self.assertIn('exclusive_ordered', log_c)
            self.assertIn('store_load_ordered', log_c)
            self.assertIn('flag_store_ordered', log_c)
            self.assertIn('ring_ordered', log_c)
            self.assertIn('nan_fill_skipped', log_c)
            self.assertIn('sp_frame', log_c)

    @unittest.skipUnless(importlib.util.find_spec('lz4'), 'needs lz4 package')
    def test_lz4_block_and_frame_match_reference(self):
        import lz4.block
        import lz4.frame
        fast = self._fast()
        rng = random.Random(7)
        # Various payloads: empty, literal-only, highly repetitive (RLE overlap), random + structured
        payloads = [
            b'',
            b'hello world!',
            b'A' * 50000,
            b'ABCD' * 12345,
            bytes(rng.getrandbits(8) for _ in range(4096)) + b'REPEAT_ME_' * 500 + bytes(rng.getrandbits(8) for _ in range(2048)),
        ]
        for data in payloads:
            comp = lz4.block.compress(data, store_size=False)
            self.assertEqual(fast.lz4_decompress(comp, len(data)), data)
            # With dictionary
            d = b'DICTIONARY_SEED_' * 100
            comp_d = lz4.block.compress(data, store_size=False, dict=d)
            self.assertEqual(fast.lz4_decompress(comp_d, len(data), dict=d), data)
            # LZ4 frames: linked & independent, with & without checksums
            for linked in (True, False):
                for bck in (False, True):
                    for cck in (False, True):
                        frame = lz4.frame.compress(
                            data, block_linked=linked, block_checksum=bck, content_checksum=cck,
                            block_size=lz4.frame.BLOCKSIZE_MAX64KB,
                        )
                        self.assertEqual(fast.lz4_decompress_frame(frame), data)
                        # Limit exact/larger -> (data, len(frame))
                        got, used = fast.lz4_decompress_frame(frame + b'TAIL', limit=len(data) + 10)
                        self.assertEqual(got, data)
                        self.assertEqual(used, len(frame))
                        if len(data) > 64:
                            got2, used2 = fast.lz4_decompress_frame(frame, limit=64)
                            self.assertEqual(got2, data[:64])
                            self.assertIsNone(used2)

        # Corrupt / truncated inputs must raise ValueError
        with self.assertRaises(ValueError):
            fast.lz4_decompress(b'\xf0\xff', 100)
        with self.assertRaises(ValueError):
            fast.lz4_decompress_frame(b'\x04\x22\x4d\x18\x60\x40\x00')  # missing end mark

    @unittest.skipUnless(
        importlib.util.find_spec('lz4') and hasattr(concurrent.futures, 'InterpreterPoolExecutor'),
        'needs lz4 and Python 3.14+ InterpreterPoolExecutor',
    )
    def test_lz4_runs_in_python314_subinterpreters(self):
        import lz4.block
        import lz4.frame
        payload = (b'SUBINTERP_LZ4_TEST_' * 4000) + bytes(range(256)) * 64
        block_comp = lz4.block.compress(payload, store_size=False)
        frame_comp = lz4.frame.compress(payload, block_linked=True, block_size=lz4.frame.BLOCKSIZE_MAX64KB)
        with concurrent.futures.InterpreterPoolExecutor(max_workers=4) as ex:
            ns = {'tools_dir': str(TOOLS), 'lib_path': str(self.lib), 'payload': payload,
                  'block_comp': block_comp, 'frame_comp': frame_comp}
            futs = [ex.submit(exec, _SUBINTERP_LZ4_CODE, ns) for _ in range(8)]
            for f in futs:
                f.result()

    def test_magic_scan_and_find_match_python(self):
        fast = self._fast()
        buf = bytearray(b'\x00' * (3 << 20))
        needle = b'BNSH\x00\x00\x00\x00'
        # Place matches including chunk boundaries (1 MiB, 2 MiB) and adjacent back-to-back matches
        positions = [0, 17, (1 << 20) - 3, (1 << 20) + 100, (2 << 20) - 4, (2 << 20) + 4, len(buf) - len(needle)]
        for p in positions:
            buf[p:p + len(needle)] = needle
        expected = [m.start() for m in re.finditer(re.escape(needle), buf)]
        self.assertEqual(fast.scan_magic(buf, needle, 0, len(buf), workers=4), expected)
        self.assertEqual(fast.scan_magic(buf, needle, 10, (2 << 20), workers=4), [p for p in expected if 10 <= p and p + len(needle) <= (2 << 20)])
        self.assertEqual(fast.find_magic(buf, needle, 5, len(buf), workers=4), 17)
        self.assertEqual(fast.find_magic(buf, b'NO_SUCH_MAGIC', 0, len(buf), workers=4), -1)

        # Also test via shader_split.finditer / find_magic / holds on mmap
        with tempfile.NamedTemporaryFile() as tf:
            tf.write(buf)
            tf.flush()
            with mmap.mmap(tf.fileno(), 0, access=mmap.ACCESS_READ) as mm:
                with patch.dict(os.environ, {'DM_NXFASTPREP': '1', 'DM_NXFASTPREP_LIB': self.lib}):
                    nxfastprep.reload()
                    got = [m.start() for m in split.finditer(re.escape(needle), mm)]
                    self.assertEqual(got, expected)
                    self.assertEqual(split.find_magic(mm, needle, 5, len(mm)), 17)
                    self.assertTrue(split.holds(mm, needle))
                    self.assertFalse(split.holds(mm, b'NOT_HERE'))


if __name__ == '__main__':
    unittest.main()
