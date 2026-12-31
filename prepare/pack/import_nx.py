#!/usr/bin/env python3
"""Import an NXFormat archive as the dump folders Asterwake reads."""

import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import gamedump

TITLE_ID = re.compile(r'[0-9a-f]{16}')
REPO = Path(__file__).resolve().parents[2]


def organize(extracted, staged):
    """NXConvert names colliding program versions by title ID. Use its declaration to put them in Asterwake's layout."""
    with (extracted / 'extracted.nximport').open(encoding='utf-8') as manifest:
        if manifest.readline().rstrip('\n') != 'NXIMPORT\t1':
            raise gamedump.Error('NXConvert did not produce a version 1 extraction manifest')
        dumps = set()
        for line in manifest:
            if not line.startswith('snapshot\t'):
                continue
            fields = line.rstrip('\n').split('\t')
            _, _, relative, platform, app, program, _, kind, version, *_ = fields
            if not TITLE_ID.fullmatch(app) or platform not in ('switch1', 'switch2', 'unknown'):
                raise gamedump.Error('invalid application in the NXConvert extraction manifest')
            if not re.fullmatch(r'[0-9]+', version):
                raise gamedump.Error(f'invalid NXConvert snapshot version: {version}')
            source = extracted / relative
            if extracted not in source.resolve().parents or not source.is_dir():
                raise gamedump.Error(f'invalid NXConvert snapshot directory: {relative}')
            dump = staged / f'{platform}-{app}'
            if kind == 'dlc':
                dlc, title, exported_version = source.parts[-3:]
                if dlc != 'dlc' or not TITLE_ID.fullmatch(title) or exported_version != version:
                    raise gamedump.Error(f'NXConvert did not identify this add-on: {relative}')
                target = dump / 'dlc' / title / version
            elif kind in ('base', 'update', 'standalone-update'):
                if program != '-' and not TITLE_ID.fullmatch(program):
                    raise gamedump.Error(f'invalid program in NXConvert snapshot: {relative}')
                index = 0 if program == '-' else int(program, 16) & 0xff
                target = dump / ('base' if kind == 'base' else f'updates/{version}') / 'program' / str(index)
            else:
                raise gamedump.Error(f'unsupported NXConvert snapshot type: {kind}')
            if target.exists():
                raise gamedump.Error(f'{target.relative_to(staged)}: multiple snapshots for this program and version')
            target.parent.mkdir(parents=True, exist_ok=True)
            source.rename(target)
            dumps.add(dump)
    if not dumps:
        raise gamedump.Error('the NX archive has no game snapshots')
    for dump in sorted(dumps):
        gamedump.scan(dump)
    return next(iter(dumps)) if len(dumps) == 1 else staged


def import_nx(archive, output, nxconvert='nxconvert'):
    archive, output = archive.resolve(), output.absolute()
    if archive.suffix.lower() != '.nx' or not archive.is_file():
        raise gamedump.Error(f'{archive}: select an existing .nx archive')
    if output.exists() or output.is_symlink():
        raise gamedump.Error(f'{output}: select a new output folder')
    output = output.resolve()
    if output.is_relative_to(REPO):
        raise gamedump.Error(f'{output}: game files must stay outside the repository')
    with tempfile.TemporaryDirectory(prefix='.nx-import-', dir=output.parent) as temp:
        extracted, staged = Path(temp) / 'extracted', Path(temp) / 'organized'
        try:
            subprocess.run([nxconvert, 'extract', str(archive), str(extracted), '--no-restore'], check=True)
        except FileNotFoundError as e:
            raise gamedump.Error('install NXConvert 1.0.4 or later and put nxconvert on PATH (prepare/pack/import_nx.py also takes --nxconvert)') from e
        except subprocess.CalledProcessError as e:
            raise gamedump.Error(f'NXConvert could not extract the archive (exit {e.returncode})') from e
        organize(extracted, staged).rename(output)


def dump_of(archive):
    """The dump folder beside an archive, named as it is; extracted when it is not there yet."""
    dump = archive.with_suffix('')
    if not dump.exists():
        print(f'extracting {archive.name} to {dump}', flush=True)
        try:
            import_nx(archive, dump)
        except OSError as e:
            raise gamedump.Error(f'could not extract {archive}: {e}') from e
    games = sorted(p.name for p in dump.glob('*-????????????????') if (p / 'base').is_dir() or (p / 'updates').is_dir())
    if games:
        raise gamedump.Error(f'{dump} holds several games, pack one of its folders: {", ".join(games)}')
    print(f'using the extracted game in {dump} (delete that folder to extract the archive again)', flush=True)
    return dump


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path, help='your own decrypted .nx archive')
    parser.add_argument('output', type=Path, help='new dump folder outside the repository')
    parser.add_argument('--nxconvert', default='nxconvert', help='path to the NXConvert CLI (default: nxconvert on PATH)')
    args = parser.parse_args()
    try:
        import_nx(args.archive, args.output, args.nxconvert)
    except (gamedump.Error, OSError, ValueError) as e:
        sys.exit(f'[RED] {e}')
    print(f'done: {args.output}. Copy the dump to your device and add it in Asterwake.')


if __name__ == '__main__':
    main()
