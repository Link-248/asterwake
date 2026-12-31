#!/usr/bin/env python3
"""Writes docs/reference/settings.md from the launcher's list of settings (settings/Setting.java).
  settings_table.py          write it
  settings_table.py --check  fail when it is out of date (app/tests/test_settings_table.py)"""
import re, sys
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MAIN = ROOT / 'app/src/main'
LIST = MAIN / 'java/dev/nxnative/android/settings/Setting.java'
TABLE = ROOT / 'docs/reference/settings.md'
ENTRY = re.compile(r'    // ---- (?P<section>[^\n]*?) ----\n|    /\*\* (?P<text>[^\n]*?) \*/\n    public static final Setting<\w+> \w+ = (?P<where>app|game|both)\("(?P<key>\w+)", (?P<rest>.*?);\n', re.S)
WHERE = {'app': 'Settings', 'game': 'the game', 'both': 'Settings, the game'}


def default(rest):
    """The default as written, up to the comma or bracket that ends it"""
    depth = 0
    for i, c in enumerate(rest):
        if c == ')' and depth == 0: break
        depth += (c in '([') - (c in ')]')
    value = rest[:i]
    named = re.fullmatch(r'([A-Z]\w+)\.(\w+)(?:\[\w+\.(\w+)\])?', value)
    if named:   # a constant of another class, or one of its list's values
        source = next((LIST.parents[1]).rglob(named[1] + '.java')).read_text(encoding='utf-8')
        at = lambda name: re.search(rf'\b{name} = (\{{[^}}]*\}}|"[^"]*"|[^,;]+)', source)[1]
        value = at(named[2])
        if re.fullmatch(r'[A-Z]\w+', value): value = at(value)
        if named[3]: value = value.strip('{}').split(', ')[int(at(named[3]))]
    return {'true': 'on', 'false': 'off', '(String) null': 'none', '""': 'empty', '0.25f': '0.25'}.get(value, value.strip('"'))


def table():
    strings = {s.get('name'): ''.join(s.itertext()).replace("\\'", "'") for f in sorted((MAIN / 'res/values').glob('*.xml')) for s in ET.parse(f).getroot().iter('string')}
    out = ['# Settings', '', 'Made by `tools/settings_table.py` from `settings/Setting.java`, where each setting is defined once. Change that file, not this one.', '',
           'A value is kept under its key, and a game\'s own value under `key@title ID`. The last column names the line a game is started with.']
    for m in ENTRY.finditer(LIST.read_text(encoding='utf-8')):
        if m['section']:
            section = m['section']; continue
        rest = m['rest']
        if section: out += ['', f'## {section}', '', '| Setting | What it does | Set in | Default | Key | Line |', '|---|---|---|---|---|---|']; section = None
        title = re.search(r'\.row\("[^"]+", R\.string\.(\w+)\)', rest)
        lines = re.findall(r'"((?:DM|TU)_\w+)', ' '.join(re.findall(r'\.(?:becomes|passes)\([^\n]*?\)', rest)))
        out.append(f"| {strings[title[1]] if title else '(no row)'} | {m['text']} | {WHERE[m['where']]} | {default(rest)} | `{m['key']}` | {', '.join(f'`{x}`' for x in dict.fromkeys(lines))} |")
    return '\n'.join(out) + '\n'


if __name__ == '__main__':
    text = table()
    if '--check' in sys.argv:
        if TABLE.read_text(encoding='utf-8') != text: sys.exit('docs/reference/settings.md is out of date: run tools/settings_table.py')
    else: TABLE.write_text(text, encoding='utf-8')
