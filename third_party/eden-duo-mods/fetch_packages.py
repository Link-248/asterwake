#!/usr/bin/env python3
"""fetch_packages.py <folder>: downloads every package packages.tsv pins into <folder> and checks its size and sha256 (a file already
there and correct is kept). Then build with -PnxCompanions=<folder>."""
import hashlib, sys, urllib.request
from pathlib import Path

RELEASES = 'https://github.com/igawa6/eden-duo-companions/releases/download'


def rows():
    for line in (Path(__file__).parent / 'packages.tsv').read_text().splitlines():
        if line and not line.startswith(('#', 'title\t')):
            yield line.split('\t')


def good(path, size, sha):
    return path.is_file() and path.stat().st_size == int(size) and hashlib.sha256(path.read_bytes()).hexdigest() == sha


def main():
    out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
    for title, tag, name, size, sha in rows():
        dest = out / name
        if good(dest, size, sha): continue
        tmp = dest.with_suffix('.part')
        with urllib.request.urlopen(f'{RELEASES}/{tag}/{name}', timeout=60) as r: tmp.write_bytes(r.read())
        if not good(tmp, size, sha): tmp.unlink(); raise SystemExit(f'{name}: size or sha256 differs from packages.tsv')
        tmp.replace(dest); print(f'{name}: fetched')
    print(f'{out}: every pinned package present')


if __name__ == '__main__':
    main()
