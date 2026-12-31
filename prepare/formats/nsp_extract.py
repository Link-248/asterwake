#!/usr/bin/env python3
# Unpacks plaintext NSPs, as NSP Box (github.com/smarkyie/NSP-Box) writes them, into a dump folder in the flattened layout prepare/formats/gamedump.py reads. No keys: an
# encrypted NCA, a patch and anything else this does not know is refused (prepare/formats/nsp.py). An NSP Box game NSP is a complete snapshot of one version (the update is
# already laid over the base), so it becomes updates/<version>/ (base/ for version 0): exefs/, romfs/, control/ (control.nacp, icon_<Language>.dat) and meta/<record>.cnmt;
# a DLC NSP becomes dlc/<DLC title ID>/<version>/romfs/ with its record in meta/. An existing folder is never overwritten (that package is refused, nothing is written for it).
# Each NCA's SHA-256 is checked against its name and the metadata record unless --no-verify.
# Usage: nsp_extract.py <file.nsp>... --out <dump folder> [--no-verify]   (exit 1 on error)
import argparse, os, shutil, sys, tempfile
from pathlib import Path

import cnmt, nsp


class Error(Exception): pass


def target(out, pkg):
    """The folder of a package in the dump folder: base/ or updates/<version>/ of a game, dlc/<ID>/<version>/ of an add-on"""
    if pkg.kind == nsp.ADDON: return out / 'dlc' / f'{pkg.id:016X}' / str(pkg.version)
    version = out / 'updates' / str(pkg.version) if pkg.version else out / 'base'
    return version / f'program{pkg.program}' if pkg.program else version   # another program of the application (gamedump.program_dir)


def check_destination(out, dest):
    here = out
    for part in ('', *dest.relative_to(out).parts):
        here = here / part
        if here.is_symlink() or hasattr(here, 'is_junction') and here.is_junction():
            raise Error(f'{here}: a link in the output folder. Choose a folder on local storage.')
        if here.exists() and not here.is_dir(): raise Error(f'{here}: expected a folder')
    if dest.exists(): raise Error(f'{dest}: exists already. Remove it or choose another --out.')


def output_file(folder, name):
    rel = Path(name)
    if rel.anchor or '..' in rel.parts or '\\' in name or '\0' in name: raise Error(f'Invalid package path {name!r}')
    file = folder / rel
    file.parent.mkdir(parents=True, exist_ok=True)
    return file.open('xb')


def extract(path, out, verify=True, say=print):
    """Stage all programs together so an interrupted copy can be retried."""
    with nsp.open_nsp(path, verify=verify) as n:
        plan = {target(out, pkg): pkg for pkg in n.packages}
        if len(plan) != len(n.packages): raise Error(f'{path}: two packages have the same output folder')
        for dest in plan: check_destination(out, dest)
        sizes = {d: len(p.cnmt) + sum(s for _, s in p.files.values()) for d, p in plan.items()}
        need = sum(sizes.values())
        out.mkdir(parents=True, exist_ok=True)
        free = shutil.disk_usage(out).free
        if free < need + (64 << 20): raise Error(f'{out}: {need / 2**30:.2f} GiB to write plus 64 MiB spare, {free / 2**30:.2f} GiB free')
        with tempfile.TemporaryDirectory(prefix='.extract-', dir=out) as work:
            for dest, pkg in plan.items():
                tmp = Path(work) / dest.relative_to(out)
                for rel, (off, size) in pkg.files.items():
                    with output_file(tmp, rel) as o: n.copy_to(off, size, o)
                with output_file(tmp / 'meta', pkg.cnmt_name) as o: o.write(pkg.cnmt)
            for dest in plan: check_destination(out, dest)
            for dest in plan:
                if dest.parent in plan: continue   # program1, program2, ... move with their version
                dest.parent.mkdir(parents=True, exist_ok=True)
                os.rename(Path(work) / dest.relative_to(out), dest)
        for dest, pkg in plan.items():
            say(f'{path.name}: {cnmt.TYPES[pkg.kind]} {pkg.id:016X} v{pkg.version} → {dest} ({len(pkg.files):,} files, {sizes[dest] / 2**20:.1f} MiB)')
        return list(plan)


def main(argv=None):
    ap = argparse.ArgumentParser(description='Unpack plaintext NSPs (NSP Box) into a dump folder')
    ap.add_argument('nsp', nargs='+', type=Path)
    ap.add_argument('--out', required=True, type=Path, help='the dump folder (made if missing)')
    ap.add_argument('--no-verify', action='store_true', help='skip the SHA-256 check of each NCA (one less read of the NSP)')
    a = ap.parse_args(argv)
    try:
        for p in a.nsp: extract(p, a.out, verify=not a.no_verify)
        return 0
    except (Error, nsp.Error, OSError) as e:
        print(f'[RED] {e}', file=sys.stderr); return 1


if __name__ == '__main__':
    sys.exit(main())
