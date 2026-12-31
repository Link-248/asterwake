#!/usr/bin/env python3
"""No system function is replaced twice. The loader ends every game at its start over a doubled entry (loader.c, "duplicate entry in the forced takeover list"),
and two branches that each add the same function merge without a conflict and compile.
Read twice: from the text, which sees every platform's branches, and after the preprocessor, which sees names that a macro puts together from pieces."""
import re, subprocess, unittest
from collections import defaultdict
from pathlib import Path
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

HOST = Path(__file__).resolve().parents[2]   # /
DEFINE = re.compile(r'^[ \t]*#[ \t]*define[ \t]+(\w+)\((\w+)[^)]*\)((?:.*\\\n)*.*)', re.M)
COMMENT = re.compile(r'"(?:\\.|[^"\\\n])*"|//[^\n]*|/\*.*?\*/', re.S)


def replaced(text, shared=()):
    """names that a file's macros hand to HLE_FORCE as their first argument; a macro of the file's own counts when its body passes its first parameter on"""
    text = COMMENT.sub(lambda m: m[0] if m[0][0] == '"' else ' ', text)
    takes = {'HLE_FORCE', 'HLE_FORCE_BIG', 'HLE_FORCE_ALIAS', *shared}; defines = DEFINE.findall(text)
    while more := {n for n, first, body in defines if n not in takes and re.search(rf'\b({"|".join(takes)})\(\s*{first}\s*,', body)}: takes |= more
    return re.findall(rf'\b(?:{"|".join(sorted(takes))})\(\s*"([^"]+)"', DEFINE.sub('', text))


def pasted(f):
    """names in the tables a file compiles to on this machine; a missing generated header is an error the names do not depend on"""
    out = subprocess.run(['cc', '-E', '-P', *INCLUDES, f'-I{HOST}/runtime', f'-I{HOST}', str(f)], capture_output=True, text=True).stdout
    return [''.join(re.findall(r'"([^"]*)"', n)) for n in re.findall(r'hle_force_ent\s+hle_force_\w+\s*=\s*\{\s*((?:"[^"]*"\s*)+),', out)]


def doubled(files, names=lambda f: replaced(f.read_text(errors='replace'))):
    where = defaultdict(list)
    for f in files:
        for n in names(f): where[n].append(f.name)
    return {n: w for n, w in where.items() if len(w) > 1}


class Unique(unittest.TestCase):
    def test_every_function_is_replaced_once(self):
        files = [f for f in sorted((HOST / 'runtime').rglob('*.[chm]')) if 'tests' not in f.parts and 'gen' not in f.parts]
        self.assertGreater(sum(len(replaced(f.read_text(errors='replace'))) for f in files), 1000, 'the macros have other names now: this test reads nothing')
        self.assertEqual(doubled(files), {})

    def test_names_put_together_by_a_macro(self):
        files = [f for f in sorted((HOST / 'runtime').rglob('*.c')) if 'tests' not in f.parts and 'HLE_FORCE' in f.read_text(errors='replace')]
        self.assertGreater(sum(len(pasted(f)) for f in files), 1900, 'the preprocessor gives no names: this test reads nothing')
        self.assertEqual(doubled(files, pasted), {})

    def test_a_macro_of_its_own_counts(self):
        a = '#define SHOP(m, id) SCREEN(m, "x", id)\n#define SCREEN(m, w, id) \\\n  HLE_FORCE(m, w, int, id, void) { return 0; }\nSHOP("_Za", h1) SHOP("_Zb", h2) // SHOP("_Zc", h3)\nHLE_FORCE("_Za", "y", int, h4, void) {}\n'
        self.assertEqual(sorted(replaced(a)), ['_Za', '_Za', '_Zb'])


if __name__ == '__main__': unittest.main()
