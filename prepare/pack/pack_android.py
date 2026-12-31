#!/usr/bin/env python3
# A pack for the Android launcher (app) from a dumped game folder (the layout prepare/formats/gamedump.py reads: base/, updates/<version>/, dlc/).
# The pack holds what the host needs beside the game files and nothing the phone can read from the game folder itself:
#   <module>.patched.bin, <module>.fixups.tsv, <module>.gates.tsv and the rewriter's other tables, for every module of the profile, rewritten with patch_nso.py --target android
#   game.tsv     the curated profile, or the private per-build profile read by the generic Android host
#   pack.tsv     what the launcher reads: title ID, version, build IDs, and the RomFS and DLC folders relative to the game folder; the shader library's path in the pack
#   shaders/v-<DM_SHADERS_VERSION>/dmsh_vk.lib, inputs.tsv   the game's shaders as SPIR-V for the Vulkan replay (prepare/shaders/vk_android_build.py; platform/android/SHADERS.md), the library
#                of this source tree's version: an up-to-date one in the shader cache is copied, else it is built from the Switch shader package
#   nro.tsv, nro<i>.patched.bin and the rest   the NROs the game loads at run time with nn::ro (prepare/formats/nro_collect.py: by the SHA-256s its NRRs list, from the RomFS or packed in
#                a boot stub's main), collected into <work>/android-nro/ and rewritten like the modules; the host maps what nro.tsv lists (loader.c preload_nros). Not in pack.tsv's
#                modules row: the launcher checks those against the dump's own files, and an NRO is not one
#   rewrite_<module>.log
#   scene_res/<preset>/<RomFS path>, scene_res.tsv   for a profile with scene_scale_palette rows: the game's dynamic resolution palette rewritten, one RomFS overlay folder per
#                scene_scale row and per res_preset row with a floor or fixed scene (prepare/survey/scene_res.py), which the launcher's Resolution passes as DM_ROMFS_OVERLAY; made from the dump's own RomFS
#   cheats/<build>.txt   the profile's Atmosphère-format cheat files (game.tsv cheats rows; place_cheats), for the launcher's Game settings › Cheats; not in the rewrite key
# The RomFS is not in the pack (the app gives the host <game folder>/<romfs> as DM_ROMFS) and neither is anything else of the dump but the rewritten code.
# The game may be a NUP file instead of a folder (platform/android/NUP.md): its packages are read in place (gamedump.scan, prepare/formats/nup.py), the modules and the RomFS are
# named `<name>.nup:update/<version>/...` (or `:base/...`), the DLC `<name>.nup:addon/<title ID>/romfs`, and pack.tsv's paths are relative to the folder holding the file.
# Writes <game folder>/../<title ID>-work/android-pack/ unless --out names another folder. A repeat run keeps modules whose inputs are unchanged.
# Needs Python with Capstone 5 and lz4 (pyproject.toml, dependency group android-pack). Packs are for the user's own phone: never commit or share one.
# The shader library: <work>/android-shaders/lib/v-<V>/ is reused when its inputs.tsv names this game and its profile's current inputs (a full build writes it last);
# otherwise it is built there from <work>/android-shaders/pkg (shader_split.py's output) by vk_android_build.py, which needs Python 3.14 (or
# backports.zstd), the .NET 10 runtime and spirv-val: --shader-python names that Python (default: the first of python3.14 / python3 on PATH that has zstd). About 10 minutes
# on DKB with -J 12. Without a package (the default folder or --shader-pkg) the dump is split into it first (split_shaders), and the split must hold every shader of the
# profile's shader_map.tsv; vk_android_build.py reads each shader from the package by its key, so a package of another split (base, update and DLC RomFS together) builds the
# same library and one that lacks a shader stops the build. --no-shaders leaves them out.
# For an unlisted Switch 2 title, the launcher sets DM_GAMES_DIR to a private build-specific directory. The rewrite step discovers its profile from its own files.
# The full split (split_android.py) installs verified shader tables there before translation and the final pack.
# --in-process (the phone's packer: an app may not start programs, and its process must not fork): the rewriter runs in this Python, one module after the other
# (runpy, with native scan threads), and the shader library is not built here (it must be current in the cache, or --no-shaders).
# Each module is rewritten into <out>/.rewrite-<module>/, its <module>.android.key last. The pack keeps its earlier code, whole and playable, until every module is complete;
# then all of them go in together (swap_in), while no game runs. A stopped run keeps its complete modules for the next one. A module without its key in the pack is
# unfinished: the launcher refuses it, the next run finishes it. Libraries of other versions in the pack's shaders/ are kept.
# --no-shaders makes a pack without a library, a valid one (no pack.tsv shaders row); --optional-shaders takes a current library from the cache when there is one and packs without
# otherwise. --code-only rewrites the modules and stops (pack.tsv, game.tsv and the shaders untouched); --keep-code packs without rewriting (the phone's two steps).
# Usage: pack_android.py <game folder | .nup file> [--version N] [--out DIR] [-j N] [--shader-cache DIR] [--shader-pkg DIR] [--shader-python PY] [-J N] [--no-shaders | --optional-shaders] [--code-only | --keep-code] [--in-process]   (exit 1 on error)
import argparse, hashlib, os, re, runpy, shutil, signal, struct, subprocess, sys, tempfile, time
from pathlib import Path
REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
import gamedump
import game
import dmsh_chain
from dlss_use import uses_dlss
import versions
import version_extras
import arm32_module

FORMAT = 1   # pack.tsv format; the launcher refuses another


class Error(Exception): pass


class StaleCode(Error):
    exit_code = 3   # --keep-code found an incomplete module or a mismatched rewrite key


class StaleSplit(StaleCode):
    exit_code = 4   # split volumes: the library is not known to be theirs; the app runs the split and the translation again (PackPolicy.STALE_SURVEY)


WINDOWS = os.name == 'nt'


def write_lf(path, text):   # a text file with '\n' line ends in UTF-8 on every system (Windows' text mode writes CR LF in its ANSI code page): the launcher reads these bytes
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text); f.flush(); os.fsync(f.fileno())   # on storage before a rename makes it the current one (gamedump.settle)


_stage_at = [0.0]


def stage(text, every=0.0):
    """'stage: <text>': what this step is doing now, which Prepare's card shows after the step's name (PackService, Job.stepNote). every: at most once in that many
    seconds (a count inside a long phase); 0: always (a new phase)"""
    now = time.monotonic()
    if every and now - _stage_at[0] < every: return
    _stage_at[0] = now
    print(f'stage: {text}', flush=True)


class _CopyPace:
    """Match the launcher's Pace.java for library copies and comparisons. A burst of file cache
    activity can get the Android packer killed even when its own resident memory is small."""
    WINDOW = 64 << 20

    def __init__(self):
        self.left = self.WINDOW
        self.start = time.monotonic()

    def did(self, n):
        if sys.platform != 'android': return
        self.left -= n
        if self.left > 0: return
        pause = min(.2, .4 - (time.monotonic() - self.start))
        if pause > 0: time.sleep(pause)
        self.left = self.WINDOW
        self.start = time.monotonic()


def copy_counted(src, dst, what):
    """shutil.copy2 (its metadata best effort) in 8 MiB pieces with 'stage: <what>: <n> of <m> MB' at most twice a second: the shader library (700 MB for Ocarina of Time) to shared storage"""
    total = os.path.getsize(src); done = 0
    stage(f'{what}: 0 of {total >> 20:,} MB')
    with open(src, 'rb') as i, open(dst, 'wb') as o:
        pace = _CopyPace()
        while b := i.read(8 << 20):
            o.write(b); done += len(b)
            pace.did(len(b))
            stage(f'{what}: {done >> 20:,} of {total >> 20:,} MB', 0.5)
    keep_times(src, dst)


def keep_times(src, dst):
    """The modification time and mode of src on dst, best effort: exFAT/FAT storage that Android shows through its FUSE layer (/mnt/media_rw: an SD card, a USB drive) refuses
    chmod and utime with EPERM, and shutil.copystat / copy2 then fail a finished copy (issue #360). The data is what counts; callers compare contents"""
    try: shutil.copystat(src, dst)
    except OSError: pass


def copy_file(src, dst):
    """shutil.copy2 that keeps going when the storage refuses the metadata (keep_times)"""
    shutil.copyfile(src, dst); keep_times(src, dst)


def same_copy(src, dst):
    """Check file contents without relying on timestamps, which exFAT may discard."""
    try:
        n = os.path.getsize(src)
        if src == dst: return True   # a code-only Prepare adopts the pack's own shader library
        if os.path.getsize(dst) != n: return False
        # Rebuilding a shader can change only a few words in a large library of the same size.
        with open(src, 'rb') as a, open(dst, 'rb') as b:
            pace = _CopyPace()
            while n:
                chunk = a.read(min(n, 256 << 10))
                if not chunk or chunk != b.read(len(chunk)): return False
                n -= len(chunk)
                pace.did(len(chunk))
            return not a.read(1) and not b.read(1)
    except OSError: return False


def child_env(**kw):
    """The environment of a tool this script starts: this one's and kw; on Windows also PYTHONUTF8=1, so a Python tool's text, its files and its output to the log or
    to this script's output, is UTF-8 there too (the ANSI code page has no '→' and stops the tool), and the environment's Library\\bin first on PATH (a conda
    environment keeps its programs there, spirv-val among them, and they are on PATH only when it is activated)"""
    if not WINDOWS: return dict(os.environ, **kw)
    env = dict(os.environ, PYTHONUTF8='1')
    lib = os.path.join(sys.prefix, 'Library', 'bin')
    if os.path.isdir(lib): env['PATH'] = lib + os.pathsep + env.get('PATH', '')
    return dict(env, **kw)


def windows_job():
    """Windows: this process and every process it starts from here on (the rewriter, the split, the shader build with its translator and spirv-val) in one job that
    the system ends as a whole when this process ends, however it ends. A GUI's stop is then Popen.terminate() on this process alone (TerminateProcess, which runs
    no finally: without the job its tools would go on). A pack stopped at any point is safe: each module is swapped in whole, its key last, and every other file goes
    in by rename. Best effort: where the job cannot be made, the tools are stopped as before (the finally of rewrite, subprocess.run on KeyboardInterrupt)"""
    import ctypes
    from ctypes import wintypes
    class Basic(ctypes.Structure):   # JOBOBJECT_BASIC_LIMIT_INFORMATION
        _fields_ = [('PerProcessUserTimeLimit', ctypes.c_int64), ('PerJobUserTimeLimit', ctypes.c_int64), ('LimitFlags', wintypes.DWORD), ('MinimumWorkingSetSize', ctypes.c_size_t),
                    ('MaximumWorkingSetSize', ctypes.c_size_t), ('ActiveProcessLimit', wintypes.DWORD), ('Affinity', ctypes.c_size_t), ('PriorityClass', wintypes.DWORD), ('SchedulingClass', wintypes.DWORD)]
    class Extended(ctypes.Structure):   # JOBOBJECT_EXTENDED_LIMIT_INFORMATION (its IO_COUNTERS as six 64-bit counts)
        _fields_ = [('Basic', Basic), ('Io', ctypes.c_uint64 * 6), ('ProcessMemoryLimit', ctypes.c_size_t), ('JobMemoryLimit', ctypes.c_size_t),
                    ('PeakProcessMemoryUsed', ctypes.c_size_t), ('PeakJobMemoryUsed', ctypes.c_size_t)]
    try:
        k = ctypes.WinDLL('kernel32', use_last_error=True)
        k.CreateJobObjectW.restype, k.CreateJobObjectW.argtypes = wintypes.HANDLE, [ctypes.c_void_p, wintypes.LPCWSTR]
        k.SetInformationJobObject.restype, k.SetInformationJobObject.argtypes = wintypes.BOOL, [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
        k.AssignProcessToJobObject.restype, k.AssignProcessToJobObject.argtypes = wintypes.BOOL, [wintypes.HANDLE, wintypes.HANDLE]
        k.GetCurrentProcess.restype = wintypes.HANDLE
        job = k.CreateJobObjectW(None, None)   # not inheritable: this process holds the only handle, which closes when it ends
        info = Extended(); info.Basic.LimitFlags = 0x2000   # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if not job or not k.SetInformationJobObject(job, 9, ctypes.byref(info), ctypes.sizeof(info)) or not k.AssignProcessToJobObject(job, k.GetCurrentProcess()):   # 9: JobObjectExtendedLimitInformation
            print(f'the tools this packer starts are not in a job (Windows error {ctypes.get_last_error()}): a stop by TerminateProcess leaves them running', flush=True)
            return None
        return job   # kept open for this process's life
    except (OSError, AttributeError) as e:
        print(f'the tools this packer starts are not in a job ({e})', flush=True)
        return None


# The rewrite key, <module>.android.key, says what a rewritten module was made from: DM_CODE_VERSION (versions.h), the module, the profile's patches.py (when there is one) and
# the rows of its game.tsv that the rewriter reads (build_rows). The rest of game.tsv is the host's (GPU timing, window size, ...): a change there keeps the code.
# RewriteKey.java makes the same key.
ROWS = 'game.tsv build rows'


def build_rows(b):
    """game.tsv's build and fps_decouple rows as patch_nso.py reads them (rows split at tabs, each cell stripped, first cell `build` or `fps_decouple`), one a line;
    bytes in, bytes out.
    A narrower strip and split than the rewriter's own: two tables that differ for it never come out the same here"""
    rows = []
    for row in b.split(b'\n'):
        c = [x.strip(b' \r\x0b\x0c') for x in row.split(b'\t')]
        if c[0] in (b'build', b'fps_decouple', b'provisional'): rows.append(b'\t'.join(c) + b'\n')
    return b''.join(rows)


def part(h, name, b): h.update(name.encode() + b'\0' + b)


def rewrite_key(src, g):
    """The key a module rewritten now carries"""
    h = hashlib.sha256(); part(h, 'code', versions.CODE.encode())
    for p in [src] + [p for p in (g.dir / 'patches.py',) if p.is_file()]:
        h.update(p.name.encode() + b'\0')
        with p.open('rb') as f:
            while data := f.read(1 << 20): h.update(data)
    part(h, ROWS, build_rows((g.dir / 'game.tsv').read_bytes()))
    return h.hexdigest() + ' target=android'


def require_current_code(srcs, out, g):
    for m, src in srcs.items():
        kf = out / f'{m}.android.key'
        if kf.is_file() and kf.read_text().strip() != rewrite_key(src, g): raise StaleCode(f'{m}: rewritten code differs from this dump or provisional profile; run the rewrite step again')


def nso_text_size(path):   # the module's code segment, decompressed (NSO header +0x18; an NRO's at +0x24): what the rewriter's time follows
    with path.open('rb') as f: b = f.read(0x28)
    if b[:4] == b'NSO0': return int.from_bytes(b[0x18:0x1C], 'little')
    return int.from_bytes(b[0x24:0x28], 'little') if b[0x10:0x14] == b'NRO0' else 0


# ---- NROs: the modules a game loads at run time (nn::ro) ----
NRO_TOOLS = ('prepare/formats/nro_collect.py', 'prepare/formats/boot_nro.py', 'prepare/formats/decomp.py', 'prepare/formats/sarc.py', 'prepare/formats/archive_fields.py', 'prepare/formats/nso.py', 'prepare/formats/nso_syms.py', 'prepare/formats/romfs.py', 'prepare/formats/smash_arc.py', 'prepare/formats/cra.py')


def rfs():   # prepare/formats/romfs.py: the os, open of plain folders and of paths inside a .nup package or a RomFS image
    import romfs
    return romfs


def nrr_files(romfs):   # [(path in the RomFS, bytes)] of its NRR files (*.nrr: Super Smash Bros. Ultimate keeps them in a folder named .nrr), as nro_collect.py reads them
    R = rfs(); out = []
    for dp, _, fs in R.os.walk(str(romfs)):
        for f in sorted(fs):
            if f.endswith('.nrr'):
                p = R.os.path.join(dp, f)
                with R.open(p, 'rb') as h: out.append((R.os.path.relpath(p, str(romfs)), h.read()))
    return out


def nro_key(exe, romfs, nrrs):
    """What the collection depends on: its tools, the NRRs, the ExeFS's modules (a boot stub's NRO: their headers, which hold the build ID, and sizes) and the RomFS's
    file list with sizes (where a registered NRO is found)"""
    R = rfs(); h = hashlib.sha256()
    for f in NRO_TOOLS: part(h, f, (REPO / f).read_bytes())
    for n, b in nrrs: part(h, n, b)
    for n in sorted(R.os.listdir(str(exe))):
        p = R.os.path.join(str(exe), n)
        if R.os.path.isfile(p):
            with R.open(p, 'rb') as f: part(h, n, f.read(0x100) + str(R.os.path.getsize(p)).encode())
    for dp, _, fs in R.os.walk(str(romfs)):
        for f in sorted(fs):
            p = R.os.path.join(dp, f); part(h, R.os.path.relpath(p, str(romfs)), str(R.os.path.getsize(p)).encode())
    return h.hexdigest()


def pack_nros(d):   # the NROs d/nro.tsv lists with files (a 'refused' row, an online SDK, has none)
    t = Path(d) / 'nro.tsv'
    if not t.exists(): return []
    if t.is_symlink() or not t.is_file(): raise Error(f'{t}: invalid NRO manifest')
    try: lines = t.read_text(encoding='utf-8').splitlines()
    except UnicodeError as e: raise Error(f'{t}: invalid NRO manifest') from e
    names = {}
    for line in lines:
        if not line or line.startswith('#'): continue
        row = line.split(None, 3)
        if (len(row) < 3 or not re.fullmatch(r'nro[0-9]{1,12}|refused', row[0]) or not re.fullmatch('[0-9A-Fa-f]{64}', row[1])
                or not re.fullmatch('[0-9]{1,10}', row[2]) or not 0 < int(row[2]) <= 0xffffffff or row[0] in names):
            raise Error(f'{t}: invalid NRO row')
        if row[0] != 'refused': names[row[0]] = None
    return list(names)


def collect_nros(exe, romfs, work, in_process=False):
    """The NROs the game registers: {name: collected .nro} in <work>/android-nro/ (prepare/formats/nro_collect.py, with the version's own ExeFS for a boot stub's NRO),
    {} without NRRs. Reused while nro_key is unchanged (Super Smash Bros. Ultimate's scan takes minutes). in_process: in this Python, without a pool (the phone).
    Written in place, its key file the marker (deleted first, written last, by a file's rename): a folder renamed under /storage/emulated goes through MediaProvider,
    which may refuse it with EPERM (BananaNative issues #1 and #296; app Outputs.java)"""
    work = Path(work); coll, kf = work / 'android-nro', work / 'android-nro.key'
    nrrs = nrr_files(romfs)
    if not nrrs:
        kf.unlink(missing_ok=True); shutil.rmtree(coll, ignore_errors=True); return {}
    key = nro_key(exe, romfs, nrrs)
    if collected_nros(work) is None or kf.read_text().strip() != key:
        work.mkdir(parents=True, exist_ok=True); kf.unlink(missing_ok=True)
        shutil.rmtree(work / 'android-nro.partial', ignore_errors=True)   # left by a version that renamed the folder into place
        if coll.exists(): shutil.rmtree(coll)
        coll.mkdir()
        stage(f'finding the NROs {len(nrrs)} NRR file{"s" if len(nrrs) != 1 else ""} register{"" if len(nrrs) != 1 else "s"}')
        args, log = [str(romfs), str(coll), '--exefs', str(exe), '--missing-ok'], work / 'nro_collect.log'
        if in_process: rc = run_in_process(REPO / 'prepare/formats/nro_collect.py', args, {'DM_NRO_COLLECT_J': '1'}, log)
        else:
            with open(log, 'w') as f: rc = subprocess.run([sys.executable, str(REPO / 'prepare/formats/nro_collect.py'), *args], env=child_env(), stdout=f, stderr=subprocess.STDOUT).returncode
        if rc:
            tail = log.read_text(errors='replace').splitlines()[-20:]
            raise Error(f'nro_collect.py exit code {rc} (full output: {log}):\n' + '\n'.join(tail))
        if (coll / 'unread.tsv').is_file(): key += ' unread'   # out of memory, or a file that failed to read: used now, and searched again the next time
        tmp = work / 'android-nro.key.tmp'; write_lf(tmp, key + '\n'); os.replace(tmp, kf)
    got = {n: coll / f'{n}.nro' for n in pack_nros(coll)}
    lost = coll / 'missing.tsv'
    if lost.is_file(): print(f'  [RED] {len(lost.read_text().splitlines())} registered NROs are in no file of the game (listed in {lost}); a load of one fails, as on a console without it', flush=True)
    print(f'  NROs: {len(got)} the game loads at run time' + (f' ({", ".join(got)})' if len(got) <= 8 else ''), flush=True)
    return got


def place_nros(coll, out):   # the collection's nro.tsv into the pack (after the NROs' rewrite), or none for a game without NROs
    t = Path(out) / 'nro.tsv'
    if coll is None or not (Path(coll) / 'nro.tsv').is_file(): t.unlink(missing_ok=True); return
    tmp = Path(out) / 'nro.tsv.partial'; shutil.copyfile(Path(coll) / 'nro.tsv', tmp); gamedump.settle(); os.replace(tmp, t)


def nro_hashes(d):
    t = Path(d) / 'nro.tsv'
    return {l.split('\t')[1] for l in t.read_text(encoding='utf-8').splitlines() if l and not l.startswith(('#', 'refused\t'))} if t.is_file() else set()


def keep_nros(coll, out):   # a search that could not read everything never takes a module from a pack that has it: the game would stop where it loads that one
    if not (Path(coll) / 'unread.tsv').is_file(): return
    miss = Path(coll) / 'missing.tsv'; missing = {l.split('\t')[0] for l in miss.read_text(encoding='utf-8').splitlines()} if miss.is_file() else set()
    lost = (nro_hashes(out) - nro_hashes(coll)) & missing   # (one the game's new version no longer registers is gone, not lost)
    if lost: raise Error(f'{len(lost)} module(s) the game loads while it runs were not found again: the memory ran out, or a file of the game could not be read ({Path(coll) / "unread.tsv"}). The prepared game stays as it was; prepare it again')


def unfinished(out, modules):
    gaps = []
    for m in modules:
        missing = [f for f in (f'{m}.patched.bin', f'{m}.android.key') if not (out / f).is_file()]
        why = ' and '.join(missing) + ' missing' if missing else module_problem(out, m)
        if why: gaps.append(f'{m} ({why})')
    return gaps


def unfinished_nros(out):
    return unfinished(Path(out), pack_nros(out))


def nso_build_id(path):   # the module's build ID (NSO header +0x40), as the profile's build rows name it
    with path.open('rb') as f: b = f.read(0x60)
    if len(b) < 0x50 or b[:4] != b'NSO0': raise Error(f'{path}: not an NSO')
    return b[0x40:0x50].hex()


def unregistered(g, ids):
    """{module: the profile's builds of it} for each module of ids (module → NSO build ID) whose build no build row names; a module no row names is not listed.
    Every row counts (one row a version: an update's and the base's), not only the last"""
    known = {}
    for v in g.builds().values():
        for m, i in v.items():
            if m != 'display': known.setdefault(m, set()).add(i)
    return {m: sorted(known[m]) for m, i in ids.items() if known.get(m) and i not in known[m]}


def place_prewarm(g, out, version, ids):
    """Carry observed pipelines only for the registered version and exact complete module set."""
    published = REPO / 'titles' / g.id
    folder = g.dir / 'prewarm'
    if not folder.is_dir():
        folder = published / 'prewarm'
    src = folder / f'v{version}-{ids.get("main", "")}.keys'
    dst = out / 'vk_prewarm.keys'
    if src.is_file() and ids.get('main'):
        # The APK also carries this compact manifest for starters without a compiled-in profile.
        manifest = folder if (folder / 'game.tsv').is_file() else folder.parent
        author = game.Game(manifest)
        row = author.builds().get(f'v{version}', {})
        expected = {module: build for module, build in row.items() if module != 'display'}
        compatible = author.title_id == g.title_id and expected == ids
    else:
        compatible = False
    if not compatible:
        dst.unlink(missing_ok=True)  # a previous pack at this path may have had a seed
        return
    tmp = dst.with_suffix('.keys.partial')
    shutil.copyfile(src, tmp)
    os.replace(tmp, dst)


def dump_modules(g, exe):
    """The profile's modules that a dump loads. All of them, unless the profile registers builds with different module sets (Mario Kart World: 1.8.0 has a subsdk1 that 1.0.0 lacks):
    then the modules of the build row the dump matches (the modules that row names are all there, with its build IDs, and the others are not)"""
    mods = g.words('modules'); have = [m for m in mods if (exe / m).is_file()]
    if len(have) == len(mods): return mods
    for row in g.builds().values():
        want = [m for m in mods if m in row]
        if want and want == have and all(nso_build_id(exe / m) == row[m] for m in want): return have
    # No row has this set of modules (a build the profile does not register, e.g. Mario Kart World 1.0.0, whose row was dropped): "Try anyway" takes the
    # modules the dump has, when main is among them; build-gated cuts do not apply (the caller flags it in red). Without main the caller names what is missing.
    return have if 'main' in have else mods


def optional_keys(g):
    """The keys of the profile's shader_map.tsv that only some of its registered builds have (shader_optional.tsv): a dump may lack them"""
    f = g.dir / 'shader_optional.tsv'
    return {l.split('\t')[0] for l in f.read_text().splitlines() if l and not l.startswith('#')} if f.is_file() else set()


# A profile whose shader tables are the union of several versions of the game (game.tsv shader_versions, titles/README.md), packed from a dump of one of them.
# The map's rows say which shaders only another version has.
# shader_split.py prefixes the source of a shader that first appears in a later version with that version (/v1507328/Common/..., main@v1507328; the first
# version's rows carry none), so a dump of one listed version may lack exactly the rows tagged with the other listed versions, and they join the keys the dump
# may lack. Mario Kart 8 Deluxe's map is the union of 4.0.0 and 4.0.1: 135 of its 29,785 rows are tagged /v1507328/, and a dump of 4.0.0 alone was refused as
# "another version or incomplete" for exactly those 135. What the tags cannot say: which untagged rows a later version dropped. A dump of a later version that
# lacks those is refused as before, unless shader_optional.tsv names them. The phone's twin: ShaderLibs.otherVersionKeys
def shader_versions(g):
    """The versions the profile's shader tables are the union of (game.tsv shader_versions: 'v0', 'v327680'), [] when it names none"""
    try: return [v for v in g.words('shader_versions') if v[:1] == 'v' and v[1:].isdigit()]
    except Exception: return []


def other_versions(g, ver):
    """The listed versions other than the dump's (ver: a number), when the dump's version is listed; else [] (a single-version profile, a version the tables were not made from)"""
    listed = shader_versions(g)
    return [v for v in listed if v != f'v{ver}'] if ver is not None and f'v{ver}' in listed else []


def other_version_keys(g, ver):
    """The keys of the profile's shader_map.tsv whose source is tagged with a listed version other than the dump's: shaders only those versions have"""
    others, keys, f = other_versions(g, ver), set(), g.dir / 'shader_map.tsv'
    if not others or not f.is_file(): return keys
    tagged = lambda s: any(s.startswith(f'/{v}/') or (i := s.find(f'@{v}')) >= 0 and not s[i + len(v) + 1:i + len(v) + 2].isdigit() for v in others)
    with open(f, encoding='utf-8') as h:
        for c in (l.rstrip('\n').split('\t') for l in h):
            if len(c) > 4 and c[0].endswith('.bin') and tagged(c[4]): keys.add(c[3])
    return keys


def may_lack(g, ver=None):
    """The keys a dump of version ver may lack: shader_optional.tsv's, and the other listed versions' own (other_version_keys)"""
    return optional_keys(g) | other_version_keys(g, ver)


def absent_optional(g, pkg, ver=None):   # ver: the dump's version (may_lack)
    """The keys a split's <package>/_absent.tsv lists (split_shaders), when every one may be lacking (shader_optional.tsv, or another listed version's own); else (none, or a
    list naming other keys) empty"""
    f = pkg / '_absent.tsv'
    keys = {l for l in f.read_text().splitlines() if l} if f.is_file() else set()
    return keys if keys and keys <= may_lack(g, ver) else set()


def nso_zbic(path):   # whether the module's segments are ZBIC (NSO flag bit 7, system 22.0.0 on), which nso.py needs a decoder for (nso.zbic_decoder)
    with path.open('rb') as f: b = f.read(0x10)
    return b[:4] == b'NSO0' and bool(int.from_bytes(b[0xc:0x10], 'little') & 0x80)


class ProgressTee:
    """A tool's output stream in run_in_process: everything to the file f; its "progress <done> <total> ..." lines also to out (this script's own output, the
    step log Prepare reads), as "progress <n> 1000 code" with the tool's fraction placed in [base, base + width) of the step's 1000"""
    def __init__(self, f, out, base, width): self.f, self.out, self.base, self.width, self.part = f, out, base, width, ''
    def write(self, s):
        self.f.write(s)
        self.part += s
        while '\n' in self.part:
            line, self.part = self.part.split('\n', 1)
            w = line.split()
            if len(w) >= 3 and w[0] == 'progress' and w[1].isdigit() and w[2].isdigit() and int(w[2]):
                print(f'progress {self.base + self.width * min(int(w[1]), int(w[2])) // int(w[2])} 1000 code', file=self.out, flush=True)
        return len(s)
    def flush(self): self.f.flush()
    def isatty(self): return False


def run_in_process(script, args, env, log, progress=None):
    """script run as `python3 script args` would run it, in this process: its sys.argv, env added to os.environ, stdout and stderr to the file log;
    everything put back after it (the modules it imported from outside the standard library are dropped, so the next run starts afresh). → its exit code.
    progress: (base, width) to pass the tool's progress lines on to this script's output (ProgressTee)"""
    saved = (sys.argv, list(sys.path), dict(os.environ), set(sys.modules), sys.stdout, sys.stderr, os.getcwd())
    code = 0
    with open(log, 'w', buffering=1, encoding='utf-8', errors='backslashreplace') as f:
        sys.stdout = sys.stderr = ProgressTee(f, saved[4], *progress) if progress else f
        try:
            os.environ.update(env); sys.argv = [str(script)] + [str(a) for a in args]; sys.path.insert(0, str(Path(script).parent))
            runpy.run_path(str(script), run_name='__main__')
        except SystemExit as e:
            if e.code is None: code = 0
            elif isinstance(e.code, int): code = e.code
            else: print(e.code, file=f); code = 1
        except BaseException:
            import traceback; traceback.print_exc(); code = 1
        finally:
            argv, path, environ, mods, so, se, cwd = saved
            sys.argv, sys.path[:], sys.stdout, sys.stderr = argv, path, so, se
            os.environ.clear(); os.environ.update(environ); os.chdir(cwd)
            std = os.path.realpath(sys.base_prefix) + os.sep
            for m in set(sys.modules) - mods:
                if not os.path.realpath(getattr(sys.modules.get(m), '__file__', None) or '').startswith(std): sys.modules.pop(m, None)
    return code


def staging(out, m):   # where a module is rewritten before it goes into the pack (inside it: same file system, so the swap is renames)
    return out / f'.rewrite-{m}'


SWAPPING = '.swapping'   # in the pack while its code is replaced (Pack.SWAPPING): no game starts from it


def write_key(folder, m, key):
    tmp = folder / f'{m}.android.key.tmp'; write_lf(tmp, key + '\n'); os.replace(tmp, folder / f'{m}.android.key')


ARM32_TR_VERSION = 2   # runtime/guest/arm32.h; test_arm32_module.py compares them


def module_problem(folder, m, moved=None):
    """loader.c read_layout, map_image and parse_dynamic, arm32_load.c for ARCH 32. Read only the headers, never a whole image."""
    def file(ext):
        f = folder / (m + ext)
        return moved / f.name if moved and not f.exists() else f

    fix, image = file('.fixups.tsv'), file('.patched.bin')
    try:
        size = image.stat().st_size
        if not size or image.is_symlink() or not image.is_file(): return image.name
        if fix.is_symlink() or not fix.is_file(): return fix.name
        fields = {}
        with fix.open(encoding='utf-8') as f:
            for line in f:
                row = re.fullmatch(r'# (\S{1,47})\t(-?(?:0[xX])?[0-9a-fA-F]+)\n?', line)
                if not row or len(line) > 255: return fix.name
                k, v = row.groups()
                if k == 'BUILD_ID':
                    if not re.fullmatch('[0-9a-fA-F]{32}', v): return fix.name
                elif k.startswith('KEY_') and k.endswith('_IDX'):
                    if not v.isdecimal(): return fix.name
                    fields[k] = int(v)
                else: fields[k] = int(v, 16)
        text, ro, data = (fields[k] for k in ('TEXT_END', 'RO_OFF', 'DATA_OFF'))
        if not 0 < text <= ro <= data <= size: return fix.name
        if 'ARCH' in fields:
            if fields['ARCH'] != 0x32 or text % 4 or fields['FILE_IMAGE_LEN'] != size or size > fields['IMAGE_SIZE']: return fix.name
            tr, idx = file('.tr.bin'), file('.tr.idx')
            code = tr.stat().st_size
            if tr.is_symlink() or not tr.is_file() or not code or fields.get('TR_CODE_SIZE', code) != code: return tr.name
            if idx.is_symlink() or not idx.is_file(): return idx.name
            with idx.open('rb') as f: magic, version, length, n = struct.unpack('<4sIII', f.read(16))
            left = idx.stat().st_size - 16 - text
            if magic != b'AR32' or version != ARM32_TR_VERSION or length != text or n != code or left < 0 or left % 8: return idx.name
        else:
            patch, page = fields['PATCH_OFF'], fields['KEY_PAGE_OFF']
            slots = {fields['KEY_' + k + '_IDX'] for k in ('K18', 'KTLS', 'KTLR', 'KGATE')}
            if (not fields['TARGET_ANDROID'] or not patch or page < data or page % 0x4000 or fields['KEY_PAGE_SIZE'] != 0x4000
                    or len(slots) != 4 or max(slots) >= 0x800): return fix.name
            back, bl = fields.get('BACK_OFF', 0), fields.get('BACK_LEN', 0)
            if patch < 0:
                mem, fl = fields['IMAGE_SIZE'], fields['FILE_IMAGE_LEN']
                if (patch % 0x4000 or not data <= fl <= page or fl % 0x4000 or page + 0x4000 > mem or not 0 <= size - fl - bl <= -patch
                        or (back or bl) and (back < page + 0x4000 or bl <= 0 or (back | bl) % 0x4000 or back + bl != mem)): return fix.name
            elif not page + 0x4000 <= patch <= size or back or bl: return fix.name
        with image.open('rb') as f:
            f.seek(4); mod0, = struct.unpack('<I', f.read(4))
            f.seek(mod0); magic, rel = struct.unpack('<4si', f.read(8))
            if magic != b'MOD0' or not 0 <= mod0 + rel < size: return image.name
            if m.startswith('nro'):
                f.seek(0x30); start, length = struct.unpack('<II', f.read(8))
                limit = fields['IMAGE_SIZE'] if 'ARCH' in fields else fields['KEY_PAGE_OFF']
                if start != data or length > limit - data: return image.name
    except (KeyError, OSError, ValueError, struct.error) as e:
        return Path(e.filename).name if isinstance(e, OSError) and e.filename else fix.name
    return None


def staged(out, m, key):
    """Whether a stopped run left module m complete under this key in staging(out, m). Its key goes there last (finish_staging). A swap cut short may already have
    moved some of its files, after the pack's own key went: the rest still goes in"""
    st = staging(out, m); kf = st / f'{m}.android.key'
    moved = not (out / kf.name).exists() and ((out / SWAPPING).is_file() or (out.parent / SWAPPING).is_file())
    return kf.is_file() and kf.read_text().strip() == key and not module_problem(st, m, out if moved else None)


def finish_staging(out, m, key):   # the module's files are complete: on the storage first, then the key that says so
    st = staging(out, m)
    if why := module_problem(st, m): raise Error(f'{m}: missing or invalid {why} in {st}')
    for f in st.iterdir():
        if f.is_file():
            with f.open('rb+') as h: os.fsync(h.fileno())
    write_key(st, m, key)


def game_running():
    """Whether a game runs on this phone, from the record its process writes before it looks for SWAPPING (ExitWatch.java; NX_GAME_RECORD: its path). Never on a desktop"""
    rec = os.environ.get('NX_GAME_RECORD')
    if not rec: return False
    try: rows = dict(line.split('=', 1) for line in Path(rec).read_text(errors='replace').splitlines() if '=' in line)   # a later state= row counts
    except FileNotFoundError: return False
    if rows.get('state') != 'running' or not rows.get('pid', '').isdigit(): return False
    try: name = Path('/proc', rows['pid'], 'cmdline').read_bytes()
    except OSError: return False   # that process is gone
    return name.split(b'\0')[0].endswith(b':game')


def swap_in(out, parts, coll=None):
    """Every rewritten module, parts [(folder, module, key)], from its staging folder into its folder of the pack, all at once and only by renaming files. The pack's old code is
    whole until here. SWAPPING is there from before the first change until after the last, and the old keys go first and the new ones last, so a swap cut short leaves a pack
    the launcher refuses and the next run completes. A running game may still load from the pack, so the swap waits for its end (the phone's service stops the wait, and
    the step continues later). A game starting now sees SWAPPING, or is seen here: each side writes its file before it looks for the other's"""
    marker = out / SWAPPING
    for d, m, key in parts:
        if not staged(d, m, key): raise Error(f'{m}: incomplete rewrite in {staging(d, m)}')
    if coll is not None:
        changed = {m for d, m, key in parts if d == out}
        gaps = unfinished(out, [m for m in pack_nros(coll) if m not in changed])
        if gaps: raise Error(f'incomplete NROs: {", ".join(gaps)}')
    if parts:
        while True:
            while game_running(): time.sleep(0.5)
            write_lf(marker, '')
            if not game_running(): break
            marker.unlink(missing_ok=True)   # one started in between
        try: place_nros(coll, out)   # the one file written here: on a full storage it fails while the old code is still whole
        except BaseException: marker.unlink(missing_ok=True); raise
        gamedump.settle()   # the new code is whole on storage before the old one goes
        for d, m, key in parts: (d / f'{m}.android.key').unlink(missing_ok=True)
        for d, m, key in parts:
            for f in sorted(staging(d, m).iterdir()):
                if f.name != f'{m}.android.key' and (f.exists() or f.is_symlink()): os.replace(f, d / f.name)   # an AppleDouble ._<name> on an exFAT/FAT drive goes with its file (split_shaders)
    else: place_nros(coll, out)
    for d, m, key in parts:
        os.replace(staging(d, m) / f'{m}.android.key', d / f'{m}.android.key')
        shutil.rmtree(staging(d, m), ignore_errors=True)
    if parts: gamedump.settle()   # and in its place before the marker goes and the job goes on
    marker.unlink(missing_ok=True)


def rewriter_src(src, out, m):
    """The file patch_nso.py reads for module m: src itself, or for a module in a NUP package (`game.nup:update/<v>/exefs/main`) a copy in the pack's
    .nup-src/<module>/ under the module's own name. The rewriter then reads a plain file, so its key (rewrite_key) is the same for a NUP
    file and a folder, and a pack made from either keeps the other's rewritten modules"""
    if '.nup:' not in str(src) and '.nsp:' not in str(src): return src
    d = out / '.nup-src' / m; d.mkdir(parents=True, exist_ok=True)
    f = d / src.name
    with src.open('rb') as i, f.open('wb') as o: shutil.copyfileobj(i, o, 1 << 20)
    return f


def rewrite_module_in_process(local, out, name, game_id, shared_only, progress, variant=None):
    script = REPO / 'prepare/rewrite/patch_nso.py'
    args = [str(local), staging(out, name), name, '--target', 'android']
    env = {'DM_GAME': game_id, 'DM_SHARED_PATCHES_ONLY': shared_only, 'DM_REWRITE_EMBEDDED': '1'}
    if variant: env['DM_PATCH_VARIANT'] = variant
    log = out / f'rewrite_{name}.log'
    rc = run_in_process(script, args, env, log, progress)
    if rc < 0:   # patch_nso.py measured the required front patch area, as for its execve second pass on the desktop
        env['DM_PATCH_FRONT'] = hex(-rc)
        print(f'  {name}: repeating the rewrite with {env["DM_PATCH_FRONT"]} bytes before the module', flush=True)
        rc = run_in_process(script, args, env, log, progress)
    return rc


def translate_32bit(srcs, out, g, reuse=None):
    """The modules of a 32-bit program, translated (prepare/rewrite/arm32_module.py) instead of rewritten: the same staging, keys and swap as rewrite's"""
    parts, todo = [], []
    for m, src in srcs.items():
        key = rewrite_key(src, g); kf = out / f'{m}.android.key'
        if reuse != '0' and kf.is_file() and kf.read_text().strip() == key and not module_problem(out, m) and arm32_module.current(out / m): print(f'  {m}: unchanged, kept'); continue
        parts.append((out, m, key))
        if reuse != '0' and staged(out, m, key) and arm32_module.current(staging(out, m) / m): print(f'  {m}: complete from an earlier run, kept'); continue
        todo.append((m, src, key))
    print('progress 0 1000 code', flush=True)
    for n, (m, src, key) in enumerate(todo, 1):
        st = staging(out, m); shutil.rmtree(st, ignore_errors=True); st.mkdir(parents=True)
        stage(f'translating {m} ({n} of {len(todo)})'); t0 = time.monotonic()
        log = out / f'rewrite_{m}.log'; log.unlink(missing_ok=True)
        local = rewriter_src(src, out, m)
        try: rc = arm32_module.translate(local, st / m, log)
        except OSError as e: raise Error(str(e)) from None
        finally:
            if local != src: local.unlink(missing_ok=True)
        if rc: raise Error(f'{m}: the translation of its 32-bit code failed:\n' + '\n'.join(log.read_text(errors='replace').splitlines()[-20:] if log.is_file() else []))
        finish_staging(out, m, key)
        print(f'  {m}: translated ({time.monotonic() - t0:.1f} s)', flush=True); print(f'progress {1000 * n // len(todo)} 1000 code', flush=True)
    print('progress 1000 1000 code', flush=True)
    return parts


def shared_patches_only(g):
    return '1' if g.get('provisional', '') == '1' else '0'


def rewrite(py, srcs, out, jobs, g, in_process=False, reuse=None):
    """patch_nso.py --target android on each module (each its own <module>.* files) into its staging folder; a module whose key file matches is kept. Changes no code in the pack:
    returns the parts swap_in puts there once everything is complete, so a run stopped part way leaves the pack as it was.
    in_process: one module after the other in this process (run_in_process), with native scan threads"""
    shared_only = shared_patches_only(g)
    env = child_env(DM_GAME=g.id, DM_SHARED_PATCHES_ONLY=shared_only, DM_REWRITE_J=str(max(1, (os.cpu_count() or 4) // max(1, len(srcs)))))
    todo, parts = {}, []
    for m, src in srcs.items():
        key = rewrite_key(src, g); kf = out / f'{m}.android.key'
        if reuse != '0' and kf.is_file() and kf.read_text().strip() == key and not module_problem(out, m):
            shutil.rmtree(staging(out, m), ignore_errors=True)
            print(f'  {m}: unchanged, kept'); continue
        parts.append((out, m, key))
        if reuse != '0' and staged(out, m, key): print(f'  {m}: complete from an earlier run, kept'); continue
        todo[m] = (src, key)
    if in_process:
        if not todo:
            print('progress 1000 1000 code', flush=True)
            return parts
        # Prepare's bar (the phone's rewrite step): each module a share of the step's 1000 by the size of its code, the rewriter's progress lines placed in it
        stage('reading the game\'s code')
        size = {m: max(1, nso_text_size(src)) for m, (src, key) in todo.items()}
        base, total = 0, sum(size.values())
        if todo: print('progress 0 1000 code', flush=True)
        for n, (m, (src, key)) in enumerate(todo.items(), 1):
            shutil.rmtree(staging(out, m), ignore_errors=True)
            stage(f'rewriting {m} ({n} of {len(todo)})')
            print(f'  {m}: rewriting {src} (in process)', flush=True)
            t0 = time.monotonic()
            width = 1000 * size[m] // total
            # The rewriter needs a plain input file. Keep only this NUP module's temporary copy.
            local = rewriter_src(src, out, m)
            try:
                rc = rewrite_module_in_process(local, out, m, g.id, shared_only, (base, width))
            finally:
                if local != src: local.unlink(missing_ok=True)
            if rc:
                tail = (out / f'rewrite_{m}.log').read_text(errors='replace').splitlines()[-20:]
                raise Error(f'patch_nso.py exit code {rc} on {m}:\n' + '\n'.join(tail))
            finish_staging(out, m, key)
            base += width
            print(f'  {m}: done ({time.monotonic() - t0:.1f} s)', flush=True)
        if todo: print('progress 1000 1000 code', flush=True)
        return parts
    procs = {}
    try:
        pending = list(todo)
        while pending or procs:
            while pending and len(procs) < jobs:
                m = pending.pop(0); shutil.rmtree(staging(out, m), ignore_errors=True)
                print(f'  {m}: rewriting {todo[m][0]}', flush=True)
                log = open(out / f'rewrite_{m}.log', 'w')
                procs[m] = (subprocess.Popen([py, str(REPO / 'prepare/rewrite/patch_nso.py'), str(rewriter_src(todo[m][0], out, m)), str(staging(out, m)), m, '--target', 'android'], env=env, stdout=log, stderr=subprocess.STDOUT), log)
            for m in list(procs):
                p, log = procs[m]
                if p.poll() is None: continue
                log.close(); del procs[m]
                if p.returncode:
                    tail = (out / f'rewrite_{m}.log').read_text(errors='replace').splitlines()[-20:]
                    raise Error(f'patch_nso.py exit code {p.returncode} on {m}:\n' + '\n'.join(tail))
                finish_staging(out, m, todo[m][1])
                print(f'  {m}: done', flush=True)
            if procs: time.sleep(0.2)
    finally:
        for p, log in procs.values():
            if p.poll() is None: p.terminate(); p.wait()
            log.close()
    return parts


def variants(g):
    """The profile's game.tsv variant rows (`variant <name> <modules> <label>`): [(name, [module, ...])]"""
    return [(v[0], (v[1] if len(v) > 1 and v[1] else 'main').replace(',', ' ').split()) for v in g.values('variant') if v and v[0]]


def rewrite_variants(py, srcs, out, g, in_process=False, reuse=None):
    """Each variant row's modules rewritten again with DM_PATCH_VARIANT=<name> (patch_nso.py VARIANT_CUTS: a game's native 4:3 mod) into out/<name>/,
    keyed '<the module's rewrite_key> variant=<name>' (the launcher's PackCheck checks it the same way); a module whose key matches is kept. Both versions
    stay in the pack, so the launcher's Game settings › Aspect ratio switches between them without another Prepare: the host loads a module from
    out/<name>/ when DM_PATCH_VARIANT=<name> (loader.c). Returns the parts for swap_in, as rewrite"""
    shared_only, parts = shared_patches_only(g), []
    for v, mods in variants(g):
        if not v.isalnum(): raise Error(f'{g.id}: variant name {v!r} is not a plain folder name')
        vout = out / v; vout.mkdir(exist_ok=True)
        for m in mods:
            if m not in srcs: raise Error(f'{g.id}: variant {v} names module {m}, which the profile does not have')
            key = rewrite_key(srcs[m], g) + f' variant={v}'; kf = vout / f'{m}.android.key'
            if reuse != '0' and kf.is_file() and kf.read_text().strip() == key and not module_problem(vout, m):
                shutil.rmtree(staging(vout, m), ignore_errors=True)
                print(f'  {m} ({v}): unchanged, kept'); continue
            parts.append((vout, m, key))
            if reuse != '0' and staged(vout, m, key): print(f'  {m} ({v}): complete from an earlier run, kept'); continue
            shutil.rmtree(staging(vout, m), ignore_errors=True)
            print(f'  {m} ({v}): rewriting', flush=True)
            t0, src, log = time.monotonic(), rewriter_src(srcs[m], out, m), vout / f'rewrite_{m}.log'
            args = [str(src), str(staging(vout, m)), m, '--target', 'android']
            if in_process: rc = rewrite_module_in_process(src, vout, m, g.id, shared_only, None, v)
            else:
                with open(log, 'w') as f:
                    rc = subprocess.call([py, str(REPO / 'prepare/rewrite/patch_nso.py'), *args], env=child_env(DM_GAME=g.id, DM_PATCH_VARIANT=v, DM_SHARED_PATCHES_ONLY=shared_only), stdout=f, stderr=subprocess.STDOUT)
            if rc:
                tail = log.read_text(errors='replace').splitlines()[-20:]
                raise Error(f'patch_nso.py exit code {rc} on {m} (variant {v}):\n' + '\n'.join(tail))
            finish_staging(vout, m, key)
            print(f'  {m} ({v}): done ({time.monotonic() - t0:.1f} s)', flush=True)
    return parts


def rewrite_fps60(py, src, build, out, g, in_process=False, reuse=None):
    """The main of a version in version_extras.py FPS60 once more, with its game's own patches, into <pack>/fps60/: for a game prepared without its profile, which starts
    at 60 fps unless its player picked another rate (VersionExtras.java fps60, DM_PATCH_VARIANT=fps60). Its key names the pack's main and the patches it was made from. An extra: a rewrite of it that fails leaves
    the game as it is. Returns the parts for swap_in, as rewrite"""
    title, vout = version_extras.FPS60.get(build), out / 'fps60'
    own = REPO / 'titles' / (title or '') / 'patches.py'
    if shared_patches_only(g) != '1' or not title or title != g.id or not own.is_file():
        shutil.rmtree(vout, ignore_errors=True)   # another version's, from before this one
        return []
    tag = f' variant=fps60 {hashlib.sha256(own.read_bytes()).hexdigest()[:16]}'
    vout.mkdir(exist_ok=True)
    key, kf = rewrite_key(src, g) + tag, vout / 'main.android.key'
    if reuse != '0' and not module_problem(vout, 'main') and kf.is_file() and kf.read_text().strip() == key:
        shutil.rmtree(staging(vout, 'main'), ignore_errors=True)
        print('  main (60 fps): unchanged, kept'); return []
    if reuse != '0' and staged(vout, 'main', key): print('  main (60 fps): complete from an earlier run, kept'); return [(vout, 'main', key)]
    shutil.rmtree(staging(vout, 'main'), ignore_errors=True)
    stage('rewriting main for 60 fps')
    t0, plain = time.monotonic(), rewriter_src(src, out, 'main')
    if in_process: rc = rewrite_module_in_process(plain, vout, 'main', title, '0', None)
    else:
        with open(vout / 'rewrite_main.log', 'w') as f:
            rc = subprocess.call([py, str(REPO / 'prepare/rewrite/patch_nso.py'), str(plain), str(staging(vout, 'main')), 'main', '--target', 'android'],
                                 env=child_env(DM_GAME=title, DM_SHARED_PATCHES_ONLY='0'), stdout=f, stderr=subprocess.STDOUT)
    if rc:
        shutil.rmtree(staging(vout, 'main'), ignore_errors=True)
        print(f'[RED] main (60 fps): patch_nso.py exit code {rc} (fps60/rewrite_main.log): the game is prepared without it', flush=True); return []
    finish_staging(vout, 'main', key)
    print(f'  main (60 fps): done ({time.monotonic() - t0:.1f} s)', flush=True)
    return [(vout, 'main', key)]


VK_BUILD = REPO / 'prepare/shaders/vk_android_build.py'
VK_BUILD_WIN = REPO / 'prepare/shaders/vk_android_win.py'   # vk_android_build.py with what Windows needs put around it (that file's header)
SPLIT = REPO / 'prepare/shaders/shader_split.py'
LIST_SEP = '\x1f'   # shader_split.py's list separator (path_list): the add-on roots it splits, any of which may hold a comma
PAIR_LISTS = 'source-programs.tsv', 'stage-programs.tsv', 'source-programs.rule', 'film-networks.tsv', 'layout-shaders.tsv'   # beside the library: programs made before play, the search rule, film shaders and the 2D layouts' pixel shaders
VK_LIB, VK_PREFIX = 'dmsh_vk.lib', 'v-'   # dmsh_abi_vk.h DMSH_VK_LIB_FILE / DMSH_VK_DIR_PREFIX


def shader_python(want, split=False):
    """A Python that can run vk_android_build.py (zstd: Python 3.14's compression.zstd or backports.zstd), or with split shader_split.py (zstd and lz4; this one first)"""
    if want: cands = [want]
    elif WINDOWS:   # python.exe is the name there; the python3 / python3.14 a bare Windows has are the Store's stubs (WindowsApps), which open the Store
        cands = [sys.executable] + [p for p in (shutil.which('python3.14'), shutil.which('python')) if p and 'windowsapps' not in p.lower()]
    else: cands = ([sys.executable] if split else []) + [shutil.which('python3.14'), shutil.which('python3'), sys.executable]
    test = 'import sys\ntry: from compression import zstd\nexcept ImportError: from backports import zstd' + ('\nimport lz4.block' if split else '')
    for py in filter(None, cands):
        r = subprocess.run([py, '-c', test], capture_output=True)
        if r.returncode == 0: return py
    raise Error(f'no Python with zstd{" and lz4" if split else ""} for {"shader_split.py" if split else "vk_android_build.py"} among {", ".join(filter(None, cands))}: '
                'use the environment of platform/android/README.md or pass --shader-python')


def lib_stamp(lib_dir):
    """{'game', 'inputs'} of a library directory: its inputs.tsv, else the library's own header (game and inputs fields, dmsh_abi_vk.h), which a library copied
    without its inputs.tsv still carries"""
    st = dmsh_chain.read_stamp(str(lib_dir))
    if st: return st
    try: h = (lib_dir / VK_LIB).open('rb').read(72)
    except OSError: return {}
    return {'game': h[40:56].rstrip(b'\0').decode(errors='replace'), 'inputs': h[56:72].rstrip(b'\0').decode(errors='replace')} if len(h) == 72 else {}


def library_current(lib_dir, g):
    """True when lib_dir holds a finished full library of this game and its profile's current inputs"""
    st = lib_stamp(lib_dir)
    return (lib_dir / VK_LIB).is_file() and st.get('game') == g.id and st.get('inputs') == dmsh_chain.inputs(g)


def map_keys(path):
    """The keys of a shader_map.tsv (column 4 of its package rows)"""
    with open(path) as f: return {c[3] for c in (l.rstrip('\n').split('\t') for l in f) if len(c) > 4 and c[0].endswith('.bin')}


def table_lines(path):
    """A table's lines less its comment lines ('#'), as shader_split.py's targeted scan compares them"""
    with open(path, encoding='utf-8') as f: return [l for l in f.read().splitlines() if not l.startswith('#')]


def selected_keys(profile_dir):
    """The shaders the phone's shaders step builds for a profile with a selected set (shader_seen.tsv): its keys that the map has, sorted, each once, as
    ShaderLibs.selection reads them (the map's column 4 of every row but comments and the header); None without a shader_seen.tsv (the whole map). vk_android_build.py
    adds the pixel shaders paired with them."""
    seen = Path(profile_dir) / 'shader_seen.tsv'
    if not seen.is_file(): return None
    with open(Path(profile_dir) / 'shader_map.tsv', encoding='utf-8') as f:
        keys = {c[3] for c in (l.rstrip('\n').split('\t', 4) for l in f if l.strip() and not l.startswith('#') and not l.startswith('package\t')) if len(c) > 3}
    return sorted({l[:16] for l in seen.read_text(encoding='utf-8').split('\n') if re.match(r'[0-9a-f]{16}', l)} & keys)


def collected_nros(work):
    """The folder of the NROs collect_nros collected into work, or None when it has none or its collection did not finish (no key file) (shader_split.py reads a CRA
    archive's file table from them: DM_NRO_DIR)"""
    d = Path(work) / 'android-nro'
    return d if (d / 'nro.tsv').is_file() and (Path(work) / 'android-nro.key').is_file() else None


# What a split that lacks shaders of the profile's map says. The map's rows name the file each shader comes from, so the message gives a count and an example of
# the missing shaders whose files the game files do not have. Add-on content is named, as one possible reason and no more (no game has shown it), only when nothing
# else is known to explain the missing shaders: the dump has no add-on content at all, and every missing shader comes from a file the dump does not have (one whose
# file is there differs for another reason)
def lacking_shaders(g, rd, hard, total, dlc, tmp):
    """The message for a split without the keys hard (sorted) of the profile's total: rd is the RomFS the split read, dlc how many add-on contents the dump has
    (None: not known). A source is a RomFS path up to its first '#', and may go on into a container: its longest part that exists decides whether the file is there"""
    src = {}
    with open(g.dir / 'shader_map.tsv', encoding='utf-8') as f:
        for c in (l.rstrip('\n').split('\t') for l in f):
            if len(c) > 4 and c[0].endswith('.bin') and c[3] not in src: src[c[3]] = c[4].split('#')[0]
    there = {}
    def has(p):
        if p not in there:
            parts = p.strip('/').split('/')
            while parts and not (hit := Path(rd) / '/'.join(parts)).exists(): parts.pop()
            there[p] = bool(parts) and hit.is_file()
        return there[p]
    try:
        if gamedump.nup.split(str(rd)): raise ValueError('a RomFS in a .nup')   # its files are nodes of the package, which Path.exists does not see
        gone = [k for k in hard if src.get(k, '').startswith('/') and not has(src[k])]
    except Exception: gone, dlc = [], None   # the game files cannot be asked: only what the tables say
    lack = f'the dump\'s shaders lack {len(hard)} of the {total} in the profile\'s shader_map.tsv (e.g. {", ".join(hard[:3])})'
    if gone and len(gone) == len(hard) and dlc == 0:
        return (f'{lack}: all of them come from files the game files do not have (e.g. {src[gone[0]]}), and the dump has no add-on content. The dump is '
                f'incomplete; one possible reason (not seen with any game yet) is that these files belong to add-on content (DLC) the dump does not have. If the '
                f'game has DLC, put its dump in the game folder\'s dlc/ folder, then pack again (the split is in {tmp})')
    what = f', {len(gone)} of them from files the game files do not have (e.g. {src[gone[0]]})' if gone else ''
    return f'{lack}{what}: the dump is of another version or incomplete, and the profile\'s shader library cannot be built from it (the split is in {tmp})'


# A split that reads no shader at all made a pack with an empty shader library, which cannot draw (a provisional profile whose game keeps its shaders in a file
# shader_split.py has no reader for: its map has no rows, so nothing was "lacking"). A game that draws through the Vulkan or OpenGL layer has no NVN shaders for
# the split to find, and its profile says so
def no_nvn_shaders(g):
    """Whether the profile says the game has no NVN shaders: its shader_note says "no NVN shaders", or it lists the shaders captured from a run instead
    (vk_capture.tsv, gl_capture.tsv)"""
    try: note = g.get('shader_note', '') or ''
    except Exception: note = ''
    return 'no nvn shaders' in note.lower() or any((g.dir / f).is_file() for f in ('vk_capture.tsv', 'gl_capture.tsv'))


def empty_split(g, rd, tmp):
    """The message for a split that read no shader, of a game whose profile does not say it has none"""
    return (f'the shader split read no shader from {rd} or main: the pack would have an empty shader library, and the game could not draw. Either the game keeps '
            f'its shaders in a form shader_split.py does not read yet (the profile\'s README.md says where they are, when that is known), or the dump is incomplete. '
            f'--no-shaders packs the code alone; a game that draws through the Vulkan or OpenGL layer says "no NVN shaders" in its profile\'s shader_note '
            f'(titles/{g.id}/game.tsv) (the split is in {tmp})')


def require_shaders(g):
    """Stops a pack of a profile whose shader_map.tsv has no rows and that does not say the game has no NVN shaders, before a shader package or a library left by
    an earlier run (both empty, and current by every check) is packed"""
    f = g.dir / 'shader_map.tsv'
    if f.is_file() and not map_keys(f) and not no_nvn_shaders(g):
        raise Error(f'the profile {g.id} has no shader in its shader_map.tsv, and does not say that the game has none: its shader library would be empty, and the game '
                    f'could not draw. The game keeps its shaders in a form shader_split.py does not read yet (the profile\'s README.md says where, when that is known). '
                    f'--no-shaders packs the code alone')


def split_shaders(a, g, vdir, pkg, parts=None, aoc=(), nros=None, generated=False):   # parts: the version's (romfs, exefs) when they are not vdir's own (gamedump.version_part); aoc: add-on RomFS roots to split too; nros: collected_nros
    """The Switch shader package from the dump, as the phone's split step makes it (the version's romfs and main, app PackService "split"): shader_split.py into
    <pkg> (written beside it, then renamed, so a stopped split leaves no half package). Its tables go beside the package. The library is the profile's (its shader_map.tsv
    decides what is built, and vk_android_build.py finds each of its shaders in the package by key), so the split must hold every shader of the profile's map: one that
    lacks any (a dump of another version, or incomplete) stops here"""
    rd, ed = parts or (vdir / 'romfs', vdir / 'exefs')
    py = shader_python(a.shader_python, split=True)
    tmp = pkg.with_name(pkg.name + '.tmp'); shutil.rmtree(tmp, ignore_errors=True); tmp.mkdir(parents=True)
    print(f'shaders: splitting the shaders out of {rd} into {pkg} with {py} (a few minutes)', flush=True)
    env = child_env(DM_GAME=g.id, DM_SPLIT_TARGETED='1',
                    **({'DM_SPLIT_DUMP': str(a.game.resolve())} if generated and getattr(a, 'program', 0) else {}),
                    **({'J': str(a.J)} if getattr(a, 'J', None) is not None else {}),
                    **({'DM_NRO_DIR': str(nros)} if nros else {}))   # as the phone: only the files the profile's map names, when the build is the profile's and the tables come out the same
    # a program n > 0 keeps its shaders in the application's add-ons (gamedump.split_addons): a Switch 2 Edition's NVN2 archives are in its add-on (Wonder's 010015100B515001)
    tool = REPO / 'prepare/pack/split_android.py' if generated else SPLIT
    r = subprocess.run([py, str(tool), str(rd), str(ed / 'main'), str(tmp / 'pkg'),
                        *[str(tmp / f) for f in ('shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv', 'pso_pairs.tsv')], *([LIST_SEP.join(map(str, aoc))] if aoc else [])], env=env)   # LIST_SEP: shader_split.py's path_list (a path may hold a comma)
    if r.returncode: raise Error(f'shader_split.py exit code {r.returncode}')
    if not map_keys(tmp / 'shader_map.tsv') and not no_nvn_shaders(g): raise Error(empty_split(g, rd, tmp))   # no shader read is a failure, not an empty library
    if (g.dir / 'shader_map.tsv').is_file():
        want, have = map_keys(g.dir / 'shader_map.tsv'), map_keys(tmp / 'shader_map.tsv')
        missing = sorted(want - have)
        ver = getattr(a, 'pack_ver', None)   # the dump's version: the shaders only another listed version has may be lacking (may_lack)
        if hard := [k for k in missing if k not in may_lack(g, ver)]:
            raise Error(lacking_shaders(g, rd, hard, len(want), getattr(a, 'dlc_count', None), tmp))
        if theirs := [k for k in missing if k in other_version_keys(g, ver)]:   # a dump of one of the versions the tables are the union of (the phone's: PackService)
            print(f'shaders: {len(theirs):,} of {len(want):,} shaders in this app\'s table belong to other versions of the game ({", ".join(other_versions(g, ver))}): '
                  f'not needed for v{ver}', flush=True)
        for f in ('shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv'):
            if (g.dir / f).is_file() and table_lines(g.dir / f) != table_lines(tmp / f):   # the comment lines name the game and the split's wording at the time
                print(f'shaders: the dump\'s {f} differs from the profile\'s ({len(have - want)} shaders more); the library is the profile\'s, its shaders found in the package by key')
    shutil.rmtree(pkg, ignore_errors=True); (tmp / 'pkg').rename(pkg)
    absent = sorted(want - have) if (g.dir / 'shader_map.tsv').is_file() else []   # the keys only another registered build has (shader_optional.tsv): listed for a library build to leave out
    if absent:
        (pkg / '_absent.tsv').write_text(''.join(k + '\n' for k in absent))
        print(f'shaders: {len(absent)} of the profile\'s {len(want)} shaders are not in this dump (they belong to another registered build or listed version of the game, '
              f'shader_optional.tsv / shader_versions): listed in {pkg.name}/_absent.tsv')
    for f in list(tmp.iterdir()):
        if f.exists() or f.is_symlink(): f.replace(pkg.with_name(f.name))   # macOS on an exFAT/FAT drive moves a file's AppleDouble ._<name> with it, so the listing's ._ entry is gone by its turn
    tmp.rmdir()


def shader_work(a, work):
    """The folder of the library build's temporary files: beside the library cache when --shader-cache names one, as <work>/android-shaders/work is beside the
    default cache. With --out and --shader-cache elsewhere (a .nup on a drive the pack is not made on) nothing is made beside the game any more; before, a pack with both
    still made <title ID>-work/android-shaders/work beside the .nup"""
    return a.shader_cache.resolve().parent / 'work' if a.shader_cache else work / 'android-shaders' / 'work'


def pack_shaders(a, g, work, out, vdir, parts=None, aoc=(), generated=False):
    """shaders/v-<V>/ in the pack: an up-to-date library from the cache (built there first when it is missing or stale, from the shader package, split from the dump
    first when there is none and --shader-pkg names none). → the library path in the pack, or None"""
    if generated and g.get('graphics') in ('vulkan', 'gl'):   # (split_android.py publish_none)
        print('shaders: the game does not draw with NVN and brings its own: the pack needs no library')
        return None
    searched = generated and g.table('split.tsv').is_file()
    if not (searched and a.optional_shaders or generated and not searched and not a.in_process and not a.optional_shaders):   # a finished search that found none: the shader
        # layer makes them in play; a PC's search comes below and stops by itself when it finds none
        require_shaders(g)   # an empty map without the profile's word for it is no library to pack
    v = versions.SHADERS; name = VK_PREFIX + v
    cache = (a.shader_cache or work / 'android-shaders' / 'lib').resolve(); lib = cache / name
    dst = out / 'shaders' / name
    stage('checking the shader library')
    pkg = (a.shader_pkg or work / 'android-shaders' / 'pkg').resolve()
    if getattr(a, 'split_zip', None):
        import split_romfs, split_source
        try:
            source = split_romfs.shader_source(split_romfs.load(a.split_zip), parts[1])
            with (lib / VK_LIB).open('rb') as stream:
                digest = hashlib.file_digest(stream, 'sha256').hexdigest()
            # The pack's own library has no marker. The mount index beside it is written last, by the pack step that took the library: it names the volumes the library is of
            own = lib == dst.resolve() and not (lib / '.split-source').is_file() and split_source.mounted(split_romfs.load(a.split_zip), out)
            if not own and (lib / '.split-source').read_text() != source + ' ' + digest or not library_current(lib, g):
                raise ValueError('stale library')
        except (OSError, ValueError) as e:
            raise StaleSplit(f'split source needs a fresh shader split and translation: {e}') from None
    if not library_current(lib, g):
        if a.optional_shaders:   # a code-only pack (the phone's Prepare for a game the shader layer covers): the game builds its shaders while it runs (platform/android/SHADERS.md "Prepare without shaders")
            print(f'shaders: no current library in {cache} (--optional-shaders): the pack is made without one; the game builds its shaders at run time, or the shaders step makes the whole set')
            return None
        if a.in_process: raise Error(f'no current shader library {lib}: --in-process does not build one yet (vk_android_build.py starts the translator and spirv-val as programs); --no-shaders packs without')
        if not pkg.is_dir() or (generated and not g.table('split.tsv').is_file()): split_shaders(a, g, vdir, pkg, parts, aoc, collected_nros(work), generated=generated)   # also into a --shader-pkg folder that is not there yet
        py = shader_python(a.shader_python)
        print(f'shaders: building the Vulkan library {lib} from {pkg} with {py} (J={a.J}; about 10 minutes on DKB)', flush=True)
        swork = shader_work(a, work); swork.mkdir(parents=True, exist_ok=True)   # beside a --shader-cache folder (shader_work)
        env = child_env(DM_GAME=g.id, J=str(a.J), WORK=str(swork))
        keys = selected_keys(g.dir)   # a profile with a selected set (shader_seen.tsv): only its shaders, as the phone builds them (PackService, ShaderLibs.selection)
        if keys is not None:
            if not keys: raise Error('the profile\'s shader_seen.tsv names none of the shaders of its shader_map.tsv')
            print(f'shaders: the profile selects {len(keys):,} shaders (shader_seen.tsv) and the pixel shaders paired with them, as the phone builds', flush=True)
        if absent := absent_optional(g, pkg, getattr(a, 'pack_ver', None)):   # a registered build without some of the map's shaders (shader_optional.tsv, or another listed version's own): the library is built without them
            print(f'shaders: {len(absent)} of the profile\'s shaders are not in this build of the game (shader_optional.tsv); the library leaves them out '
                  '(the [RED] "not in the package" line below counts them)', flush=True)
            env['DMSH_VK_REQUIRE_ALL'] = '0'
            if keys is not None: keys = [k for k in keys if k not in absent]
        # The selection file is this build's own (a folder of its own, removed after the child): two builds of one game at once (sibling caches) overwrote a shared keys.txt
        with tempfile.TemporaryDirectory(prefix='selection-', dir=swork) as selection_dir:
            args = []
            if keys:   # on Windows a file the wrapper reads (vk_android_win.py "@<file>"): thousands of keys pass a command line's 32,767 characters there
                if WINDOWS:
                    kf = Path(selection_dir) / 'keys.txt'; write_lf(kf, ''.join(k + '\n' for k in keys)); args = ['@' + str(kf)]
                else: args = keys
            r = subprocess.run([py, str(VK_BUILD_WIN if WINDOWS or sys.platform.startswith('linux') else VK_BUILD), '--target', 'vulkan', str(pkg), str(cache), *args], env=env)   # on Linux too, for the translator's start (the repository's apphost is the Mac's; vk_android_win.py starts the dlls with dotnet)
        if r.returncode: raise Error(f'vk_android_build.py exit code {r.returncode} (a package that lacks the profile\'s shaders stops it: delete {pkg} and the split runs again)')
        if not library_current(lib, g): raise Error(f'vk_android_build.py finished but {lib} is not a full library of {g.id} with the current inputs')
    else: print(f'shaders: {lib} is current (game {g.id}, inputs {dmsh_chain.inputs(g)})')
    dst.mkdir(parents=True, exist_ok=True)
    if not (lib / dmsh_chain.STAMP).is_file():   # a library copied without its stamp: written from its header (library_current took it from there)
        st = lib_stamp(lib); dmsh_chain.write_stamp(str(lib), st['game'], st['inputs'])
        if WINDOWS: write_lf(lib / dmsh_chain.STAMP, (lib / dmsh_chain.STAMP).read_text(encoding='utf-8'))   # written in text mode: CR LF there
    library_replaced = False
    failed = lib / 'failed.tsv'   # the shaders the library was made without (vk_android_build.py DMSH_VK_PARTIAL): the launcher counts them. Before the library, which is not whole without it
    if failed.is_file(): copy_file(failed, dst / 'failed.tsv.partial'); os.replace(dst / 'failed.tsv.partial', dst / 'failed.tsv')
    else: (dst / 'failed.tsv').unlink(missing_ok=True)
    for f in (VK_LIB, dmsh_chain.STAMP):
        s_, d_ = lib / f, dst / f
        if same_copy(s_, d_): continue
        tmp = d_.with_name(f + '.partial')
        if f == VK_LIB: copy_counted(s_, tmp, 'copying the shader library into the pack')
        else: copy_file(s_, tmp)
        gamedump.settle()
        os.replace(tmp, d_)   # replace: Windows' rename does not take an existing name
        if f == VK_LIB: library_replaced = True
    for name_ in PAIR_LISTS:
        programs, dest = pkg / name_, dst / name_
        if programs.is_file():
            tmp = dest.with_name(name_ + '.partial')
            shutil.copyfile(programs, tmp); gamedump.settle()
            os.replace(tmp, dest)
        elif library_replaced:
            dest.unlink(missing_ok=True)
    others = sorted(o.name for o in (out / 'shaders').iterdir() if o.name != name and o.name.startswith(VK_PREFIX) and o.is_dir())
    if others:   # kept: another APK (the test and the play app, an older build) may load one of them from this pack; delete by hand to save the space
        print(f'shaders: kept the libraries of other versions in {out / "shaders"}: {", ".join(others)} (about 350 MB each)')
    return dst / VK_LIB


def scene_overlays(g, romfs, out):
    """The Scene resolution overlays (prepare/survey/scene_res.py) of a profile with scene_scale_palette rows, from this RomFS into <out>/scene_res/<preset>/: [(preset, folder in the
    pack)]. A palette that is not the profile's (another build) or a failed check is a [RED] line and no overlay: the pack is made all the same, the launcher's Scene resolution
    then offers nothing. Folders of presets the profile no longer has are removed"""
    d = out / 'scene_res'
    if not g.values('scene_scale_palette'):
        shutil.rmtree(d, ignore_errors=True); return []
    stage('writing the scene resolution overlays')
    import scene_res
    try:
        names = {p[0] for p in scene_res.presets(g)}
        if d.is_dir():
            for f in d.iterdir():
                if f.is_dir() and f.name not in names: shutil.rmtree(f)
        made = scene_res.make(str(romfs), d, g)
    except (scene_res.Error, scene_res.nup.Error, OSError) as e:
        print(f'[RED] scene resolution overlays not made: {e}', flush=True)
        shutil.rmtree(d, ignore_errors=True); return []
    except Exception as e:   # anything else: the option is optional, the pack is made all the same (scene_res turns what it knows into Error; this is the last guard)
        print(f'[RED] scene resolution overlays not made: {type(e).__name__}: {e}', flush=True)
        shutil.rmtree(d, ignore_errors=True); return []
    return [(m[0], f'scene_res/{m[0]}') for m in made]


def work_dir(out, app):
    """The work folder the shader split and library cache go to (android-shaders/): the pack's own <title ID>-work, so a pack folder picked elsewhere (--out) takes
    the extracted shaders with it instead of leaving them beside the game. The default pack, <game folder>/../<title ID>-work/android-pack, gives the same folder as before"""
    name = f'{app:016X}-work'
    return out.parent if out.parent.name.upper() == name.upper() else out.parent / name


def commit():   # the packer's commit; DM_PACKER_COMMIT when the repository's tool has none (the phone: no git there, the app passes the commit it was built from)
    try: r = subprocess.run(['git', '-C', str(REPO), 'rev-parse', '--short=12', 'HEAD'], capture_output=True, text=True).stdout.strip()
    except OSError: r = ''
    return r or os.environ.get('DM_PACKER_COMMIT') or 'unknown'


def place_cheats(g, out):
    """The profile's cheat files (game.tsv cheats rows, game.Game.cheats: Atmosphère-format, named <build>.txt) into <out>/cheats/, from where the launcher copies them into
    its own cheats folder for the game when Game settings › Cheats is on (Cheats.java). Not in the rewrite key: they change no code, only what the host writes while the game
    runs, so a new or changed cheat file needs a Prepare (this copy) but never makes a pack's code stale. A file of a row the profile no longer has is removed"""
    try: files = g.cheats()
    except ValueError as e: raise Error(str(e)) from None
    d = out / 'cheats'
    if files: d.mkdir(exist_ok=True)
    for f in files:
        tmp = d / (f.name + '.partial'); shutil.copyfile(f, tmp); os.replace(tmp, d / f.name)
    if d.is_dir():
        for old in d.iterdir():
            if old.name not in {f.name for f in files}: old.unlink()
        if not files: d.rmdir()
    if files: print(f'cheats: {", ".join(f.name for f in files)} into {d}')


def checked_mod_source(payload, digest):
    sidecar = Path(str(payload) + '.sha256')
    if not sidecar.is_file():
        raise ValueError(f'{payload}: missing {sidecar.name} with the expected source module SHA-256')
    with sidecar.open('rb') as f:
        expected = f.read(129)
    if len(expected) > 128:
        raise ValueError(f'{sidecar}: expected one SHA-256 digest')
    expected = expected.strip().lower()
    if expected != digest.encode():
        raise ValueError(f'{payload}: expected source bytes do not match (module SHA-256 {digest})')


def apply_mod_ips(path, module, original, before):
    with path.open('rb') as f:
        def take(n):
            data = f.read(n)
            if len(data) != n:
                raise ValueError(f'{path}: incomplete IPS record')
            return data
        magic = take(5)
        if magic not in (b'IPS32', b'PATCH'):
            raise ValueError(f'{path}: invalid IPS header')
        end = b'EEOF' if magic == b'IPS32' else b'EOF'
        while (field := take(len(end))) != end:
            offset = int.from_bytes(field, 'big') - 0x100
            size = int.from_bytes(take(2), 'big')
            if size:
                data = take(size)
            else:
                size = int.from_bytes(take(2), 'big')
                data = take(1) * size
            limit = offset + size
            if not size or not any(start <= offset and limit <= start + length for start, length in module.segments):
                raise ValueError(f'{path}: record at NSO offset {offset + 0x100:#x} is outside a module segment')
            if before is not original and before[offset:limit] != original[offset:limit]:
                raise ValueError(f'{path}: previous patch changed expected bytes at NSO offset {offset + 0x100:#x}')
            module.image[offset:limit] = data
        if f.read(1):
            raise ValueError(f'{path}: unexpected bytes after IPS end marker')


def write_mod_nso(path, header, module):
    # Preserve the memory layout and build ID. Store decompressed segments with fresh hashes.
    header = bytearray(header)
    struct.pack_into('<I', header, 12, (struct.unpack_from('<I', header, 12)[0] & ~0x87) | 0x38)
    with path.open('wb') as out:
        out.write(header)
        for i, (start, size) in enumerate(module.segments):
            segment = memoryview(module.image)[start:start + size]
            struct.pack_into('<I', header, 0x10 + 0x10 * i, out.tell())
            struct.pack_into('<I', header, 0x60 + 4 * i, size)
            header[0xa0 + 32*i:0xc0 + 32*i] = hashlib.sha256(segment).digest()
            out.write(segment)
        out.seek(0)
        out.write(header)


def mod_sources(srcs, modules, replacements, patches, stage):
    """Materialize checked mod inputs under their module names so rewrite_key hashes the exact input bytes."""
    import nso
    if modules is not None and modules.split(',') != list(srcs):
        raise ValueError('--modules must match the modules and load order of this game build')
    by_module = {}
    for kind, options in (('replacement', replacements), ('patch', patches)):
        for option in options:
            name, sep, value = option.partition('=')
            if not sep or not value or name not in srcs or not re.fullmatch(r'main|rtld|sdk|subsdk[0-9]', name):
                raise ValueError(f'{option}: expected an existing module name followed by =PATH')
            replacement, files = by_module.setdefault(name, ([], []))
            path = Path(value)
            if kind == 'replacement':
                if replacement or path.name != name:
                    raise ValueError(f'{option}: expected one replacement named {name}')
                replacement.append(path)
            else:
                found = sorted(p for p in path.iterdir() if p.suffix.lower() in ('.ips', '.ips32')) if path.is_dir() else [path]
                if not found or any(p.suffix.lower() not in ('.ips', '.ips32') for p in found):
                    raise ValueError(f'{path}: expected an IPS or IPS32 patch for {name}')
                files.extend(found)
    if not by_module:
        raise ValueError('no module replacement or patch selected')
    out = dict(srcs)
    for name, (replacement, files) in by_module.items():
        raw = srcs[name].read_bytes()
        if raw[:4] != b'NSO0' or len(raw) < 0x100:
            raise ValueError(f'{name}: invalid source NSO')
        build = raw[0x40:0x60]
        if replacement:
            payload = replacement[0]
            checked_mod_source(payload, hashlib.sha256(raw).hexdigest())
            raw = payload.read_bytes()
            if raw[:4] != b'NSO0' or raw[0x40:0x60] != build:
                raise ValueError(f'{payload}: replacement must name the same NSO build as {name} ({build.hex()})')
        module = nso.load(raw, name)
        dest = stage / name
        if files:
            digest = hashlib.sha256(raw).hexdigest()
            original = bytes(module.image)
            for index, path in enumerate(files):
                stem = path.stem.lower()
                if not re.fullmatch(r'(?:[0-9a-f]{2}){8,32}', stem) or stem.ljust(64, '0') != build.hex():
                    raise ValueError(f'{path}: patch build ID does not match {name} ({build.hex()})')
                checked_mod_source(path, digest)
                apply_mod_ips(path, module, original, bytes(module.image) if index else original)
            write_mod_nso(dest, raw[:0x100], module)
        else:
            dest.write_bytes(raw)
        out[name] = dest
    return out


def pack_profile(g, dest, generated, vdir, version):
    # The generic host reads this copy for GetDisplayVersion. Keep the surveyed build rows
    # used by the rewriter unchanged even if a NUP supplies a display string at pack time.
    data = (g.dir / 'game.tsv').read_bytes()
    source = gamedump.nup.split(vdir) if generated else None
    unknown = f'build\tv{version}\t?\t'.encode()
    if source and unknown in data:
        path, selector = source
        if selector in ('base', 'program/1', f'update/{version}'):
            display = gamedump.nup.open_nup(path).display_version(selector)
            if display:
                row = f'build\tv{version}\t{display}\t'.encode()
                data = b'\n'.join(line.replace(unknown, row, 1) if line.startswith(unknown) else line for line in data.split(b'\n'))
    dest.write_bytes(data)


def from_folder(path, top):
    """A pack.tsv path, from the folder that holds the game. An update or DLC the app imported lies outside it"""
    return Path(os.path.relpath(path, top)).as_posix()


def main():
    ap = argparse.ArgumentParser(description='Pack a dumped game for the Android launcher: its code modules rewritten with --target android, no RomFS')
    ap.add_argument('game', type=Path, help='the game folder (base/exefs, base/romfs or an update\'s romfs, updates/<version>/, dlc/), a .nup file, or an .nx archive (extracted beside itself first, needs nxconvert)')
    ap.add_argument('--version', type=int, help='the update version to pack (default: the newest in updates/; 0 = the base game)')
    ap.add_argument('--program', type=int, default=0, help='pack program n > 0 of a dump folder or a NUP instead of the game '
                                                            '(program 0): its own profile and pack folder; program 0\'s newest RomFS and the add-ons are named beside its own RomFS')
    ap.add_argument('--out', type=Path, help='the pack folder (default: <game folder>/../<title ID>-work/android-pack)')
    ap.add_argument('--split-zip', type=Path, help='first .zip.001 volume, with a staged module index as the game argument')
    ap.add_argument('-j', type=int, default=2, help='modules rewritten at once (default 2)')
    ap.add_argument('--shader-cache', type=Path, help='the folder of Vulkan shader libraries v-<V>/ (default: <title ID>-work/android-shaders/lib, the <title ID>-work beside or holding the pack folder)')
    ap.add_argument('--shader-pkg', type=Path, help='the Switch shader package to build the library from, split from the dump into it when it is not there (default: <title ID>-work/android-shaders/pkg)')
    ap.add_argument('--shader-python', help='the Python 3.14 (or one with backports.zstd) that runs vk_android_build.py')
    ap.add_argument('-J', type=int, default=8, help='shaders translated at once when the library is built (default 8)')
    ap.add_argument('--no-shaders', action='store_true', help='make the pack without the shader library (a valid pack: the launcher\'s shader layer builds shaders while the game runs, or Prepare shaders makes the set later)')
    ap.add_argument('--optional-shaders', action='store_true', help='pack a current library from the shader cache when there is one, else without (no error, nothing built); the phone\'s pack step of a code-only job')
    ap.add_argument('--prepare-reuse', choices=('0', '1'), help='reuse matching module and variant keys (0 rewrites each module)')
    ap.add_argument('--code-only', action='store_true', help='only rewrite the modules (the phone\'s rewrite step): pack.tsv, game.tsv and the shaders stay as they are')
    ap.add_argument('--keep-code', action='store_true', help='do not rewrite: the pack\'s modules must be there with their key files (the phone\'s pack step)')
    ap.add_argument('--made-by', help='who makes this pack, written as its made_by row (the phone\'s pack step: "app <version>"; the launcher then updates the pack\'s code by itself when only the tools changed)')
    ap.add_argument('--in-process', action='store_true', help='run the rewriter in this process, no subprocesses (the phone\'s packer); the shader library must be current or left out')
    ap.add_argument('--modules', help='variant module list, comma-separated in the load order of the original build')
    ap.add_argument('--mod-exefs', action='append', default=[], metavar='NAME=FILE', help='replace an existing NSO of the same build; FILE.sha256 must contain the original NSO digest')
    ap.add_argument('--mod-patches', action='append', default=[], metavar='NAME=PATH', help='apply a build-ID-named IPS/IPS32 file or directory before rewriting; each patch needs a .sha256 sidecar naming the source NSO')
    a = ap.parse_args()
    modded = a.modules is not None or bool(a.mod_exefs or a.mod_patches)
    mod_work = None
    if WINDOWS:
        for s in (sys.stdout, sys.stderr): s.reconfigure(encoding='utf-8', errors='backslashreplace')   # as the tools' output (child_env): one encoding for the reader
        if not a.in_process: _job = windows_job()   # noqa: F841  (held until the process ends)
        signal.signal(signal.SIGBREAK, signal.default_int_handler)   # CTRL_BREAK_EVENT (a GUI that shares a console): stop as on Ctrl-C, the tools stopped in the finally blocks
    folder = a.game.resolve()
    try:
        try: import capstone, lz4.block   # noqa: F401  (patch_nso.py needs both; checked here so a missing one fails before any work)
        except ImportError as e: raise Error(f'{e.name} is missing in {sys.executable}: see platform/android/README.md for the environment') from None
        if capstone.cs_version()[0] != 5: raise Error(f'Capstone {capstone.__version__}: the rewriter needs Capstone 5')
        split = None
        if a.split_zip:
            if modded or a.program or not a.out or folder.suffix.lower() != '.json':
                raise Error('--split-zip requires a staged index.json and --out, without program or module overrides')
            rfs()
            import split_source
            try:
                app, ver, split = split_source.validate(folder, a.split_zip.absolute(), a.version, stage)
            except (OSError, ValueError, KeyError, TypeError, IndexError, OverflowError, struct.error) as e:
                raise Error(f'invalid split source: {e}') from None
            vers, dlc = {ver: folder.parent}, {}
        else:
            if folder.suffix.lower() == '.nx' and folder.is_file():
                import import_nx
                folder = a.game = import_nx.dump_of(folder)
            app, vers, dlc = gamedump.scan(folder)
        a.dlc_count = len(dlc)   # for split_shaders' message (lacking_shaders): a dump without add-on content whose missing shaders come from files it does not have
        app0, conorig = app, None
        if a.program:   # program n > 0: its package program/<n> stands where a version folder would; program 0's newest RomFS is its "conorig"
            found = gamedump.program_dir(folder, a.program)
            if found is None: raise Error(f'{folder}: no program/{a.program}/exefs/main.npdm (see docs/agents/01-extract.md)')
            ver, vdir = found
            conorig = gamedump.version_part(folder, vers, max(vers, default=0), 'romfs')
            app = gamedump.program_id(vdir / 'exefs/main.npdm')
            if (app & gamedump.TITLE_NUMBER & ~0xFF) != (app0 & gamedump.TITLE_NUMBER) or (app & 0xFF) != a.program:
                raise Error(f'{vdir}: program ID {app:016X} is not program {a.program} of {app0:016X}')
        if not a.program:
            ver = a.version if a.version is not None else max(vers, default=0)
            if ver and ver not in vers: raise Error(f'no updates/{ver} (have: {", ".join(map(str, sorted(vers))) or "none"})')
        for tid, p in sorted(dlc.items()):   # the add-on's content meta record: the game version it needs (gamedump.dlc_required_version)
            if (need := gamedump.dlc_required_version(p)) > ver:
                print(f'[RED] DLC {tid:016X} needs game version {need} or later (its content meta record); this pack is version {ver}: the game may not use it', flush=True)
        a.pack_ver = ver   # the version packed: the shaders only another version of the profile's shader_versions has may be lacking (may_lack)
        if split:
            vdir = folder.parent
            exe, romfs = vdir / 'exefs', rfs().Path(split.path / 'romfs')
        elif a.program: exe, romfs = vdir / 'exefs', vdir / 'romfs'
        else:
            vdir = gamedump.version_dir(folder, vers, ver)
            exe, romfs = gamedump.version_part(folder, vers, ver, 'exefs'), gamedump.version_part(folder, vers, ver, 'romfs')   # its own, else the base's
        if not split:
            if not (exe / 'main.npdm').is_file() or not romfs.is_dir(): raise Error(f'{vdir}: no exefs/main.npdm and romfs (neither its own nor the base\'s)')
            if (pid := gamedump.program_id(exe / 'main.npdm')) != app: raise Error(f'{vdir}: program ID {pid:016X}, the base is {app:016X}')
        out = (a.out or folder.parent / f'{app:016X}-work' / 'android-pack').resolve()
        try: out.relative_to(REPO); raise Error(f'{out} is inside the repository: packs never go there')
        except ValueError: pass
        if modded:
            normal = (folder.parent / f'{app:016X}-work' / 'android-pack').resolve()
            if (not a.out or a.keep_code or out == normal or normal in out.parents or folder in out.parents
                    or any((parent / 'pack.tsv').is_file() for parent in out.parents)):
                raise Error('code mods require a new, separate --out folder outside the dump and normal pack')
            try: out.mkdir(parents=True)
            except FileExistsError: raise Error(f'{out}: a modded build requires a new output folder') from None
            mod_work = tempfile.TemporaryDirectory(prefix='.mod-work-', dir=out)
        else:
            out.mkdir(parents=True, exist_ok=True)
        work = Path(mod_work.name) if modded else work_dir(out, app)
        title = f'{app:016X}'
        # A title without shader tables of its own is prepared from its files, as the launcher does it: with a survey of this build in a folder beside the pack
        if not modded and not game.extra_dirs() and not (game.find_dir(title) / 'shader_map.tsv').is_file():
            os.environ |= {'DM_GAMES_DIR': str(work / 'profiles' / f'{a.program}-{ver}'), 'DM_GAMES_FIRST': '1'}
        profile = game.prepared_dir(title)
        if profile.parent in game.extra_dirs():
            import android_profile
            lost = android_profile.damaged(profile)   # (discover surveys it again)
        else: lost = False
        g = game.Game(profile) if (profile / 'game.tsv').is_file() and not lost else None
        generated = g is None or g.get('provisional', '') == '1'
        if split:
            try: split_source.verify_romfs(split, work, stage)
            except (ValueError, OSError) as e: raise Error(f'split source verification failed: {e}') from None
        nros = {}
        nro_work = work   # the collected NROs go to the pack's work folder (work_dir), as the shaders (upstream 77f35219); a generated profile's may be NX_PACK_WORK
        if generated and modded: raise Error('code mods require a registered module layout')
        if generated:
            import android_profile
            roots = game.extra_dirs()
            if len(roots) != 1 or not roots[0].is_absolute():
                raise Error(f'{title}: an unlisted game needs one absolute private DM_GAMES_DIR for this build')
            if os.environ.get('DM_GAME', title) != title: raise Error(f'{title}: dump does not match the selected game')
            nro_work = Path(os.environ.get('NX_PACK_WORK', roots[0].parent))
            if not a.keep_code:
                stage('surveying the game modules and RomFS')
                nros = collect_nros(exe, romfs, nro_work, a.in_process)
            try:
                g = android_profile.discover(roots[0], app, ver, exe, romfs, [r for v in (vdir, gamedump.version_dir(folder, vers, 0)) for r in gamedump.control_roots(v)], nros, can_create=not a.keep_code, split_index=folder if split else None)
            except android_profile.StaleSurvey as e:
                print(f'[RED] {e}', file=sys.stderr, flush=True)
                sys.exit(4)
            except (ValueError, KeyError, AssertionError, struct.error) as e:
                raise Error(f'cannot survey {title}: {e}') from e
            print(f'{title}: provisional profile, detected graphics {g.get("graphics")}; compatibility unverified', flush=True)
            if a.keep_code and not (a.no_shaders or a.optional_shaders) and not g.table('split.tsv').is_file():
                # The launcher's code update after a survey-tools change: its rewrite step surveyed the build again (discover with can_create), which empties the
                # shader tables and drops split.tsv, so the pack's library is no longer current and require_shaders would stop on the empty map. Exit 4 is the
                # stale-survey retry (PackService: Job.retryRewrite(true) queues the split, the shaders and the pack again, once per run)
                print(f'[RED] {title}: the profile was surveyed again since its shader split; run the split again', file=sys.stderr, flush=True)
                sys.exit(4)
        assert g is not None
        mods = dump_modules(g, exe)
        srcs = {m: exe / m for m in mods}
        if missing := [m for m in mods if not srcs[m].is_file()]: raise Error(f'{exe}: no {", ".join(missing)} (the profile\'s modules are {" ".join(mods)})')
        if modded:
            try: srcs = mod_sources(srcs, a.modules, a.mod_exefs, a.mod_patches, work)
            except (OSError, ValueError) as e: raise Error(str(e)) from None
        if not a.keep_code and (zb := [m for m in mods if nso_zbic(srcs[m])]):
            import nso   # its ZBIC decoder, checked here so a missing one fails before any work
            try: ok = nso.zbic_decoder()
            except nso.Error as e: raise Error(f'{" ".join(zb)}: ZBIC-compressed (system 22.0.0+): {e}') from None
            if not ok: raise Error(f'{" ".join(zb)}: ZBIC-compressed (system 22.0.0+), and {sys.executable} has no decoder: {nso.ZBIC_MISSING} (platform/android/README.md)')
        ids = {m: nso_build_id(srcs[m]) for m in mods}
        print(f'{app:016X} {g.get("name", "?")} version {ver}: {vdir}', flush=True)
        for m, known in unregistered(g, ids).items(): print(f'[RED] {m} build {ids[m]} is none of the profile\'s builds ({", ".join(known)}): build-gated cuts do not apply')
        if a.keep_code:
            stage('checking the rewritten code')
            # each module needs its rewritten code and, written last by the rewrite, its key: a module without the key is a rewrite that did not finish (or one from before keys)
            gaps = unfinished(out, mods) + unfinished_nros(out)
            if (out / SWAPPING).exists(): gaps.append(SWAPPING)
            for v, names in variants(g) + [('fps60', ['main'])]:
                gaps += unfinished(out / v, [m for m in names if (out / v / f'{m}.patched.bin').exists()])
            if gaps: raise StaleCode(f'--keep-code: the rewrite step has not finished for {", ".join(gaps)} in {out}: run the rewrite step again')
            print('  modules kept as they are (--keep-code)')
        else:
            work = nro_work
            if not generated: nros = collect_nros(exe, romfs, nro_work, a.in_process)   # into the pack's work folder (work_dir), as the shaders, unless a generated profile names NX_PACK_WORK
            is32 = (exe / 'main.npdm').is_file() and arm32_module.is_32bit(exe / 'main.npdm')
            if generated and not g.get('mem_used', '') and not unfinished(out, mods): android_profile.refine_memory(g, out)   # a new survey can use complete earlier code until the swap
            keep_nros(work / 'android-nro', out)
            try:
                if is32: parts = translate_32bit(srcs | nros, out, g, a.prepare_reuse)
                else: parts = rewrite(sys.executable, srcs | nros, out, max(1, a.j), g, a.in_process, a.prepare_reuse)
                if not is32: parts += rewrite_variants(sys.executable, srcs, out, g, a.in_process, a.prepare_reuse)   # game.tsv variant rows (a native 4:3 mod) into <pack>/<variant>/
                try: parts += rewrite_fps60(sys.executable, srcs['main'], ids['main'], out, g, a.in_process, a.prepare_reuse) if 'main' in srcs and not is32 else []
                except OSError as e: shutil.rmtree(out / 'fps60', ignore_errors=True); print(f'[RED] main (60 fps): {e}: the game is prepared without it', flush=True)   # no room for it
            finally: shutil.rmtree(out / '.nup-src', ignore_errors=True)   # the module copies a NUP game's rewrite read (rewriter_src)
            swap_in(out, parts, collected_nros(work))   # a manifest of refused modules has no files to rewrite
        if generated and not a.keep_code: android_profile.refine_memory(g, out)
        if a.code_only: print(f'done: the modules in {out} (--code-only: pack.tsv and the shaders unchanged)'); return
        if a.keep_code and (generated or split):
            coll = collected_nros(nro_work)   # the collected NROs the keys were made from, when this machine collected them (the pack's work folder, as collect_nros)
            require_current_code(srcs | {n: coll / f'{n}.nro' for n in pack_nros(out) if coll and (coll / f'{n}.nro').is_file()}, out, g)
        place_cheats(g, out)
        # A paired program splits program zero's RomFS (conorig) and add-ons with its own main. Generated profiles also scan the RomFS beside that main.
        # The add-ons go by the program's ID, not by --program: a dump whose base/ is program 1 itself (its exefs, program 0's RomFS beside it) splits them too
        if modded and not a.no_shaders:
            # The normal library is a read-only input. The usual shader packer can repair a cache stamp or start a build.
            version = VK_PREFIX + versions.SHADERS
            lib = a.shader_cache.resolve() / version if a.shader_cache else None
            shaders = None
            if lib and library_current(lib, g):
                dst = out / 'shaders' / version
                dst.mkdir(parents=True)
                shaders = dst / VK_LIB
                copy_counted(lib / VK_LIB, shaders, 'copying the shader library into the pack')
                for filename in (dmsh_chain.STAMP, *PAIR_LISTS):
                    from_ = next((d / filename for d in (a.shader_pkg, lib) if d and (d / filename).is_file()), None)   # the list of a search made for this pack first
                    if from_: copy_file(from_, dst / filename)
                if not (dst / dmsh_chain.STAMP).is_file(): dmsh_chain.write_stamp(str(dst), g.id, dmsh_chain.inputs(g))
            elif not a.optional_shaders or lib and (lib / VK_LIB).is_file():
                raise Error('code mods need the normal pack shader library via --shader-cache, or --no-shaders')
        else:
            shaders = None if a.no_shaders else pack_shaders(a, g, work, out, vdir, (conorig, exe) if a.program else (romfs, exe), gamedump.split_addons(app, dlc), generated=generated)
        profile_tmp = out / 'game.tsv.partial'
        pack_profile(g, profile_tmp, generated, vdir, ver); gamedump.settle(); os.replace(profile_tmp, out / 'game.tsv')
        scenes = scene_overlays(g, romfs, out)
        top = split.path.parent if split else folder.parent if gamedump.nup.is_nup(folder) else folder
        rel = lambda p: from_folder(p, top)
        # the launcher offers the DLSS upscaler's choices from the first start on (VersionExtras.dlss); only a title of the Switch 2 (040...) can have it
        dlss = f'{app:016X}'.startswith('04') and any(uses_dlss((out / f'{m}.patched.bin').read_bytes()) for m in mods if m not in ('rtld', 'sdk'))
        rows = [('format', str(FORMAT)), ('title_id', f'{app:016X}'), ('name', g.get('name', '')), ('version', str(ver)), ('target', 'android'),
                ('modules', ' '.join(mods)), *[('build', f'{m}={ids[m]}') for m in mods],
                *[('source_build', r[0]) for r in g.values('source_build') if generated], ('romfs', rel(romfs)),
                *[('aoc', f'{gamedump.dlc_index(tid, app)}\t{rel(p)}') for tid, p in sorted(dlc.items())],
                # program n > 0: which program it is, the application (its save and add-ons), and each program index's RomFS (DM_ROMFS_PROGRAM_<i>: 0 is the game's, "conorig")
                *([('program', str(a.program)), ('application', f'{app0:016X}'), ('romfs_program', f'0\t{rel(conorig)}'), ('romfs_program', f'{a.program}\t{rel(romfs)}')] if a.program else []),
                *([('shaders', shaders.relative_to(out).as_posix())] if shaders else []), *[('scene_res', f'{n}\t{p}') for n, p in scenes], *([('dlss', '1')] if dlss else []), ('packer', commit()), *([('made_by', a.made_by)] if a.made_by else [])]
        stage('writing the pack\'s list of files')
        if split:
            try: split_source.write_mount(split, out)
            except (ValueError, OSError) as e: raise Error(str(e)) from None
        place_prewarm(g, out, ver, ids)
        tmp = out / 'pack.tsv.partial'
        write_lf(tmp, ''.join(f'{k}\t{v}\n' for k, v in rows)); os.replace(tmp, out / 'pack.tsv')
        gamedump.settle()   # the pack is whole on storage before the job says so
        if mod_work is not None:
            mod_work.cleanup()
            mod_work = None
        size = sum(f.stat().st_size for f in out.rglob('*') if f.is_file())
    except StaleCode as e:
        print(f'[RED] {e}', file=sys.stderr, flush=True)
        sys.exit(e.exit_code)
    except (Error, gamedump.Error) as e: sys.exit(f'[RED] {e}')
    finally:
        if mod_work is not None: mod_work.cleanup()
    print(f'done: {out} ({size / 2**20:.1f} MiB); RomFS {rel(romfs)} and {len(dlc)} DLC stay in the game folder')


if __name__ == '__main__':
    main()
