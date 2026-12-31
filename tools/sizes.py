#!/usr/bin/env python3
"""Checks that files and functions stay small enough to read: a file 800 lines, a function 60.
Older ones that are larger stand in large.txt with their size, and that size may only go down (ratchet.py).
  sizes.py                compare the code with large.txt: more is an error, and so is less, until --update has written it
  sizes.py --update       write the smaller sizes, take out what is small now; refuses anything larger or new
  sizes.py --raise WHY    also write what is larger or new, with WHY behind it. For the rare growth that is worth it, or a large function that moved
  sizes.py --against REV  also compare large.txt with the one at REV: what is larger or new there needs a new reason"""
import argparse, ast, re, subprocess, sys
from pathlib import Path
import ratchet

ROOT = Path(__file__).resolve().parents[1]
LARGE = ROOT / 'tools/large.txt'
FILE, FUNCTION = 800, 60
CODE = re.compile(r'(app|platform|prepare|runtime|tools)/.*\.(c|h|inc|cpp|py|java)$')
NOT_OURS = re.compile(   # tests, and code that comes from other projects (their notices say which)
    r'/tests/|/test_|/androidTest/|/jvmtest/|/lsfg/|/fsr4npu/')
NUMBERS = re.compile(r'(?m)^\s*(\{?\s*0x|\d+[,;])')   # a compiled shader or a table
HEAD = re.compile(r'(\w+)\s*\([^;{}]*\)[^;{}()=]*\{[^{}]*$')


def functions(path, text):
    """(name, lines) of each function"""
    if path.endswith('.py'):
        return [(n.name, n.end_lineno - n.lineno + 1) for n in ast.walk(ast.parse(text)) if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef))]
    lines = text.split('\n'); indent = '    ' if path.endswith('.java') else ''; found = []; start = None
    for i, line in enumerate(lines):
        if line.startswith(indent) and line[len(indent):len(indent) + 1].isalpha() and '(' in line: start = i
        elif line.rstrip() == indent + '}' and start is not None:
            name = HEAD.search(' '.join(l.split('//')[0] for l in lines[start:start + 6]).split('{')[0] + '{')
            if name: found.append((name[1], i - start + 1))
            start = None
    return found


def counted(root):
    """(path, text) of every file the limits are for. The live map asks here too, for a tree without Git"""
    files = subprocess.check_output(['git', 'ls-files', '-co', '--exclude-standard'], cwd=root, text=True).splitlines() if (root / '.git').exists() else [p.relative_to(root).as_posix() for p in root.rglob('*')]
    for f in files:
        if not CODE.match(f) or NOT_OURS.search(f) or not (root / f).is_file(): continue
        text = (root / f).read_text(errors='replace')
        if len(NUMBERS.findall(text)) <= text.count('\n') / 2: yield f, text


def measure(root):
    """{file, or 'file function': lines} of what is over the limit"""
    sizes = {}
    for f, text in counted(root):
        n = text.count('\n')
        if n > FILE: sizes[f] = n
        for name, lines in functions(f, text):
            if lines > FUNCTION: sizes[f'{f} {name}'] = max(lines, sizes.get(f'{f} {name}', 0))
    return sizes


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--update', action='store_true'); ap.add_argument('--raise', dest='why'); ap.add_argument('--against', metavar='REV')
    args = ap.parse_args(); now = measure(ROOT); old = ratchet.load(LARGE.read_text())
    more = {k: v for k, v in now.items() if v > old.get(k, (0,))[0]}; less = [k for k, (n, _) in old.items() if n > now.get(k, 0)]
    if args.why or args.update and not more:
        LARGE.write_text(ratchet.dump({k: (v, args.why if k in more else old[k][1]) for k, v in now.items()})); more, less = {}, []
    for k, v in sorted(more.items())[:20]: print(f'too large: {k}: {v} lines, {old[k][0] if k in old else FUNCTION if " " in k else FILE} allowed')
    if more: print('Divide it where its responsibilities separate. If the growth is worth it: tools/sizes.py --raise "why"')
    if less: print(f'{len(less)} sizes in large.txt are smaller now or gone: run tools/sizes.py --update')
    print(f'sizes: {len([k for k in now if " " not in k])} files and {len([k for k in now if " " in k])} functions are over the limit')
    raised = ratchet.report(LARGE, ratchet.grown(ratchet.load(LARGE.read_text()), ratchet.load(ratchet.at(args.against, LARGE)))) if args.against else 0
    return 1 if more or less or raised else 0


if __name__ == '__main__': sys.exit(main())
