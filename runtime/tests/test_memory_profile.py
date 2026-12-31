"""The NSP heap probe must still understand real dispatcher diagnostics."""
import os
import subprocess
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
from profile_guess import heap_signals


class MemoryProfileTests(unittest.TestCase):
    def test_null_fault_distinguishes_address_space_and_backing(self):
        result = subprocess.run([str(HERE / os.environ.get('DM_TEST_BUILD', 'build') / 't_svc_memory'), '--pool-switches'],
                                capture_output=True, text=True, check=True)
        rows = [s for s in result.stderr.splitlines() if 'fault memory:' in s]
        self.assertEqual(len(rows), 1)
        self.assertIn('heap 0/0x1000000, alias mapped 0xcff000/0x2000000, highest end +0xd00000', rows[0])
        self.assertIn('pool 0x1000000, last refusal 0x1000', rows[0])

    def test_dispatcher_logs(self):
        result = subprocess.run([str(HERE / os.environ.get('DM_TEST_BUILD', 'build') / 't_svc_memory'), '--heap-probe'],
                                capture_output=True, text=True, check=True)
        signals = heap_signals(result.stderr, {
            'mem_reserve': '0x140000000', 'mem_stack': '0x10000000',
            'mem_alias': '0xb8000000', 'mem_used': '0x200000',
            'app_pool': '0x1000000', 'sys_resource': '0x2000000',
        })
        self.assertEqual(signals['mem_alias'][0], '0x118000000')
        self.assertIn('[mem] SetHeapSize 0x1000000 > app pool 0x1000000 less used memory 0x200000', result.stderr)
        self.assertNotIn('mem_used', signals)   # the host charges the used memory it reports: no module size to make up for


if __name__ == '__main__':
    unittest.main()
