#!/usr/bin/env python3
"""Checks that no new test cuts functions out of a source file as text. Such a test breaks when the code around the function changes, without a fault in the app.
Put what is to be tested into a small file or header of its own, which the code and the test both include.
  cut_tests.py                 compare with cut_tests.txt, the older tests that do it: a new one is an error, and so is a listed one that no longer does (--update takes it out)
  cut_tests.py --update        write cut_tests.txt again; refuses to add tests
  cut_tests.py --raise WHY     also add the new ones, with WHY behind each: for code that cannot stand alone
  cut_tests.py --against REV   also compare the list with REV's: a new line needs a reason"""
import argparse, re, sys
from pathlib import Path
import ratchet

ROOT = Path(__file__).resolve().parents[1]
LIST = ROOT / 'tools/cut_tests.txt'
# ponytail: tools/parts.py, and a search for where a definition or a comment begins or ends, or for its #include lines. Another way is for the review to see
CUT = re.compile(r'''\btools\.parts\b|\bimport parts\b|\.index\(\s*start\b|startswith\(\(?["']#include|\[[^\[\]\n]{1,40}:\w+\.index\(\w+, |'''
                 r'''(?:\.(?:index|find|split|partition)\(|\b(?:between|cut|keys_between)\(\w+, )\s*[rf]*["'](?:\\n|[ ])*(?:(?<=\\n|  )\}|@Override|// |/\*\*|(?!void main\()(?:static|int|void|struct|typedef|enum|private|public|protected|final|def|class|#define) )''')


def measure(root):
    return {p.relative_to(root).as_posix(): 1 for p in sorted(root.glob('*/**/tests/**/test_*.py')) if CUT.search(p.read_text(encoding='utf-8'))}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--update', action='store_true'); ap.add_argument('--raise', dest='why'); ap.add_argument('--against', metavar='REV')
    args = ap.parse_args(); now = measure(ROOT); old = ratchet.load(LIST.read_text(), sized=False)
    new = [k for k in now if k not in old]; gone = [k for k in old if k not in now]
    if args.why or args.update and not new:
        LIST.write_text(ratchet.dump({k: (1, args.why if k in new else old[k][1]) for k in now}, sized=False)); new, gone = [], []
    for k in new: print(f'cuts functions out of a source file as text: {k}')
    if new: print('Put what it tests into a small file or header that both include. If that cannot be: tools/cut_tests.py --raise "why"')
    for k in gone: print(f'no longer cuts, or gone: {k}: run tools/cut_tests.py --update')
    print(f'cut tests: {len(now)} older tests cut functions out of a source file')
    before = ratchet.at(args.against, LIST) if args.against else ''   # empty: the list was not there yet
    return 1 if new or gone or before and ratchet.report(LIST, ratchet.grown(ratchet.load(LIST.read_text(), sized=False), ratchet.load(before, sized=False))) else 0


if __name__ == '__main__': sys.exit(main())
