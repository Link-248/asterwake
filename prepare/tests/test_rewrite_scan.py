"""Differential tests of the optional native filters using synthetic AArch64."""
import ctypes
from contextlib import ExitStack
import mmap
import multiprocessing
import os
from pathlib import Path
import random
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: E702 (its folders)
import capstone
import pack_android
import rewrite_scan
from test_nso_match import image, RET
from rewrite_spin import SpinSearch, find_spin_regions


@unittest.skipUnless(os.name == 'posix' and shutil.which('cc'), 'native tests need a POSIX C compiler')
class NativeScan(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.root = Path(cls.temp.name)
        mac = sys.platform == 'darwin'
        cls.lib = cls.root / ('librewrite_scan.dylib' if mac else 'librewrite_scan.so')
        source = (TOOLS / 'rewrite/rewrite_scan.c').read_bytes()
        def build(name, data, flags=()):
            path = cls.root / (name + '.c')
            path.write_bytes(data)
            lib = path.with_suffix(cls.lib.suffix)
            subprocess.run(['cc', '-O2', '-dynamiclib' if mac else '-shared', '-fPIC', '-pthread',
                            *flags, str(path), '-o', str(lib)], check=True)
            return lib
        build(cls.lib.stem, source)
        cls.no_export = build('no_export', source, ['-Drewrite_function=other_function'])
        cls.unresolved = build('unresolved', b'extern int missing_rewrite_symbol; int *p = &missing_rewrite_symbol;',
                               ['-undefined', 'dynamic_lookup'] if mac else [])

    def test_words_and_decode_failures(self):
        rng = random.Random(18)
        words = [rng.getrandbits(32) for _ in range(65539)]
        words[65534:] = [0xffffffff, 0xaa0003f2, 0xd53bd052, 0xd4000001, 0xffffffff]
        img = bytearray(struct.pack('<%dI' % len(words), *words))
        md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
        x18, invalid = set(), 0
        for a in range(0, len(img), 4):
            ins = next(md.disasm_lite(bytes(img[a:a+4]), a), None)
            if ins is None: invalid += 1
            elif re.search(r'\b[xw]18\b', ins[3]): x18.add(a)
        for workers in (1, 8):
            scan = rewrite_scan.Scan(ctypes.CDLL(str(self.lib)), img, workers)
            found, sites = scan.words([(0, len(img))], lambda *_: None)
            self.assertEqual(found, x18)
            self.assertEqual(scan.undecodable(0, len(img)), invalid)
            self.assertEqual(list(sites), sorted(set(sites)))
            self.assertTrue(found.issubset(sites))

    def run_embedded(self, workers):
        self.addCleanup(signal.signal, signal.SIGTERM, signal.getsignal(signal.SIGTERM))
        # x18 inside an exclusive window, a real poll, a counted loop, TLS and svc.
        funcs = {0x100: [0x085ffc32, 0x0802fc23, RET],
                 0x180: [0xb9400008, 0x34ffffe8, RET],
                 0x200: [0x91000508, 0xb5ffffe8, RET],
                 0x240: [0xffffffff, 0xaa0003f2, 0xd53bd040, 0xd4000001, RET]}
        raw = image(funcs)
        raw[0x3800:0x381c] = raw[0x20:0x3c]
        raw[0x10:0x14] = b'NRO0'
        struct.pack_into('<I', raw, 4, 0x3800)
        struct.pack_into('<ii', raw, 0x3810, 0x3000-0x3800, 0x300c+8*len(funcs)-0x3800)
        struct.pack_into('<I', raw, 0x18, len(raw))
        struct.pack_into('<7I', raw, 0x20, 0, 0x2000, 0x2000, 0x1000, 0x3000, 0x1000, 0)
        src = self.root/'input.nro'
        src.write_bytes(raw)
        out = Path(self.enterContext(tempfile.TemporaryDirectory()))
        with patch.dict(os.environ, DM_REWRITE_J=str(workers)), \
             patch.object(multiprocessing, 'get_context', side_effect=AssertionError('embedded fork')):
            rc = pack_android.rewrite_module_in_process(src, out, 'nro0', '', '1', None)
        return rc, (out/'rewrite_nro0.log').read_text(), pack_android.staging(out, 'nro0')

    def staged(self, library, workers, diagnostic=None):
        cdll = ctypes.CDLL
        with patch.object(ctypes, 'CDLL', side_effect=lambda _: cdll(str(library))) as probe:
            rc, log, stage = self.run_embedded(workers)
        self.assertEqual(rc, 0, log)
        self.assertEqual(probe.call_count, 1)
        if diagnostic:
            self.assertEqual(log.count('using Python scan:'), 1, log)
            self.assertIn(diagnostic, log)
        else:
            self.assertIn(f'native scan enabled ({workers} lanes)', log)
        files = {p.name: p.read_bytes() for p in stage.iterdir()}
        self.assertIn(b'0x100\tW', files['nro0.sites.tsv'])
        self.assertIn(b'0x180\tS', files['nro0.sites.tsv'])
        self.assertNotIn(b'0x200\tS', files['nro0.sites.tsv'])
        return files

    def test_whole_rewrite_with_and_without_library(self):
        expected = self.staged(self.root/'absent', 8, 'absent')
        for n in (1, 8):
            self.assertEqual(self.staged(self.lib, n), expected)
        for lib, cause in [(self.unresolved, 'missing_rewrite_symbol'), (self.no_export, 'rewrite_function')]:
            with self.subTest(library=lib.name):
                self.assertEqual(self.staged(lib, 8, cause), expected)

        cs = capstone._cs
        class MissingIterator:
            def __getattr__(self, name):
                if name == 'cs_disasm_iter': raise AttributeError(name)
                return getattr(cs, name)
        with patch.object(capstone, '_cs', MissingIterator()):
            self.assertEqual(self.staged(self.lib, 8, 'cs_disasm_iter'), expected)

    @unittest.skipUnless(sys.maxsize > 2**32, 'needs a 64-bit virtual address space')
    def test_large_nro_back_edges(self):
        with mmap.mmap(-1, 0x80001000) as img:
            native = rewrite_scan.Scan(ctypes.CDLL(str(self.lib)), img, 1)
            try:
                for head in (0x100, 0x7ffffffc, 0x80000000):
                    with self.subTest(head=hex(head)):
                        struct.pack_into('<II', img, head, 0xb8bfc008, 0x35ffffe8)  # ldapr w8,[x0]; cbnz w8,head
                        search = SpinSearch(img, [], set(), {head: [head+4]})
                        self.assertIsNone(search.spin_region(head, [head+4]))
                        self.assertEqual(find_spin_regions(search, native, 1, lambda *_: None), [])
            finally:
                del native  # release the buffer export before closing the mapping

    def test_interrupt_during_lane_creation(self):
        lib = ctypes.CDLL(str(self.lib))
        cs_open, cs_close = capstone._cs.cs_open, capstone._cs.cs_close
        for sig in (True, False):
            earlier, opened, closed = [], [], []
            def early_open(arch, mode, ptr):
                err = cs_open(arch, mode, ptr); earlier.append(ptr._obj.value)   # noqa: B023  # called within this iteration
                return err
            def interrupt_open(arch, mode, ptr):
                err = cs_open(arch, mode, ptr)
                opened.append(ptr._obj.value)   # noqa: B023  # called within this iteration
                if len(opened) == 2:   # noqa: B023  # called within this iteration
                    if sig: os.kill(os.getpid(), signal.SIGTERM)   # noqa: B023  # called within this iteration
                    else: ctypes.pythonapi.PyThreadState_SetAsyncExc(ctypes.c_ulong(threading.get_ident()), ctypes.py_object(KeyboardInterrupt))
                return err
            def close(ptr):
                closed.append(ptr._obj.value)   # noqa: B023  # called within this iteration
                return cs_close(ptr)
            with ExitStack() as stack:
                def load_scanner(_):
                    # The reference has already opened its own Capstone handles.
                    stack.enter_context(patch.object(capstone._cs, 'cs_open', interrupt_open))
                    stack.enter_context(patch.object(capstone._cs, 'cs_close', close))
                    return lib
                stack.enter_context(patch.object(capstone._cs, 'cs_open', early_open))
                stack.enter_context(patch.object(ctypes, 'CDLL', load_scanner))
                rc, log, stage = self.run_embedded(4)
            self.assertEqual(rc, 143 if sig else 1, log)
            if not sig: self.assertIn('KeyboardInterrupt', log)
            self.assertNotIn('using Python scan:', log)
            self.assertFalse((stage/'nro0.patched.bin').exists())
            self.assertEqual(len(opened), 2)
            self.assertEqual(len(closed), len(set(closed)))   # none closed twice
            self.assertLessEqual(set(opened), set(closed)); self.assertLessEqual(set(closed), set(earlier + opened))

    def test_interrupt_during_native_scan(self):
        # Both delivery paths: SIGTERM on the main thread and the packer's
        # PyThreadState_SetAsyncExc. The Python sender runs while CDLL releases the GIL.
        buf = bytearray(struct.pack('<I', 0xaa0003f2) * (1 << 20))
        ident = threading.get_ident()
        previous = signal.getsignal(signal.SIGTERM)
        self.addCleanup(signal.signal, signal.SIGTERM, previous)
        def terminate(*_): raise SystemExit(143)
        signal.signal(signal.SIGTERM, terminate)
        for sig in (True, False):
            scan = rewrite_scan.Scan(ctypes.CDLL(str(self.lib)), buf, 8)
            sent = []
            def interrupt():
                deadline = time.monotonic() + 3
                while time.monotonic() < deadline:
                    frame = sys._current_frames()[ident]
                    if frame.f_code is scan.batch.__code__ and 'flags' in frame.f_locals:   # noqa: B023  # called within this iteration
                        sent.append(time.monotonic())   # noqa: B023  # called within this iteration
                        if sig: os.kill(os.getpid(), signal.SIGTERM)   # noqa: B023  # called within this iteration
                        else: ctypes.pythonapi.PyThreadState_SetAsyncExc(ctypes.c_ulong(ident), ctypes.py_object(KeyboardInterrupt))
                        return
                    time.sleep(.0001)
            sender = threading.Thread(target=interrupt)
            with self.assertRaises(SystemExit if sig else KeyboardInterrupt):
                sender.start()
                scan.words([(0, len(buf))], lambda *_: None)
            sender.join(4)
            self.assertTrue(sent)
            self.assertLess(time.monotonic()-sent[0], 2)
            self.assertEqual(scan.batch(0, 1), bytearray([1]))
