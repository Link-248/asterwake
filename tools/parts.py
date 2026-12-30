"""Definitions out of the C sources by name, for tests that compile a few of them with stand-ins for the rest.
A file that is divided into parts (vka_tex.c: the files that include vka_tex_parts.h, which names them in its first line) counts as one source."""
import functools, re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ATOMIC = re.compile(r'_Atomic\(([^()]|\([^()]*\))*\)')
PLAIN = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'', re.S)


def files(path):
    """the C files a source consists of, the header they share first"""
    path = ROOT / path; head = path.with_name(path.stem + '_parts.h')
    if not head.exists(): return [path]
    return [head, *(path.with_name(n) for n in dict.fromkeys(re.findall(r'\b\w+\.[ch]\b', head.read_text(encoding='utf-8').split('\n', 1)[0])))]


def whole(path):
    return '\n'.join(f.read_text(encoding='utf-8') for f in files(path))


@functools.cache
def definitions(path):
    """[(text, text without comments and strings)] of everything at the top level of a source but declarations"""
    found = []
    for f in files(path):
        text = f.read_text(encoding='utf-8'); plain = PLAIN.sub(lambda m: re.sub(r'[^\n]', ' ', m[0]), text); plain = ATOMIC.sub('_Atomic', plain)
        start = depth = 0; lines = text.split('\n'); bare = plain.split('\n')
        for i, line in enumerate(bare):
            if depth == 0 and not line.strip() and start == i: start = i + 1; continue
            directive = line.lstrip().startswith('#') or (i > start and bare[start].lstrip().startswith('#'))
            if not directive: depth += line.count('{') + line.count('(') - line.count('}') - line.count(')')
            if line.startswith('}'): depth = 0   # also after branches of an #if that open the same block twice
            done = depth == 0 and (not line.endswith('\\') if directive else line.rstrip().endswith((';', '}')))
            if done:
                a, b = '\n'.join(lines[start:i + 1]), '\n'.join(bare[start:i + 1]); start = i + 1
                a, b = (re.sub(r'(?s)^((?://[^\n]*\n)*)extern (struct \w+ \{.*\}).*', r'\1\2;', x) for x in (a, b))   # the type of a shared variable
                if not re.match(r'\s*(extern\b|struct \w+;)', b) and not re.match(r'(?!typedef|struct|enum|union)[^={]*\)[^={]*;\s*$', b): found.append((a, b))
    return found


def defines(plain, name):
    if plain.lstrip().startswith('#'): return re.match(rf'\s*#\s*define {name}\b', plain)
    head, _, body = plain.partition('{')
    outer = plain
    while '{' in outer and (less := re.sub(r'\{[^{}]*\}', '', outer)) != outer: outer = less   # struct { … } name
    if re.match(rf'\s*NVN\w*\({name}\b', plain): return True   # a function of the graphics API
    if body and re.search(r'\)\s*$', head): return re.search(rf'\b{name}\s*\([^=]*$', head)   # a function: nothing else inside it counts
    if re.match(r'\s*(typedef|(static )?(const )?(struct|enum|union))\b', plain):
        if re.search(rf'\b(struct|enum|union) {name}\s*\{{|\}}[^;{{]*\b{name}\b|^\s*typedef[^{{;]*\b{name}\s*[;)]', plain): return True
        if 'enum' in head and re.search(rf'[{{,]\s*{name}\s*[=,}}]', plain): return True
    return re.search(rf'(^|[;,])[^=;{{]*\b{name}\s*(\[[^\]]*\]\s*)*[=;,]', outer)


def take(path, names):
    """the named functions, types, macros and variables of a source, in this order, each once"""
    out = []
    for name in names.split():
        texts = [a for a, b in definitions(path) if defines(b, name)]
        if not texts: raise KeyError(f'{path} defines no {name}')
        out += [t for t in texts[:2 if re.match(r'\s*(//.*\n)*typedef struct \w+ \w+;', texts[0]) else 1] if t not in out]   # a type named ahead of its body
    return '\n'.join(out) + '\n'
