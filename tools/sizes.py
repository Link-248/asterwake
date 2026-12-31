#!/usr/bin/env python3
"""Checks that files and functions stay small enough to read: a file 800 lines, a function 60.
Older ones that are larger stand in large.txt with their size. They may shrink, not grow, and a new one is an error.
  sizes.py           compare
  sizes.py --update  write the smaller sizes, take out what is small now; refuses anything larger or new (--allow-new writes it: say why in the commit)"""
import ast, re, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LARGE = ROOT / 'tools/large.txt'
FILE, FUNCTION = 800, 60
ROOM = 1.02   # so much an old large one may still grow in all: a fix there need not wait for a division
CODE = re.compile(r'(app|platform|prepare|runtime|tools)/.*\.(c|h|inc|cpp|py|java)$')
NOT_OURS = re.compile(r'/tests/|/test_|/androidTest/|/jvmtest/|/lsfg/|/fsr4npu/')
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


def measure(root):
    sizes = {}
    for f in subprocess.check_output(['git', 'ls-files', '-co', '--exclude-standard'], cwd=root, text=True).splitlines():
        if not CODE.match(f) or NOT_OURS.search(f) or not (root / f).is_file(): continue
        text = (root / f).read_text(errors='replace'); n = text.count('\n')
        if len(NUMBERS.findall(text)) > n / 2: continue
        if n > FILE: sizes[f] = n
        for name, lines in functions(f, text):
            if lines > FUNCTION: sizes[f'{f} {name}'] = max(lines, sizes.get(f'{f} {name}', 0))
    return sizes


def main():
    now = measure(ROOT); old = {k: int(v) for k, v in (l.rsplit(' ', 1) for l in LARGE.read_text().splitlines())} if LARGE.exists() else {}
    bad = {k: v for k, v in now.items() if v > old.get(k, 0) * ROOM + 1}
    if '--update' in sys.argv and (not bad or '--allow-new' in sys.argv):
        LARGE.write_text(''.join(f'{k} {v if k in bad else min(v, old[k])}\n' for k, v in sorted(now.items()))); return 0
    for k, v in sorted(bad.items())[:20]: print(f'too large: {k}: {v} lines, ' + (f'{old[k]} allowed' if k in old else f'{FUNCTION if " " in k else FILE} allowed'))
    if bad: print('Divide it where its responsibilities separate')
    print(f'sizes: {len([k for k in now if " " not in k])} files and {len([k for k in now if " " in k])} functions are over the limit')
    return 1 if bad else 0


if __name__ == '__main__': sys.exit(main())
