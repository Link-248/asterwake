"""Both launch paths set the real options but leave private values out of a shared log."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which('cc'), 'no C compiler')
class LaunchLog(unittest.TestCase):
    def test_room_address_and_players_stay_private(self):
        one, two = '01' * 16, '02' * 16
        address, room = '192.0.2.7', 'TEST2345ABCD6789'
        values = [f'DM_COOP=join:{address}:47600', 'DM_COOP_INTERNET=1', 'DM_COOP_ROOM=' + room,
                  f'DM_USERS={one}:PlayerOne,{two}:PlayerTwo', 'DM_USER=' + two]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp, 'log')
            subprocess.run(['cc', '-Wall', '-Werror', '-Wno-unused-function', '-pthread', '-D__ANDROID__',
                            '-I', ROOT / 'app/tests/host', '-I', ROOT / 'runtime', '-I', ROOT / 'app/src/main/cpp',
                            ROOT / 'app/tests/launch_log.c', '-o', exe], check=True)
            self.maxDiff = None
            for log in ('0', '1'):
                for group in ('launch', 'all'):
                    with self.subTest(log=log, group=group):
                        r = subprocess.run([exe, log, 'DM_LOG=' + group, *values], check=True, capture_output=True, text=True)
                        env = [line for line in r.stderr.splitlines() if line.startswith('[nxlaunch] env ')]
                        self.assertEqual(env, [] if log == '0' else ['[nxlaunch] env DM_LOG=' + group] +
                                         ['[nxlaunch] env ' + v.split('=')[0] + '=(not logged)' for v in values])
                        for private in (address, room, 'PlayerOne', 'PlayerTwo', one, two):
                            self.assertNotIn(private, r.stderr)


if __name__ == '__main__':
    unittest.main()
