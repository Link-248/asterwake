#!/usr/bin/env python3
"""Checks that no part of the code uses a part it should not know about, and that code for one game stays where it belongs (titles/ and runtime/extras).
  arch.py                 compare with known_links.txt: a new wrong link is an error, and so is a listed one that is gone (--update takes it out)
  arch.py --update        write known_links.txt again; refuses to add links. Also writes the maps in docs/architecture.md, made from modules.toml
  arch.py --raise WHY     also add the new lines, with WHY behind each: for the rare one that is worth it
  arch.py --against REV   also compare with REV: a new line of known_links.txt needs a reason, and so does a module that may use more than it did (why = "..." beside its uses)
  arch.py --json FILE     also write every link between modules, for the map
  arch.py --only launcher one program only (runtime, prepare, launcher)
A module is a folder below runtime/, prepare/ or the launcher's package; modules.toml says what each may use. The game process needs the Android NDK (ANDROID_NDK_HOME, or the newest one of the Android SDK)."""
import argparse, ast, collections, json, re, subprocess, sys, tempfile, tomllib
from pathlib import Path
import ratchet

HERE = Path(__file__).resolve().parent
KNOWN = HERE / 'known_links.txt'
PAGE = 'docs/architecture.md'   # for people: its maps and tables are made here, the rest is written by hand
JAVA_LEX = re.compile(r'//[^\n]*|/\*.*?\*/|"""(?:\\.|[^\\])*?"""|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'', re.S)
JAVA_PACKAGE = 'java/dev/nxnative/android'
TITLE_ID = re.compile(r'(?i)(?<![0-9a-f])(?:0x)?(0[14]00(?!0{8})[0-9a-f]{12})(?![0-9a-f])')   # a game's, not the system's (0100000000...)
BORROWED = {'vk_android_build': (('BORROWED', 'dmsh_build'), ('KEY_FNS', 'shader_split'))}   # tuple of function names in the file, the file they are cut from


def runtime_links(root):
    """{file: path}, {(from, to): {symbol}} over the compiled files of the general game host"""
    import android_objects
    with tempfile.TemporaryDirectory() as out:
        objects = android_objects.compile_host(root, Path(out), optimise='-O1')
        needs, defined, hooks = {}, {}, {}
        for source, obj in objects.items():
            needs[source] = set()
            for line in subprocess.check_output([android_objects.tool('llvm-nm'), obj], text=True).splitlines():
                *_, kind, symbol = line.split()
                if kind == 'U': needs[source].add(symbol)
                elif kind in 'TDBR': defined[symbol] = source
                elif kind in 'WV': hooks.setdefault(symbol, []).append(source)
    # A weak stand-in is there for programs without the real function. Where the stand-in's module may use the real one's, the link is an ordinary one. Otherwise it is a hook,
    # which a module above fills in: the function belongs to the stand-in's module, and the module above has to be one that may use that
    rules = tomllib.loads((HERE / 'modules.toml').read_text())['runtime']
    order, module = list(rules), lambda source: Path(source).parts[1]
    links = collections.defaultdict(set)
    for symbol, sources in hooks.items():
        real, own = defined.get(symbol), min(sources, key=lambda s: order.index(module(s)))
        if real and (module(real) == module(own) or module(real) in rules[module(own)]['uses']): continue
        defined[symbol] = own
        if real: links[real, own].add(symbol)
    for source, symbols in needs.items():
        for symbol in symbols:
            if defined.get(symbol, source) != source: links[source, defined[symbol]].add(symbol)
    return {s[:-2]: s for s in needs}, {(a[:-2], b[:-2]): v for (a, b), v in links.items()}


def prepare_links(root):
    """{file: path}, {(from, to): {name}} over the preparation tools: imports, and functions cut out of another tool's text"""
    files = {p.stem: p for p in sorted((root / 'prepare').glob('*/*.py')) if p.parent.name != 'tests'}
    links = collections.defaultdict(set)
    for name, path in files.items():
        tree = ast.parse(path.read_text(), str(path))
        for node in ast.walk(tree):
            targets = [a.name for a in node.names] if isinstance(node, ast.Import) else [node.module or ''] if isinstance(node, ast.ImportFrom) else []
            for target in (t.rsplit('.', 1)[-1] for t in targets):
                if target in files and target != name: links[name, target].add(target)
        for constant, source in BORROWED.get(name, ()):
            for node in tree.body:
                if not isinstance(node, ast.Assign): continue
                first, value = node.targets[0], node.value
                if isinstance(first, ast.Tuple) and isinstance(value, ast.Tuple): first, value = first.elts[0], value.elts[0]
                if getattr(first, 'id', '') == constant: links[name, source] |= {f'text of {n}' for n in ast.literal_eval(value)}
    return files, dict(links)


def launcher_links(root):
    """{class: path}, {(from, to): {class}} over the launcher's classes, from the source without comments and strings"""
    files = {p.stem: p for d in ('main', 'ondevice') for p in sorted((root / 'app/src' / d / JAVA_PACKAGE).glob('**/*.java'))}
    links = {}
    for name, path in files.items():
        text = JAVA_LEX.sub(lambda m: '""' if m[0][0] == '"' else ' ', path.read_text())
        nested = set(re.findall(r'\b(?:class|interface|enum|record) (\w+)', text))
        body = '\n'.join(l for l in text.split('\n') if not l.startswith(('import ', 'package ')))
        for other in set(re.findall(r'(?<![\w.])[A-Z]\w*', body)) & files.keys() - nested - {name}: links[name, other] = {other}
    return files, links


def module_folder(program, path):
    """The folder that says a file's module: runtime/<module>/..., prepare/<module>/..., .../dev/nxnative/android/<module>/..."""
    return path.parts[path.parts.index('android', 4) + 1] if program == 'launcher' else 'vulkan' if path.parts[0] == 'platform' else path.parts[1]


def measure(program, root, modules):
    files, links = {'runtime': runtime_links, 'prepare': prepare_links, 'launcher': launcher_links}[program](root)
    named = {n: m for m, rule in modules.items() for n in rule.get('files', ())}
    place = {name: named.get(name, module_folder(program, Path(path).relative_to(root) if Path(path).is_absolute() else Path(path))) for name, path in files.items()}
    lost = sorted(n for n, m in place.items() if m not in modules)
    if lost: sys.exit(f'{program}: in no module of modules.toml: {", ".join(lost)}')
    between = collections.defaultdict(set)   # (module, module): the things taken; the game process counts a symbol once, the others count each user
    for (a, b), names in links.items():
        if place[a] == place[b]: names = {n for n in names if n.startswith('text of ')}   # cut out of a neighbour's text: wrong inside a module too
        if names: between[place[a], place[b]] |= names if program == 'runtime' else {f'{a} {n}' for n in names}
    lines = collections.Counter()
    for name, module in place.items(): lines[module] += (root / files[name]).read_text().count('\n')
    wrong = {k: v for k, v in between.items() if k[1] not in modules[k[0]]['uses']}
    if program == 'runtime':
        for k, v in wrong_includes(root, modules).items(): wrong[k] = wrong.get(k, set()) | v
    return place, lines, between, wrong


def wrong_includes(root, modules):
    """Headers of the game process that a module may not use: {(module, module): {file includes header}}. The symbols do not show these (types, constants, inline functions)"""
    out = collections.defaultdict(set)
    for f in (p for m in modules for p in (root / 'runtime' / m).rglob('*') if p.suffix in ('.c', '.h', '.inc', '.S') and 'tests' not in p.parts):
        m = f.relative_to(root).parts[1]
        for i in re.findall(r'^\s*#\s*include "(\w+)/([^"]+)"', f.read_text(errors='replace'), re.M):
            if i[0] in modules and i[0] != m and i[0] not in modules[m]['uses']: out[m, i[0]].add(f'{f.relative_to(root)} includes {i[1]}')
    return out


def single_games(root):
    """Shipped code outside runtime/extras that names a game by its title ID: {'game <file> <title ID>'}. Comments may name games"""
    out = set()
    for f in (p for d in ('runtime', 'prepare', 'app/src/main', 'app/src/ondevice', 'platform') for p in (root / d).rglob('*') if p.suffix in ('.c', '.h', '.inc', '.cpp', '.java', '.py')):
        name = f.relative_to(root).as_posix()
        if '/tests/' in name or name.startswith(('runtime/extras/', 'runtime/gen/')): continue   # gen: made from the profiles
        text = f.read_text(errors='replace')
        if f.suffix == '.py':
            tree = ast.parse(text); notes = {id(n.value) for n in ast.walk(tree) if isinstance(n, ast.Expr)}
            text = '\n'.join(str(n.value) if isinstance(n.value, str) else hex(n.value) for n in ast.walk(tree) if isinstance(n, ast.Constant) and type(n.value) in (str, int) and id(n) not in notes)
        else: text = JAVA_LEX.sub(lambda m: m[0] if m[0][0] == '"' else ' ', text)
        out |= {f'game {name} {i.upper()}' for i in TITLE_ID.findall(text)}
    return out


def picture(rules):
    """The maps and tables of docs/architecture.md: each program's modules, from the one that may know all others down, with arrows to what they may use"""
    out = []
    for program, modules in rules.items():
        above = {m: set(r['uses']) for m, r in modules.items()}   # an arrow only where no path over another module says the same
        arrows = [f'  {m} --> {u}' for m in reversed(modules) for u in modules[m]['uses'] if not any(u in above[x] for x in above[m] - {u})]
        out += [f'### {program.capitalize()}', '', '```mermaid', 'flowchart TD', *arrows, '```', '', '| Module | What it is for | May use |', '|---|---|---|']
        out += [f"| `{m}` | {modules[m]['about']} | {', '.join(modules[m]['uses']) or 'nothing'} |" for m in reversed(modules)] + ['']
    return '\n'.join(out)


def page(root, rules, write):
    """Whether docs/architecture.md shows the modules as modules.toml has them"""
    path = root / PAGE; text = path.read_text(); start, end = '<!-- made by tools/arch.py --update -->\n', '<!-- end -->'
    head, _, rest = text.partition(start); _, _, tail = rest.partition(end); new = f'{head}{start}\n{picture(rules)}{end}{tail}'
    if write: path.write_text(new)
    return write or new == text


def wider(now, old):
    """What modules may use now and could not at the old modules.toml, as ratchet.grown() has it. A module that is new, or only uses a new one, is no wider rule"""
    return [(f'{p}.{m} may use {u}', None, 1, r.get('why', '') if r.get('why') != old[p][m].get('why') else '')
            for p, modules in now.items() for m, r in modules.items() if m in old.get(p, {}) for u in r['uses'] if u in old[p] and u not in old[p][m]['uses']]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--root', type=Path, default=HERE.parent); ap.add_argument('--json', type=Path); ap.add_argument('--only')
    ap.add_argument('--update', action='store_true'); ap.add_argument('--raise', dest='why'); ap.add_argument('--against', metavar='REV')
    args = ap.parse_args()
    rules = tomllib.loads((HERE / 'modules.toml').read_text())
    programs = [args.only] if args.only else list(rules)
    known = ratchet.load(KNOWN.read_text(), sized=False)
    kept = {l for l in known if l.split(' ', 1)[0] not in (*programs, 'game')}
    found, report = single_games(args.root), {}
    for program in programs:
        place, lines, links, wrong = measure(program, args.root, rules[program])
        report[program] = dict(edges={f'{a}>{b}': len(v) for (a, b), v in links.items()}, files=collections.Counter(place.values()), lines=lines, wrong=sum(map(len, wrong.values())),
                               links=sum(map(len, links.values())), uses={m: r['uses'] for m, r in rules[program].items()}, about={m: r['about'] for m, r in rules[program].items()})
        found |= {f'{program} {a}>{b} {n}' for (a, b), names in wrong.items() for n in names}
        print(f'{program}: {report[program]["wrong"]} wrong links of {report[program]["links"]}')
    if args.json: args.json.write_text(json.dumps(report))
    new, gone = sorted(found - known.keys()), sorted(known.keys() - kept - found)
    if args.why or args.update and not new:
        KNOWN.write_text(ratchet.dump({l: (1, args.why if l in new else known[l][1]) for l in kept | found}, sized=False)); page(args.root, rules, True); new, gone = [], []
    for line in new[:40]: print('new:', line)
    if any(l.startswith('game ') for l in new): print('Code that names one game. Fix the cause every game shares, or put it into runtime/extras and its data into titles/<id>')
    if any(not l.startswith('game ') for l in new): print('New wrong links. Move the code or pass a callback; modules.toml says what each module may use')
    if gone: print(f'{len(gone)} lines of known_links.txt are gone from the code: run tools/arch.py --update')
    same = args.root != HERE.parent or page(args.root, rules, False)
    if not same: print(f'{PAGE} does not show the modules as they are: run tools/arch.py --update')
    raised = 0
    if args.against:
        old = tomllib.loads(ratchet.at(args.against, HERE / 'modules.toml'))
        raised = ratchet.report(KNOWN, ratchet.grown(ratchet.load(KNOWN.read_text(), sized=False), ratchet.load(ratchet.at(args.against, KNOWN), sized=False))) | ratchet.report(HERE / 'modules.toml', wider(rules, old))
    return 1 if new or gone or raised or not same else 0


if __name__ == '__main__':
    sys.path.insert(0, str(Path(__file__).resolve().parents[1])); import prepare  # noqa: F401 (its folders)
    sys.exit(main())
