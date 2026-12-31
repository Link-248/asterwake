"""One host library runs every game (platform/android/host): what build.gradle passes on of the profiles written by hand is what its reader takes."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

REPO = Path(__file__).resolve().parents[2]
GRADLE = REPO / 'app/build.gradle'

READ = r'''
#include "base/generic_profile.h"
#include <stdio.h>
int main(int argc, char **argv) {
    static char text[1 << 17]; text[fread(text, 1, sizeof text - 1, stdin)] = 0;
    const char *error = generic_profile_read(&dm_generic, text, argv[1], argv[2], argv[3]);
    if (error || !dm_generic.own) { fprintf(stderr, "%s\n", error ? error : "not read as a profile of its own"); return 1; }
    printf("%d %d %d\n", DM_GAME_FPS_TARGET, DM_GAME_FPS_LIMIT, DM_GAME_LOW_RAM_APP_POOL_MB);
    return 0;
}
'''


def rows(game):
    out = {}
    for line in (REPO / 'titles' / game / 'game.tsv').read_text(encoding='utf-8').splitlines():
        c = line.split('\t')
        if len(c) > 1 and not line.startswith('#'): out.setdefault(c[0], c[1].strip())
    return out


class SharedHost(unittest.TestCase):

    @unittest.skipUnless(shutil.which('cc'), 'no C compiler')
    def test_the_host_takes_every_profile_written_by_hand(self):
        gradle = GRADLE.read_text(encoding='utf-8')
        body = gradle[gradle.index('def hostOf ='):gradle.index('def nxProfiles =')]
        keys = re.findall(r"'([a-z0-9_]+)'", body[body.index('GradleException'):])
        games = re.search(r'^nxGames=(.*)$', (REPO / 'app/gradle.properties').read_text(encoding='utf-8'), re.M)[1].split(',')
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'read.c').write_text(READ)
            generic = REPO / 'runtime/base'
            subprocess.run(['cc', *INCLUDES, '-I', str(generic), '-o', f'{d}/read', f'{d}/read.c', str(REPO / 'runtime/base/generic_profile.c')], check=True)
            for game in games:
                own, ids = rows(game), 'main=' + '1' * 32 + '\tsdk=' + '2' * 32
                # as Profile.hostSettings writes it
                text = (f'own\t1\ngraphics\tnvn\ntitle_id\t{game}\nprogram_id\t{game}\nmodules\tmain sdk\nbuild\tv65536\t?\t{ids}\n'
                        + ''.join(f'{k}\t{own[k]}\n' for k in keys if k in own))
                r = subprocess.run([f'{d}/read', game, 'main sdk', f'v65536\t{ids}'], input=text, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, f'{game}: {r.stderr}')
                want = [int(own.get(k, '0'), 0) for k in ('fps_target', 'fps_limit', 'low_ram_app_pool_mb')]
                self.assertEqual(list(map(int, r.stdout.split())), want, game)


if __name__ == '__main__':
    unittest.main()
