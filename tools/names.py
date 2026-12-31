#!/usr/bin/env python3
"""Names a Python file uses and nothing defines: a fault that otherwise shows only when that line runs, on a phone in the middle of a preparation. Exit 1 when there is one.

Usage: names.py     every tracked Python file. Only module-level names count; a line with `# noqa: F821` gives its name from outside."""
import builtins, dis, importlib, re, subprocess, sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent


def codes(code):
    yield code
    for const in code.co_consts:
        if hasattr(const, 'co_code'): yield from codes(const)


def undefined(path):
    source = path.read_text(encoding='utf-8'); lines = source.split('\n')
    known, used = {*dir(builtins), '__file__', '__annotations__', '__path__'}, set()
    for module in re.findall(r'^from (\w+) import \*', source, re.M):
        try: known.update(dir(importlib.import_module(module)))
        except ImportError: return []   # needs a package this Python does not have (capstone): nothing can be said
    for code in codes(compile(source, str(path), 'exec')):
        line = code.co_firstlineno
        for i in dis.get_instructions(code):
            line = i.positions.lineno or line
            if i.opname in ('STORE_NAME', 'STORE_GLOBAL'): known.add(i.argval)
            elif i.opname in ('LOAD_GLOBAL', 'LOAD_NAME', 'LOAD_FROM_DICT_OR_GLOBALS'): used.add((line, i.argval))
    return [(line, name) for line, name in sorted(used) if name not in known and 'noqa: F821' not in lines[line - 1]]


found = [f'{f}:{line}: nothing defines {name}' for f in subprocess.check_output(['git', 'ls-files', '*.py'], cwd=REPO, text=True).split() for line, name in undefined(REPO / f)]
if found: sys.exit('\n'.join(found))
