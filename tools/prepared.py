#!/usr/bin/env python3
"""Prepare one of your games with this source tree and with an earlier commit, and compare what comes out: says which number of versions.h a change has to raise.
  tools/prepared.py GAME [--against COMMIT] [--shaders N]
GAME is a dump folder or .nup, COMMIT defaults to origin/main. The code of every module is compared, the list of shaders found, and N of them translated, spread over the game (default 200, 0 = none).
Needs what a pack on a PC needs (docs/guides/pc-mac-packing.md). Run it with the Python that makes packs."""
import argparse, hashlib, os, shutil, subprocess, sys, tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1])); import prepare  # noqa: F401 (its folders)

ROOT = Path(__file__).resolve().parents[1]
NOT_COMPARED = ('.log', '.key', 'pack.tsv')   # times, paths, and the keys that hold the version number itself


def files(folder):
    return {str(p.relative_to(folder)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in sorted(folder.rglob('*')) if p.is_file() and not p.name.endswith(NOT_COMPARED) and not p.name.startswith('._')}


def run(tree, script, *args, **env):
    base = {k: v for k, v in os.environ.items() if not k.startswith(('DM_', 'DMSH_', 'NX_'))}
    r = subprocess.run([sys.executable, '-B', str(tree / script), *map(str, args)], env=base | env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode: sys.exit(f'{tree}: {script} failed\n{r.stdout[-3000:]}')


def prepare_game(tree, game, work):
    """The survey and the rewritten code, as the launcher makes them for a game it has no profile for."""
    run(tree, 'prepare/pack/pack_android.py', game, '--out', work / 'pack', '--code-only', DM_GAMES_DIR=str(work / 'survey'), DM_GAMES_FIRST='1')
    return files(work / 'survey'), files(work / 'pack')


def differs(what, number, old, new):
    changed = sorted(k for k in old.keys() | new.keys() if old.get(k) != new.get(k))
    print(f'{what}: {len(new)} files, ' + (f'{len(changed)} differ: raise {number}. {", ".join(changed[:8])}' if changed else 'the same'), flush=True)
    return bool(changed)


def translate(tree, title, package, survey, keys, work):
    shutil.copytree(survey, work / 'survey')
    run(tree, 'prepare/shaders/vk_android_build.py', '--target', 'vulkan', package, work / 'lib', *keys,
        DM_GAME=title, DM_GAMES_DIR=str(work / 'survey'), DM_GAMES_FIRST='1', DMSH_VK_LOOSE='1', DMSH_VK_REQUIRE_ALL='0')
    return {k: v for k, v in files(next((work / 'lib').glob('v-*'))).items() if k.endswith('.spv')}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game', type=Path); ap.add_argument('--against', default='origin/main'); ap.add_argument('--shaders', type=int, default=200)
    a = ap.parse_args(); game = a.game.resolve()
    with tempfile.TemporaryDirectory(prefix='prepared-', dir=game.parent) as t:
        work = Path(t); before = work / 'before'
        subprocess.run(['git', '-C', ROOT, 'worktree', 'add', '--detach', '--quiet', before, a.against], check=True)
        try:
            survey, code = zip(*(prepare_game(tree, game, work / name) for name, tree in (('old', before), ('new', ROOT))))
            bad = differs('survey', 'DM_SURVEY_VERSION', *survey) | differs('code', 'DM_CODE_VERSION', *code)
            title = next((work / 'new/survey').iterdir()).name
            if a.shaders:
                import gamedump
                _, versions, _ = gamedump.scan(game); newest = max(versions, default=0)
                source, main_file = gamedump.version_part(game, versions, newest, 'romfs'), gamedump.version_part(game, versions, newest, 'exefs') / 'main'
                found = {}
                for name, tree in (('old', before), ('new', ROOT)):
                    out = work / f'split-{name}'; out.mkdir(); package, tables = out / 'pkg', [out / f'{t}.tsv' for t in ('shader_map', 'shader_facts', 'shader_pairs', 'pso_pairs')]
                    run(tree, 'prepare/pack/split_android.py', source, main_file, package, *tables, DM_GAME=title, DM_GAMES_DIR=str(work / 'new/survey'), DM_GAMES_FIRST='1',
                        DM_SPLIT_TARGETED='0', DM_SPLIT_SELECTED='0', DM_SPLIT_DUMP=str(game), NX_PACK_WORK=str(work / name), NX_PACK_VERSION=str(newest))
                    found[name] = files(out)
                bad |= differs('shaders found', 'DM_SHADERS_VERSION', found['old'], found['new'])
                keys = [r[3] for r in (l.split('\t') for l in tables[0].read_text().splitlines()) if len(r) == 5 and len(r[3]) == 16]
                print(f'{len(keys)} shaders found', flush=True)
                keys = [keys[i * len(keys) // a.shaders] for i in range(min(a.shaders, len(keys)))]
                old, new = (translate(tree, title, package, work / 'new/survey', keys, work / f'spv-{name}') for name, tree in (('old', before), ('new', ROOT)))
                bad |= differs('shaders', 'DM_SHADERS_VERSION', old, new)
        finally:
            subprocess.run(['git', '-C', ROOT, 'worktree', 'remove', '--force', before], check=False)
    sys.exit(bad)


if __name__ == '__main__': main()
