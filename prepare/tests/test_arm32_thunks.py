"""The host must take over all methods of the service objects it constructs."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
import prepare  # noqa: F401 (its folders)
import arm32_thunks


class ServiceCalls(unittest.TestCase):
    def test_request_methods_and_nested_service_macros(self):
        entries, unknown, stale = arm32_thunks.collect()
        self.assertEqual((unknown, stale), ([], []))
        for name, signature in (
            ('_ZN2nn4nifm7Request6SubmitEv', 'v_P'),
            ('_ZN2nn4nifm7Request14GetSystemEventEv', 'P_P'),
            ('_ZN2nn4nifm7Request9GetResultEv', 'i_P'),
            ('_ZN2nn2ec11AsyncResult8GetEventEv', 'P_'),
            ('_ZN2nn2ec9AsyncData4WaitEv', 'l_'),
            ('nnsslConnectionRead', 'i_'),
        ):
            with self.subTest(name=name):
                self.assertEqual(entries.get(name), (name, signature, 1))
