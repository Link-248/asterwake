"""SPIR-V accelerator parity. The optional tests use a locally built _dmsh_spv."""
import hashlib
from pathlib import Path
import struct
import sys
import types
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT)); import prepare  # noqa: F401 (its folders)
SOURCE = ROOT / 'platform/android/ondevice/spv_words.c'


def load():
    # Give each implementation its own imports, including the accelerator bound by the passes.
    with patch.dict(sys.modules):
        for name in ('spv_module', 'spv_locals', 'spv_reduce'):
            sys.modules.pop(name, None)
        from spv_module import Module, _words, _WORDS_SOURCE
        from spv_locals import _promote_function, _RANGES, _crossing_loads
        from spv_reduce import _drop_unread
        return types.SimpleNamespace(Module=Module, _words=_words, _WORDS_SOURCE=_WORDS_SOURCE, _promote_function=_promote_function,
                                     _RANGES=_RANGES, _crossing_loads=_crossing_loads, _drop_unread=_drop_unread)


def op(code, *args):
    return [(1 + len(args)) << 16 | code, *args]


def binary(ins, bound=256):
    words = [0x07230203, 0x10400, 0, bound, 0]
    for x in ins: words += x
    return struct.pack('<%dI' % len(words), *words)


def branch_before_entry():
    return [op(54, 1, 8, 0, 9), op(249, 11), op(248, 10), op(59, 2, 20, 7)] + [op(0)] * 80 + [
        op(61, 1, 60, 20), op(62, 20, 40), op(249, 11), op(248, 11), op(61, 1, 41, 20), op(253), op(56)]


class WordHelpers(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.spv = load()
        with patch.dict(sys.modules, {'_dmsh_spv': None}):
            cls.python = load()

    def test_stage(self):
        self.assertEqual(self.spv._WORDS_SOURCE, hashlib.sha256(SOURCE.read_bytes()).hexdigest())
        self.assertIsNone(self.python._words)
        stale = types.SimpleNamespace(source='old')
        with patch.dict(sys.modules, {'_dmsh_spv': stale}):
            self.assertIsNone(load()._words)
        # The compiled path is optional. Importing a broken build must not
        # quietly disable the extension's diagnostics.
        original = __import__
        def broken(name, *args, **kwargs):
            if name == '_dmsh_spv': raise ModuleNotFoundError('dependency', name='dependency')
            return original(name, *args, **kwargs)
        with patch('builtins.__import__', broken), self.assertRaisesRegex(ModuleNotFoundError, 'dependency'):
            load()

    def test_decode(self):
        data = binary([op(0)] * 1100 + [op(43, 1, 41, 0xffffffff)])
        for m in self.python, self.spv:
            self.assertEqual(m.Module(data).data(), data)
            for bad in data[:-1], data[:-4], b'\0' * 4 + data[4:], data + b'\0' * 4:
                with self.assertRaises(ValueError) as ref: self.python.Module(bad)
                with self.assertRaises(ValueError) as got: m.Module(bad)
                self.assertEqual(str(got.exception), str(ref.exception))

    def test_rewrites(self):
        def run(m, bound, body):
            header = [op(5, 20, 0), op(5, 62, 0), op(71, 62, 0)]
            intro = [op(54, 1, 8, 0, 9), op(248, 10), op(59, 2, 20, 7)]
            tail = [op(81, 1, 62, 60, 60), op(12, 1, 63, 4, 60, 60), op(253), op(56)]
            obj = m.Module(binary(header + intro + [op(0)] * 80 + body + tail, bound))
            first, removed = obj.first_function(), set()
            obj.ins[first:] = m._promote_function(obj, obj.ins[first:], removed)
            promoted = obj.data()
            m._drop_unread(obj, {81, 12})
            return removed, promoted, obj.data()
        store, read = op(62, 20, 40), op(61, 1, 60, 20)
        for body in ([store, read], [read, store], [store, read, store], [store, read, op(65, 1, 61, 20, 40)],
                     [store, op(249, 11), op(248, 11), read],
                     [op(250, 7, 11, 12), op(248, 11), store, op(249, 12), op(248, 12), read]):
            for bound in (256, 1 << 22):
                self.assertEqual(run(self.python, bound, body), run(self.spv, bound, body))

    def test_branch_before_entry(self):
        # Invalid input. The earlier same-block load stops Python before
        # dominance, even though the later cross-block load has a smaller id.
        body = branch_before_entry()
        for m in self.python, self.spv:
            obj, gone = m.Module(binary(body)), set()
            self.assertEqual(m._promote_function(obj, obj.ins, gone), body)
            self.assertFalse(gone)
        m = self.spv
        if m._words is not None:
            self.assertIsNone(m._words.promote(body, {20}, set(), 256, m._RANGES, m._crossing_loads))

    def test_native_rejects_before_edit(self):
        words = self.spv._words
        if words is None: self.skipTest('no matching _dmsh_spv installed')
        original = [op(248, 10), op(59, 2, 20, 7)] + [op(0)] * 80 + [
            op(62, 20, 40), op(249, 11), op(248, 11), op(61, 1, 60, 20), op(81, 1, 61, 60, 60)]
        def test(check, bound=256):
            data, gone = [x.copy() for x in original], set()
            try: return words.promote(data, {20}, gone, bound, self.spv._RANGES, check)
            finally:
                self.assertEqual(data, original)
                self.assertFalse(gone)
        self.assertIsNone(test(self.spv._crossing_loads, 1 << 22))
        self.assertIsNone(test(lambda cfg, pending: [1 << 32]))
        def fail(cfg, pending): raise ValueError('bad graph')
        with self.assertRaisesRegex(ValueError, 'bad graph'): test(fail)
        self.assertIsNone(words.pack([], [[1 << 32]]))
        self.assertIsNone(words.drop([[0]], 0, 8, b''))
        self.assertIsNone(words.function_end(original, 0))
        self.assertEqual(words.function_end(original + [op(56)], 0), len(original))
        out = words.promote(original, {20}, set(), 256, self.spv._RANGES, self.spv._crossing_loads)
        self.assertEqual(out[-1], op(81, 1, 61, 40, 60))
