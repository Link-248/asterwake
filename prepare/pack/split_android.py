#!/usr/bin/env python3
"""Run a full on-device split and publish the discovered shader tables for this build."""
import collections
import itertools
import json
import os
import re
import shutil
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: E702 (its folders)
import android_profile
import dmsh_chain
import game

FOUND = 'shaders.found'   # beside the tables: a search of this build found shaders
TABLES = ('shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv', 'pso_pairs.tsv')
MAP_HEADER = 'package\tindex\tstage\tdm_ctl_sha16\tsource\n'
STAGES = {'vs': 'vertex', 'hs': 'hull', 'ds': 'domain', 'gs': 'geometry', 'ps': 'pixel', 'cs': 'compute', 'ts': 'task', 'ms': 'mesh'}


def records(path):
    with path.open(encoding='utf-8') as f:
        for line in f:
            if line.strip() and not line.startswith('#'): yield line.rstrip('\n').split('\t')


def publish_none(g, pkg, outputs):
    """A game that draws with Vulkan itself hands the phone's driver its own SPIR-V while it runs (runtime/vulkan/vka_guestvk.c), one that draws with OpenGL gives Mesa its
    shaders' text (vka_guestgl.c): there is nothing to scan or translate, and the marker says so ('none')"""
    gl = g.get('graphics') == 'gl'   # (the launcher unpacks Mesa for it: MesaGl.java)
    pkg.mkdir(parents=True, exist_ok=True)
    for name, out in zip(TABLES, outputs, strict=True):
        text = MAP_HEADER if name == TABLES[0] else ''
        out.write_text(text, encoding='utf-8'); g.table(name).write_text(text, encoding='utf-8')
    tmp = g.table('split.tsv.partial')
    tmp.write_text(f'game\t{g.id}\ninputs\t{dmsh_chain.inputs(g)}\ncount\t0\nnone\t1\n' + ('api\tgl\n' if gl else ''), encoding='utf-8')
    os.replace(tmp, g.table('split.tsv'))
    print(f'shaders: {g.id} draws with {"OpenGL" if gl else "Vulkan"} and brings its own shaders: nothing to translate', flush=True)


def publish(g, pkg, sources, unreadable=0):
    if len(sources) != len(TABLES): raise ValueError('a provisional split requires the map, facts and both shader pair tables')
    marker = g.table('split.tsv')
    marker.unlink(missing_ok=True)
    with tempfile.TemporaryDirectory(dir=g.dir, prefix='.tables-') as td:
        tmp = Path(td)
        for name, src in zip(TABLES, sources): shutil.copyfile(src, tmp / name)
        rows = records(tmp / TABLES[0])
        if next(rows, None) != MAP_HEADER.split():
            raise ValueError('invalid split shader map header')
        indices, keys = collections.Counter(), set()
        for row in rows:
            if len(row) != 5: raise ValueError('invalid shader map row')
            file, index, stage, key, source = row
            part = re.fullmatch(r'([a-z]+)_[a-zA-Z0-9_]+\.bin', file)
            if not part or STAGES.get(part[1]) != stage or index != str(indices[file]) or not source:
                raise ValueError(f'invalid shader map entry {row}')
            if key in keys or not re.fullmatch('[0-9a-f]{16}', key): raise ValueError(f'invalid or repeated shader key {key}')
            keys.add(key); indices[file] += 1
        reader = os.environ.get('DM_PACKER_COMMIT', '')
        if not keys:   # Profile.asksAll starts without a library. A new reader gets another chance even when every file was read.
            if not unreadable and (version := os.environ.get('NX_SPLIT_READER')): reader = 'empty-' + version
            unreadable = max(unreadable, 1)
            print(f'[RED] no shader found in the files of {g.id} (detected graphics {g.get("graphics")}): it builds its shaders while it plays', flush=True)
        for file in indices:
            if (pkg / file).stat().st_size == 0: raise ValueError(f'empty split package {file}')
        for row in records(tmp / TABLES[1]):
            if len(row) != 2 or row[0] not in keys or not isinstance(json.loads(row[1]), dict): raise ValueError('invalid split shader facts')
        for name in TABLES[2:]:
            if any(len(row) != 2 or not keys.issuperset(row) for row in records(tmp / name)):
                raise ValueError(f'invalid pair of shader keys in {name}')
        android_profile.gamedump.settle()
        for name in TABLES: os.replace(tmp / name, g.table(name))
        if g.get('graphics') == 'unknown': android_profile.replace_value(g, 'graphics', 'nvn')
        stamp = f'game\t{g.id}\ninputs\t{dmsh_chain.inputs(g)}\ncount\t{len(keys)}\n'
        if unreadable: stamp += f'unreadable\t{unreadable}\nreader\t{reader}\n'
        (tmp / marker.name).write_text(stamp, encoding='utf-8')
        android_profile.gamedump.settle()   # the tables are in place on storage before the marker says so
        os.replace(tmp / marker.name, marker)
    print(f'shaders: published {len(keys):,} shader keys for {g.id}', flush=True)
    if keys: g.table(FOUND).touch()


def has_rows(table):
    return table.is_file() and next(itertools.islice(records(table), 1, None), None) is not None


def empty_scan(g, had, reasons):
    """Stops unless a search that found no shader read the whole game: a file that failed to read, a damaged dump or a reader that broke is no container without a reader"""
    none = f'no supported NVN shaders found for {g.id} (detected graphics {g.get("graphics")})'
    if had: raise ValueError(f'{none}, but an earlier search of this version found some: its result stays')
    if failed := [r for r in reasons if '[Errno ' in r or 'OSError' in r]: raise ValueError(f'{none}, and {len(failed)} file(s) could not be read, first: {failed[0]}')
    roots, mains = scan_paths()
    if bad := damaged_file(roots + mains): raise ValueError(damage_text(bad))
    census(roots)


def census(roots, top=12):
    """The kinds of file a scan that found no shader went through, by bytes: extension, first four bytes, count. An unknown container is then named in the player's log"""
    import nup, romfs
    saved, heads = romfs.saved_heads() or (None, {})   # the survey already read this package
    def headers(root):
        if root == saved:
            for name, (size, head) in heads.items(): yield name, bytes.fromhex(head[:8]), size
            return
        with nup.held():
            for folder, _, names in romfs.walk(root):
                for name in names:
                    with romfs.open(os.path.join(folder, name), 'rb', buffering=4) as f:
                        yield name, f.read(4), f.seek(0, 2)
    kinds = collections.defaultdict(lambda: [0, 0])
    for root in roots:
        for name, head, size in headers(root):
            kind = kinds[os.path.splitext(name)[1], head]
            kind[0] += size; kind[1] += 1
    for (ext, head), (size, count) in sorted(kinds.items(), key=lambda k: -k[1][0])[:top]:
        print(f'no shaders: {count:,} {ext or "(no extension)"} files from {head.hex()} {head!r}, {size / 1e6:,.1f} MB', flush=True)


def main():
    global reading
    reading = False
    g = game.load()
    if android_profile.damaged(g.dir):   # a sudden restart since the survey: the rewrite step makes it again
        print(f'[RED] {g.id}: the survey is damaged; run the rewrite step again', file=sys.stderr, flush=True)
        raise SystemExit(4)
    if g.get('provisional', '') != '1' or g.dir.parent not in [p.resolve() for p in game.extra_dirs()]:
        raise ValueError('shader discovery requires a private provisional game profile')
    marker = g.table('split.tsv')
    old = marker.read_bytes() if marker.is_file() else None
    # shaders of an earlier search of this build: its list, its note (a new survey empties the list) or the pack's library (PackService)
    had = has_rows(g.table(TABLES[0])) or g.table(FOUND).is_file() or os.environ.get('DM_SPLIT_HAD') == '1'
    marker.unlink(missing_ok=True)
    from romfs import Path as DumpPath
    exe = DumpPath(sys.argv[2]).parent
    observed = android_profile.module_headers(exe)
    if g.get('split_index', ''):
        import hashlib, split_source
        index, = Path(exe.parent).glob('*.json')
        if (b'split-v1:' + hashlib.sha256(index.read_bytes()).digest()).hex() != g.get('split_index'):
            raise ValueError('split index changed since survey')
        app, _, _ = split_source.validate(index, Path(sys.argv[1]).parent, None, print)
    else:
        app = android_profile.gamedump.program_id(exe / 'main.npdm')
    if (app != g.title_id or
            g.values('source_build') != [[f'{m}={i}'] for m, i in observed.items()]):
        raise ValueError('the selected ExeFS changed after the profile survey; prepare this build again')
    # Pack rechecks on resume. Catch an obsolete survey here before scanning and translating the whole game.
    if g.get('survey_revision', '') != android_profile.generator_revision():
        print(f'[RED] {g.id}: survey tools changed; run the rewrite step again', file=sys.stderr, flush=True)
        raise SystemExit(4)
    api = g.get('graphics')
    if api == 'ambiguous': raise ValueError(f'{g.id} imports multiple guest graphics APIs; the required renderer is ambiguous')
    if api in ('vulkan', 'gl'): return publish_none(g, Path(sys.argv[3]), [Path(p) for p in sys.argv[4:8]])
    # A provisional profile has no independently known list of shaders. Always scan the whole dump.
    os.environ['DM_SPLIT_TARGETED'] = '0'
    os.environ['DM_SPLIT_SELECTED'] = '0'
    work = os.environ.get('NX_PACK_WORK')
    if work and (Path(work) / 'android-nro.key').is_file():
        os.environ['DM_NRO_DIR'] = str(Path(work) / 'android-nro')
    import shader_split
    reasons = []
    def say(*a, **k):   # the split names what it could not read in its log alone
        if a and str(a[0]).startswith('unreadable: '): reasons.append(str(a[0])[12:])
        print(*a, **k)
    shader_split.print = say
    reading = True
    unreadable = shader_split.main(require_complete=True)
    reading = False
    if unreadable:
        parts = 'file or part' if unreadable == 1 else 'files or parts'
        print(f'[RED] The split left out {unreadable} unreadable {parts}. Publishing the shaders it found.', flush=True)
    if not has_rows(Path(sys.argv[4])):
        try: empty_scan(g, had, reasons)
        except (Exception, SystemExit):
            if old is not None and has_rows(g.table(TABLES[0])): marker.write_bytes(old)   # the earlier search stands
            raise
    publish(g, Path(sys.argv[3]), [Path(p) for p in sys.argv[4:8]], unreadable)


DAMAGED = 'The .nup is damaged'   # PrepareText.toolStopped matches it (nup.py's refused zstd extent says it too)


def damaged_file(paths):
    """'<file>.nup:<path>' of the first file under the .nup paths the split read whose content does not match its SHA-256 in the TOC (nup.Nup.verify), largest
    first, or None. A copy that did not finish (zero runs in the middle: Pokémon Legends: Z-A's update data.trpfs, Yoshi and the Mysterious Book's
    PJ045-Sage.ucas) stops the split with whatever reads the gap first (a pack with no files, the game's decoder aborting), while a game played from it runs
    until it reaches the gap. Reads every file once: only after a stop (about 90 s for Yoshi's 21 GB on the Thor)"""
    import nup
    for p in paths:
        parts = nup.split(p)
        if not parts or not parts[0].endswith('.nup'): continue   # a folder dump has no checksums
        dump, rest = parts
        n, files = nup.open_nup(dump), []
        todo = [(rest, n.node(rest))]
        while todo:
            name, k = todo.pop()
            if n.is_dir(k): todo += [(f'{name}/{c}', kid) for c, kid in n.children(k)]
            else: files.append((n.file_size(k), name, k))
        shown = 0
        for _, name, k in sorted(files, key=lambda f: -f[0]):
            if time.monotonic() - shown >= 1:   # (a game can have 200,000 files)
                print(f'stage: checking the dump for damage ({name.rsplit("/", 1)[-1]})', flush=True); shown = time.monotonic()
            try: ok = n.verify(k)
            except nup.Error: ok = False   # a zstd extent that does not decode
            if not ok: return f'{os.path.basename(dump)}:{name}'
    return None


def scan_paths():
    """All the RomFS roots and programs the split reads, including add-ons and paired programs."""
    import nup, shader_split
    roots = shader_split.path_list(sys.argv[1])
    roots += shader_split.path_list(sys.argv[8]) if len(sys.argv) > 8 and sys.argv[8] else shader_split.dump_addons(os.environ.get('DM_SPLIT_DUMP'))
    roots = [nup.default_romfs(r) for r in roots]
    mains = shader_split.path_list(sys.argv[2])
    return [*roots, *shader_split.program_romfs(roots, mains)], mains


def damage_text(bad):
    return (f'{DAMAGED}: {bad} does not match its SHA-256 (part of it is missing or changed since the .nup was made). Copy it again from the '
            'computer that made it (check it there with `nup verify`), or make it again')


def stopped(why):
    """The split stopped while reading the dump with why (a [RED] line): when a file of the dump fails its checksum, that is the reason the card shows; the
    stop's own line stays in the log above it"""
    import errno
    if not reading or 'MemoryError' in why or f'[Errno {errno.ENOSPC}]' in why or DAMAGED in why: sys.exit(why)
    print(why if why.startswith('[RED] ') else '[RED] ' + why, file=sys.stderr, flush=True)
    try:
        roots, mains = scan_paths()
        bad = damaged_file(roots + mains)
    except (Exception, SystemExit) as e:   # the stop's own line stays the reason
        print(f'dump check: not finished ({type(e).__name__}: {str(e)!r})', flush=True); sys.exit(1)
    if not bad:
        print('dump check: no SHA-256 mismatch in the .nup files checked', flush=True)
        sys.exit(1)
    sys.exit('[RED] ' + damage_text(bad))


reading = False   # set while shader_split reads the dump: a stop before (the profile checks) or after (publish) is no reason to check it


if __name__ == '__main__':
    try: main()
    except (OSError, ValueError) as e: stopped(f'[RED] {e}')
    except SystemExit as e:   # archive_fields.red and DecoderServiceError: a [RED] line as the code; a number is a deliberate exit
        if not isinstance(e.code, str): raise
        stopped(e.code)
    except Exception as e:   # struct.error, IndexError ... from reading bytes that are not what they should be
        import traceback
        traceback.print_exc()
        stopped(f'[RED] {type(e).__name__}: {e}')
