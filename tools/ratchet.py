"""The lists of old exceptions the checks keep (large.txt, known_links.txt) may only get shorter and their numbers smaller. Where more is worth it, the entry carries its reason:
  <entry>[ <size>][  # <reason>]
grown() is what the lists have to pass against another commit's: whatever became larger or new since needs a reason that was not there."""
import os, subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def load(text, sized=True):
    """{entry: (size, reason)}; entries of a list without sizes count as 1"""
    out = {}
    for line in text.splitlines():
        entry, _, why = line.partition('  # ')
        key, size = entry.rsplit(' ', 1) if sized else (entry, 1)
        out[key] = int(size), why.strip()
    return out


def dump(entries, sized=True):
    return ''.join(k + (f' {n}' if sized else '') + (f'  # {why}' if why else '') + '\n' for k, (n, why) in sorted(entries.items()))


def grown(now, old):
    """[(entry, size before or None, size now, reason or '')] for what is larger than in the old list or not in it. A reason the old entry had already does not count"""
    return [(k, old[k][0] if k in old else None, n, why if why != old.get(k, (0, ''))[1] else '') for k, (n, why) in sorted(now.items()) if n > old.get(k, (0, ''))[0]]


def at(rev, path):
    """A file's text at a commit, '' if it was not there yet"""
    subprocess.run(['git', 'rev-parse', '-q', '--verify', rev + '^{commit}'], cwd=ROOT, check=True, stdout=subprocess.DEVNULL)   # a commit that is not here is an error, not an empty list
    return subprocess.run(['git', 'show', f'{rev}:{Path(path).relative_to(ROOT).as_posix()}'], cwd=ROOT, capture_output=True, text=True).stdout


def report(path, more):
    """Prints what grown() found, on GitHub as notes beside the list. 1 when a reason is missing"""
    name, gha = Path(path).relative_to(ROOT).as_posix(), os.environ.get('GITHUB_ACTIONS') == 'true'
    for key, before, size, why in more:
        text = f'{key}: ' + (f'{before} -> {size}' if before else 'new') + (f': {why}' if why else ': no reason given')
        print(f'::{"warning" if why else "error"} file={name}::{text}' if gha else f'{name}: {"raised" if why else "raised without a reason"}: {text}')
    return int(any(not why for *_, why in more))
