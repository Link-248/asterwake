"""Discover a provisional profile in the app's private, build-specific DM_GAMES_DIR."""
import functools
import hashlib
import os
import re
import shutil
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
import dmsh_chain
import game
import nacp
import gamedump
import profile_guess as pg
import versions


class StaleSurvey(ValueError):
    """The dump matches this profile, but the installed survey tools must regenerate it, or there is none (any more)."""


def damaged(directory):
    """Whether a table of a surveyed profile is not text: after a sudden restart of the phone a file can have its length and hold only zero bytes, or be empty (game.tsv never is)"""
    p = directory / 'game.tsv'
    return p.is_file() and (p.stat().st_size == 0 or any(b'\0' in f.read_bytes() for f in directory.glob('*.tsv')))


def module_headers(exe):
    ids = {}
    for p in sorted(exe.iterdir()):
        if not p.is_file(): continue
        named = re.fullmatch(r'rtld|main|sdk|subsdk[0-9]', p.name)
        with p.open('rb') as f: header = f.read(0x100)
        if header[:4] != b'NSO0':
            if named: raise ValueError(f'{p}: expected NSO0')
            continue
        if not named: raise ValueError(f'{p}: unsupported ExeFS module name')
        if len(header) != 0x100: raise ValueError(f'{p}: truncated NSO header')
        ids[p.name] = header[0x40:0x50].hex()
    if 'main' not in ids: raise ValueError(f'{exe}: missing main NSO')
    return ids


def renderer(facts, nro_imports):
    """Only game and registered NRO imports identify graphics. Unloaded GPU driver exports are unrelated. A game that imports NVN and Vulkan (an engine built for both) counts as
    NVN: its files are searched for NVN shaders, a search that finds none is no error, and the host answers both interfaces, whichever the game calls (vka_guestvk.c)"""
    main = facts['mods']['main']['imports']
    nvn = 'nvnBootstrapLoader' in main or 'nvnBootstrapLoader' in nro_imports
    vk = any(s in main or s in nro_imports for s in pg.VK_DRAWS)
    gl = 'eglCreateWindowSurface' in main and facts['gl_names']
    if nvn: return 'nvn'
    if vk: return 'vulkan'
    if gl: return 'gl'
    return 'unknown'


def identity(app, version, ids, npdm_header):
    h = hashlib.sha256()
    for item in (f'{app:016X}', str(version), npdm_header.hex(), *[f'{m}={i}' for m, i in sorted(ids.items())]):
        h.update(item.encode() + b'\0')
    return h.hexdigest()


SHADER_KEY_SKIP = '0x770+0x78'   # generic_profile.c accepts this range only


@functools.cache
def generator_revision():
    """The survey's version and the hooks of the host installed with this app"""
    return versions.SURVEY + '-' + hashlib.sha256('\n'.join(sorted(pg.host_hooks())).encode()).hexdigest()[:12]


def outdated(g, revision=None):
    """Whether the survey tools must make profile g again: made by others, or by those that refused a game with two graphics interfaces ('ambiguous')"""
    return g.get('survey_revision', '') != (revision or generator_revision()) or g.get('graphics', '') == 'ambiguous'


SPLIT_ROWS = ('survey_key', 'split_index', 'source_build', 'build', 'modules')   # what the shader split reads of the survey, besides the nvn_* and shader_* rows and the graphics


def keeps_split(old, new):
    """Whether the shader split published for the survey old is also the one of new, a survey of the same dump by other survey tools: the rows the split and its library are made from are the same"""
    def rows(g): return [(k, v) for k, v in g.rows if k in SPLIT_ROWS or k.startswith(('nvn_', 'shader_'))]
    was, now = old.get('graphics'), new.get('graphics')
    return old.table('split.tsv').is_file() and rows(old) == rows(new) and (was == now or (was, now) == ('nvn', 'unknown'))   # (split_android.py publish: NVN shaders found)


def kept_split(path, staged, kept):
    """staged, the new survey of a build whose old one in path is damaged, with the shader split published there when that is whole: its marker holds the digest of its tables and of
    the survey rows its library was made from, so a match is proof. Else staged as it is, and the game is split again"""
    try: stamp = dict(line.split('\t', 1) for line in (path / 'split.tsv').read_text(encoding='utf-8').splitlines())
    except (OSError, ValueError): return staged
    shutil.copytree(path, kept, ignore=shutil.ignore_patterns('game.tsv'))
    shutil.copyfile(staged / 'game.tsv', kept / 'game.tsv')
    g = game.Game(kept)
    for old_keys in (False, True):   # a pack from before shader_key_skip has no such row
        if old_keys:
            text = (kept / 'game.tsv').read_text(encoding='utf-8')
            (kept / 'game.tsv').write_text(''.join(line for line in text.splitlines(True) if not line.startswith('shader_key_skip\t')), encoding='utf-8')
            g = game.Game(kept)
        if not damaged(kept) and stamp.get('game') == g.id and stamp.get('inputs') == dmsh_chain.inputs(g):
            if g.get('graphics') == 'unknown' and stamp.get('count', '0') != '0': replace_value(g, 'graphics', 'nvn')   # (as split_android.py publish)
            print(f'{path.name}: the shader split of the damaged survey is whole and stays', flush=True)
            return kept
    return staged


def discover(root, app, version, exe, romfs, control_roots, nros, *, can_create, split_index=None):
    if app >> 48 not in (0x0100, 0x0400): raise ValueError(f'{app:016X}: automatic preparation requires a Switch or Switch 2 program ID')
    npdm = exe / 'main.npdm'
    if split_index is not None:
        # A validated split NRO has no META. Bind this survey to its index and use
        # the generic host's 32 MiB system resource default (hle_svc.c).
        header = b'split-v1:' + hashlib.sha256(split_index.read_bytes()).digest()
        sysres = 32 << 20
        print('split survey: ID and version from index, no NPDM, using host memory defaults', flush=True)
    else:
        if gamedump.program_id(npdm) != app: raise ValueError(f'{npdm}: program ID differs from the selected title')
        with npdm.open('rb') as f: header = f.read(0x80)
        sysres = struct.unpack_from('<I', header, 0x14)[0]
        if sysres & 0xfff: raise ValueError(f'{npdm}: system resource size {sysres:#x} is not page aligned')
    ids = module_headers(exe)
    control = next((d / 'control/control.nacp' for d in control_roots if (d / 'control/control.nacp').is_file()), None)
    name = (nacp.name(control) if control else '') or f'{app:016X}'
    display = (nacp.version(control) if control else '') or '?'
    key = identity(app, version, ids, header)
    path = root / f'{app:016X}'

    def verified(directory):
        g = game.Game(directory)
        if g.get('provisional', '') != '1' or g.get('survey_key', '') != key:
            raise ValueError(f'{path}: profile belongs to different dump metadata; prepare this version in its own build directory')
        mods = g.words('modules')
        if (g.title_id != app or int(g.get('program_id'), 16) != app or not mods or mods[0] != 'main' or
                sorted(set(mods), key=pg.load_order) != mods or 'rtld' in mods):
            raise ValueError(f'{path}: invalid provisional profile identity or module order')
        expected = {m: ids[m] for m in mods if m in ids}
        builds = g.builds()
        if (len(expected) != len(mods) or set(builds) != {f'v{version}'} or
                {m: i for m, i in builds[f'v{version}'].items() if m != 'display'} != expected or
                g.values('source_build') != [[f'{m}={i}'] for m, i in ids.items()]):
            raise ValueError(f'{path}: provisional build differs from the selected dump')
        reserve, alias, stack, pool = (g.int(k) for k in ('mem_reserve', 'mem_alias', 'mem_stack', 'app_pool'))
        if (g.int('sys_resource') != sysres or min(alias, stack, pool) <= 0 or reserve > 128 << 30 or
                (reserve | alias | stack) & 0x3fff or reserve <= (256 << 20) + alias + stack):
            raise ValueError(f'{path}: invalid provisional memory layout')
        return g

    version_key = generator_revision()
    lost = path.exists() and damaged(path)
    if lost: print(f'[RED] {path.name}: the survey kept for this build is damaged (a sudden restart of the device?): surveyed again', flush=True)
    if path.exists() and not lost:
        existing = verified(path)
        if not outdated(existing, version_key): return existing
        if not can_create: raise StaleSurvey(f'{path}: survey tools changed; run the rewrite step again')
    elif not can_create: raise StaleSurvey(f'{path}: missing provisional profile; run the rewrite step again')
    facts = pg.facts_of(exe, romfs, (sysres, app))
    nro_imports = set()
    for p in nros.values():
        nro_imports.update(s for s, defined, _ in pg.nso_syms.dynsyms(pg.nso(p)[0]) if not defined)
    keys = pg.guess(facts, nro_imports=nro_imports)
    # An AArch64 39-bit program (META address-space type 3) with VA memory can reserve
    # sparse regions anywhere in Horizon's 64 GiB alias. Android reserves PROT_NONE
    # and commits pages on guest requests.
    if (split_index is not None or ((header[0xc] >> 1) & 7) == 3) and facts['sysres']:
        alias = 64 << 30
        pool = int(keys['app_pool'][0], 0)
        stack = int(keys['mem_stack'][0], 0)
        keys['mem_alias'] = (hex(alias), '39-bit guest address space with NPDM virtual memory: 64 GiB alias region')
        keys['mem_reserve'] = (hex((256 << 20) + alias + stack + pool), 'module region, alias, stacks and room for the application heap')
    if split_index is not None:
        keys['sys_resource'] = (hex(sysres), 'generic host default for split input without NPDM')
        keys['mem_alias'] = (hex(alias), 'generic 39-bit address space for split input')
    api = renderer(facts, nro_imports)
    # GLSLC's compile information does not change what the GPU runs, but engines share one control section among shaders that differ only there
    # (docs/reference/shaders.md). A pack surveyed before this keeps its keys, so its prepared shaders stay valid.
    key_skip = [f'shader_key_skip\t{SHADER_KEY_SKIP}'] if lost or not path.exists() or game.Game(path).get('shader_key_skip', '') else []
    root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=root, prefix='.survey-') as temp:
        staged = Path(temp) / path.name
        staged.mkdir()
        pg.write_provisional(staged, app, dict(F=facts, survey='Android', name=name, version=f'v{version}', display=display), keys,
                             ['provisional\t1', *key_skip, *(['split_index\t' + header.hex()] if split_index is not None else []), f'survey_key\t{key}', f'survey_revision\t{version_key}', f'graphics\t{api}', f'graphics_imports\t{api}', *[f'source_build\t{m}={i}' for m, i in ids.items()]])
        verified(staged)
        if lost: staged = kept_split(path, staged, Path(temp) / 'kept' / path.name)
        gamedump.settle()
        if lost: shutil.rmtree(path)
        # A concurrent prepare of this build can win the rename. Only a complete directory is ever visible.
        try: staged.rename(path)
        except OSError:
            if not path.is_dir(): raise
            existing = verified(path)
            if outdated(existing, version_key):
                # An APK update re-surveys this build. Invalidate the split first. If interrupted,
                # the previous revision in game.tsv will cause another survey on the next rewrite.
                # A split of the same rows stays: the tools' own source is in the revision, and a changed comment there made every game split and translate again (Dev 790).
                new = game.Game(staged)
                if keeps_split(existing, new):
                    if new.get('graphics') != existing.get('graphics'): replace_value(new, 'graphics', existing.get('graphics'))
                    print(f'{path.name}: surveyed again by newer tools with the same result for its shaders: the shader split stays', flush=True)
                else:
                    existing.table('split.tsv').unlink(missing_ok=True)
                    existing.table('pso_pairs.tsv').unlink(missing_ok=True)
                    for n in pg.EMPTY_TABLES: os.replace(staged / n, existing.table(n))
                os.replace(staged / 'game.tsv', existing.table('game.tsv'))
    return verified(path)


def refine_memory(g, out):
    used = pg.mem_used(out, g.words('modules')) or 64 * pg.MiB
    if used >= g.int('app_pool'): raise ValueError('rewritten modules exceed the guest application memory pool')
    if g.get('mem_used', '') == hex(used): return
    replace_value(g, 'mem_used', hex(used))


def replace_value(g, key, value):
    p = g.table('game.tsv')
    lines = [line for line in p.read_text(encoding='utf-8').splitlines() if not line.startswith(key + '\t')]
    with tempfile.NamedTemporaryFile(mode='w', dir=g.dir, encoding='utf-8', delete=False) as f:
        f.write('\n'.join(lines + [f'{key}\t{value}']) + '\n'); f.flush(); os.fsync(f.fileno())
    os.replace(f.name, p)
