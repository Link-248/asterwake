"""The games an APK carries by default: app/gradle.properties' nxGames is every game supported on Android, the profiles whose readiness.tsv has a status row
(titles/README.md "Readiness rows"), so a build made without -PnxGames never lacks one (a player's card once said "Could not prepare" for a game the APK did not have).
Each listed game has what build.gradle reads of it: game.tsv with build rows, and shader_map.tsv for Prepare's shaders."""
import sys, unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
PROPS = REPO / 'app/gradle.properties'
sys.path.insert(0, str(REPO)); import prepare  # noqa: E402, F401 (its folders)
import dmsh_chain, game  # noqa: E402

# The shader inputs of each listed game as players have them (dmsh_chain.py --inputs, since 2.0.5). Every byte of the shader tables counts, comments too. With another value the game can't be
# started after the update until all its shaders are made again, so change one only together with shaders that really differ.
SHADER_INPUTS = {
    '040074A01BF12000': '5dd843bed8d1',
    '040041E0212AE000': '48fb7f0c192e',
    '0400C3F00006E000': 'a2e9850bf2ce',
    '0400486024DEC000': '0a7aeafde2d0',
    '0400A3A01EE4C000': 'c456869c588b',
    '0400380020056000': '061982ba7482',
    '04007EF01F8AE000': '58328bffa1aa',
    '0400E88025B1A000': '5966a1156394',
    '0400D4201C6EA000': '310115c27dba',
    '040015100B514001': 'b9de3d3cc932',
    '04004D300C5AE001': '64c67918cb2f',
    '04003F40232DE000': '51f06fe9ce88',
    '040077201BE50000': 'efd7b435059f',
}


def default_games():
    for line in PROPS.read_text(encoding='utf-8').splitlines():
        if line.startswith('nxGames='): return [g.strip() for g in line[len('nxGames='):].split(',') if g.strip()]
    return []


def android_profiles():
    out = set()
    for t in (REPO / 'titles').glob('*/readiness.tsv'):
        for line in t.read_text(encoding='utf-8').splitlines():
            c = line.split('\t')
            if len(c) >= 2 and c[0] == 'status' and c[1].strip() in ('playable', 'bring-up'): out.add(t.parent.name)
    return out


class Games(unittest.TestCase):
    def test_every_supported_game_by_default(self):
        games = default_games()
        self.assertTrue(games, 'gradle.properties has no nxGames row')
        self.assertEqual(len(games), len(set(games)), 'a game twice in nxGames')
        self.assertEqual(set(games), android_profiles(), 'nxGames must be the profiles with a readiness.tsv status row')
        self.assertEqual(games[0], '040074A01BF12000', 'the first (the default game, the self-test\'s host) stays Donkey Kong Bananza')

    def test_listed_games_have_what_the_build_reads(self):
        for g in default_games():
            d = REPO / 'titles' / g
            self.assertTrue((d / 'game.tsv').is_file(), f'{g}: no game.tsv')
            self.assertTrue(any(l.startswith('build\t') for l in (d / 'game.tsv').read_text(encoding='utf-8').splitlines()), f'{g}: no build row (Prepare checks dumps against them)')
            self.assertTrue((d / 'shader_map.tsv').is_file(), f'{g}: no shader_map.tsv (Prepare builds its shaders from it)')

    def test_prepared_shaders_stay_valid(self):
        self.assertEqual({g: dmsh_chain.inputs(game.load(g)) for g in default_games()}, SHADER_INPUTS)

    def test_no_single_game_default(self):   # the old one-game default (nxGame) is gone: build.gradle reads nxGames
        self.assertNotIn('\nnxGame=', '\n' + PROPS.read_text(encoding='utf-8'))


if __name__ == '__main__':
    unittest.main()
