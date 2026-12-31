"""docs/env_switches.tsv lists every DM_* switch the code reads, each with a class and a meaning (tools/env_switches.py writes it; class and meaning are kept by hand).
A switch the code reads that the table does not list, a row for a switch nothing reads any more, or a row without a meaning fails here."""
from pathlib import Path
import re
import subprocess
import sys
import unittest

REPO = Path(__file__).resolve().parents[2]


class EnvSwitches(unittest.TestCase):
    def test_strong_defaults(self):
        table = (REPO / 'runtime/vulkan/vka_switches.h').read_text()
        live = dict(re.findall(r'X\((DM_VK_\w+),\s*(-?\d+), live,', table))
        env = (REPO / 'docs/env_switches.tsv').read_text().splitlines()
        settings = (REPO / 'docs/advanced_settings.tsv').read_text().splitlines()
        meanings = {row.split('\t')[0]: row for row in env if row.startswith('DM_VK_')}
        defaults = {row.split('\t')[0]: row.split('\t')[7] for row in settings if row.startswith('DM_VK_')}
        for key, value in [('DM_VK_IMG_LOAD_PACK', '1'), ('DM_VK_SCRATCH_QUIET_MB', '8'),
                           ('DM_VK_MALLOC_PURGE_MB', '64'), ('DM_VK_PSO_OPT_MEM_MB', '2048'),
                           ('DM_VK_RAM_SAVER_ROOM_KEEP', '1'), ('DM_VK_RAM_SAVER_DIAG', '0')]:
            with self.subTest(key=key):
                self.assertEqual(live[key], value)
                self.assertEqual(defaults[key], value)
                self.assertRegex(meanings[key], rf'\bdefault {value}\b')

    def test_android_replay_switches(self):
        vk = REPO / 'runtime/vulkan'
        names = re.findall(r'^\s*X\((DM_VK_\w+),', (vk / 'vka_switches.h').read_text(), re.M)
        self.assertEqual(len(names), len(set(names)), 'duplicate Vulkan diagnostic switch')
        read = re.compile(r'\b(?:VKA_ENVF?|vka_env_str|getenv)\s*\(\s*"(DM_VK_\w+)"')
        used = {name for f in vk.iterdir() if f.suffix in ('.c', '.h', '.inc')
                for name in read.findall(f.read_text())}
        self.assertEqual(sorted(used - set(names)), [])

    def test_table_is_current_and_complete(self):
        r = subprocess.run([sys.executable, str(REPO / 'tools/env_switches.py'), '--check'], cwd=REPO, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
