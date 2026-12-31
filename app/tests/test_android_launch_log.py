"""Both launch paths set the real options but leave private values out of a shared log."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import launcher_src

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(shutil.which('cc'), 'no C compiler')
class LaunchLog(unittest.TestCase):
    def test_room_address_and_players_stay_private(self):
        src = (launcher_src.APP / 'main/cpp/nxlaunch.c').read_text()
        helpers = src[src.index('static const char *env_shown('):src.index("// ---- The run's exit record")]
        writes = [line for line in src.splitlines() if 'fprintf(stderr, "[nxlaunch] env ' in line]
        self.assertEqual(len(writes), 2)
        # The game writes to the same log as the launcher. The Debug logs setting enables every group.
        dm = (ROOT / 'runtime/base/dm.h').read_text()
        log = dm[dm.index('#define LOG(fmt,'):dm.index('#include "plat.h"')]
        account = (ROOT / 'runtime/services/hle_account.c').read_text()
        users = account[account.index('typedef struct { uint64_t v[2]; } Uid;'):account.index('static int user_index(')]
        users += account[account.index('__attribute__((weak)) int front_user_select('):account.index('// The users the game has open')]
        one, two = '01' * 16, '02' * 16
        address, room = '192.0.2.7', 'TEST2345ABCD6789'
        values = [f'DM_COOP=join:{address}:47600', 'DM_COOP_INTERNET=1', 'DM_COOP_ROOM=' + room,
                  f'DM_USERS={one}:PlayerOne,{two}:PlayerTwo', 'DM_USER=' + two]
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp, 'log.c')
            c.write_text('''#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <pthread.h>
#define __ANDROID__ 1
typedef int Result;
#define RES_OK 0
#define HLE_FORCE(symbol, why, type, name, ...) type name(__VA_ARGS__)
#define DM_APPLET(name) ((void)0)
''' + helpers + log + users + '''
int main(int argc, char **argv) {
    int log = atoi(argv[1]) != 2;
    for (int i = 2; i < argc; i++) {
        char *kv = argv[i], *eq = strchr(kv, '=');
        if (atoi(argv[1]) == 0) {
''' + writes[0] + '''
        } else {
''' + writes[1] + '''
        }
        if (!getenv(kv) || strcmp(getenv(kv), eq + 1)) return 1;
    }
    h_acc_Init();
    if (g_nusers != 2 || strcmp(g_users[g_def].name, "PlayerTwo")) return 1;
    // The game already has the default player. Select the only other one.
    Uid excluded[9] = {g_users[g_def].uid}, picked;
    ((uint8_t *)excluded)[0x80] = 1;
    return h_acc_ShowSel(&picked, excluded) != RES_OK || !uid_eq(&picked, &g_users[0].uid);
}
''')
            exe = Path(tmp, 'log')
            subprocess.run(['cc', '-Wall', '-Werror', '-Wno-unused-function', '-pthread', c, '-o', exe], check=True)
            self.maxDiff = None
            for path in ('0', '1', '2'):
                for group in ('launch', 'all'):
                    with self.subTest(path=path, group=group):
                        r = subprocess.run([exe, path, 'DM_LOG=' + group, *values], check=True, capture_output=True, text=True)
                        env = [line for line in r.stderr.splitlines() if line.startswith('[nxlaunch] env ')]
                        self.assertEqual(env, [] if path == '2' else ['[nxlaunch] env DM_LOG=' + group] +
                                         ['[nxlaunch] env ' + v.split('=')[0] + '=(not logged)' for v in values])
                        for private in (address, room, 'PlayerOne', 'PlayerTwo', one, two):
                            self.assertNotIn(private, r.stderr)


if __name__ == '__main__':
    unittest.main()
