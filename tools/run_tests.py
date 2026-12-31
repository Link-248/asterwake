#!/usr/bin/env python3
"""Runs the Python tests as ./check and GitHub do: every file in a process of its own, several at once, with its folder and the repository on the path.
  python3 tools/run_tests.py [-j N] [--logs FOLDER] [NAME ...]     NAME: a file, or a part of file names (nup: every test with nup in its name); without one, all
One line for each file, the whole output of those that fail. Exit 1 when one failed."""
import argparse, concurrent.futures, os, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FOLDERS = ('prepare/tests', 'app/tests', 'runtime/tests', 'tools')
TRANSLATOR = ROOT / 'prepare/shaders/dmsh_xlate_bin/dmsh_xlate'
BUILT = (('prepare/rewrite', f'libnxarm32.{"dylib" if sys.platform == "darwin" else "so"}'), ('runtime/tests', 'build/t_svc_memory'))   # programs that tests of several files start

def chosen(names):
    files = [f for folder in FOLDERS for f in sorted((ROOT / folder).glob('test_*.py'))]
    return [f for f in files if not names or any(Path(n).resolve() == f or '/' not in n and n in f.stem for n in names)]

def translator():
    """The shader translator for the tests that start it, or nothing where .NET 10 is missing: then they are skipped."""
    try: started = subprocess.run([TRANSLATOR], capture_output=True, text=True, stdin=subprocess.DEVNULL)
    except OSError as error: print(f'shader translator tests skipped: {error}'); return {}
    if 'install or update .NET' in started.stderr: print('shader translator tests skipped: no .NET 10 (DOTNET_ROOT)'); return {}
    return {'DMSH_TEST_XLATE': str(TRANSLATOR)}

def run(file, env):
    path = os.pathsep.join([str(file.parent), str(ROOT), *filter(None, [env.get('PYTHONPATH')])])
    done = subprocess.run([sys.executable, '-m', 'unittest', '-v', file.stem], cwd=file.parent, env={**env, 'PYTHONPATH': path}, text=True, errors='replace',
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return file, done.returncode, done.stdout

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('names', nargs='*'); ap.add_argument('-j', type=int, default=4); ap.add_argument('--logs', type=Path)
    args = ap.parse_args(); files = chosen(args.names)
    if not files: sys.exit(f'no test file for {" ".join(args.names)}')
    env = {'DM_GAME': '010015100B514000', 'PYTHONDONTWRITEBYTECODE': '1', **translator(), **os.environ}
    for folder, target in BUILT: subprocess.run(['make', '-s', '-C', str(ROOT / folder), target], check=True)
    if args.logs: args.logs.mkdir(parents=True, exist_ok=True)
    failed = []
    with concurrent.futures.ThreadPoolExecutor(args.j) as pool:
        for done in concurrent.futures.as_completed([pool.submit(run, f, env) for f in files]):
            file, code, out = done.result(); name = file.relative_to(ROOT).as_posix()
            if args.logs: (args.logs / (file.stem + '.log')).write_text(out)
            if code: failed.append(name)
            print(f'FAILED {name}\n{out}' if code else f'ok {name}: {out.rstrip().rsplit(chr(10), 1)[-1]}', flush=True)
    print(f'{len(files)} test files, {len(failed)} failed: {" ".join(sorted(failed))}' if failed else f'{len(files)} test files, none failed')
    sys.exit(bool(failed))

if __name__ == '__main__': main()
