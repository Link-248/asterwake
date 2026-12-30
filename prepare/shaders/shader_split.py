#!/usr/bin/env python3
# Game shaders → the "package directory" vk_android_build.py understands + the shader map + the translation query answer table (thread group / shared memory of compute shaders).
# Sources (a full scan, not relying on file names): every file under RomFS (a zstd file is decompressed first, whatever its name: Mario's .zs, Paper Mario: The Thousand-Year Door's .zst; Yaz0 is decompressed, SARC is expanded member by member) and ExeFS main (NSO, lz4-decompressed). See scan_files.ARCHIVES and shader_blob.scan_blob.
# Output: <package dir>/<stage>_<source group>.bin, each record = 'BTCDBTCD' + header (+0x28 control length, +0x2c code length) padded to 0x38 + code area + control section, one copy per key;
#   map rows have the same columns as D2R's shader_map.tsv (column 5 records where the key first appeared); the answer table has one row per compute shader {"local", "shared"} (shared memory rounded up to 16 bytes, as D2R did).
# Usage: shader_split.py <RomFS dir> <ExeFS main> <output package dir> <output map> <output answer table> [<output pair table> [<output pipeline pair table (pso_pairs.tsv)> [<DLC RomFS dirs, comma-separated> [<capture.glslc> ...]]]]   Environment J=concurrency (default 8)
#   With an update: give RomFS and main as comma-separated lists (base game first, e.g. data/v0/RomFS,data/v327680/RomFS); the output is the union of both versions (see main())
#   Unity type trees need Unity's common string table, which is taken from the first main
#   A RomFS or main may be in a NUP file (platform/android/NUP.md): `game.nup:update/458752/romfs` and `game.nup:update/458752/exefs/main`, read in place through romfs.py; a RomFS given
#   as `game.nup` or `game.nup:<selector>` is that package's romfs (the highest update's, else the base's, for a bare file)
#   Environment DM_SPLIT_RESUME=<dir>: the scan resumes by file (ScanCache): a split stopped part way (the phone's thermal or battery pauses, a kill, a reboot) scans again only the files it had not finished
#   Environment DM_SPLIT_TARGETED=1 (the phone's split, PackService; pack_android.py's): when each main's build is one of the profile's build rows, only the RomFS files its
#   shader_map.tsv names (a member's source: the RomFS file it is in) and its shader_files.tsv lists are scanned, and that result is kept only when its tables are the profile's
#   byte for byte; otherwise, or when the profile has no map, every file is scanned, with a 'targeted split: not taken, <why>' line (profile_files, profile_differs). The
#   outputs are the full scan's either way. With DM_SPLIT_RESUME the two scans keep their results apart (<dir>/targeted, <dir>/full), and a targeted scan that differed is
#   not tried again on the same inputs (<dir>/targeted.failed)
#   Environment DM_SPLIT_FILES=<file>: also write the RomFS files any shader was found in, first appearances or not (a profile's shader_files.tsv, from a full split)
#   Environment DM_SPLIT_SELECTED=1 (the phone's split of a profile with a selected set, PackService): the package keeps the code of only the profile's shader_seen.tsv keys and the pixel
#   shaders paired with them (what vk_android_build.py builds from a key list); every other shader's record is empty (KEEP, Shaders). The tables (shader_map.tsv ...) are those of a full split
# Memory: the shaders are deduplicated by key as they are found (Shaders), and a large compressed container is inflated into a temporary file rather than memory (idrk_shaders); a file of
#   RomFS over LARGE bytes prints 'progress: <done>/<total> <n>%' as it is read, when the scan runs in this process (J=1)
# Pair table: (vertex key, pixel key) of every BNSH variation (every Unity program); vk_android_build.py uses it to give vertex shaders the outputs their pixel shaders read but they do not write (see vk_android_build.py finish)
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
import collections, contextlib, functools, itertools, json, nup, re, scan_files, shader_program, split_config, split_decoder, struct, uepak, unmarked
from archive_fields import red
from decomp import romfs_dicts
from game_archives import ZIP
from kpka import kpka_blocks
from profile_guess import glsl_sources
from romfs import is_image, open, os, refresh_mounts
from scan_cache import ScanCache, _remove, job_names, scan_digest
from scan_jobs import Fallback, build_id, posix_rel, profile_differs, profile_files, scan_jobs
from scan_pool import InProcess, pool, pooled, scan_batch_spilled, unspill
from shader_blob import scan_blob
from shader_exefs import glslc_module, main_imports, nso_image, raw_shaders, runtime_nros, sdk_nvn
from shader_generic import UNMARKED_LIMIT, gen_add, gen_more
from shader_glslc import glslc_shaders, nvn_dumps, saved_program
from shader_key import compute_facts, compute_layout, nvn2_ctl
from shader_objects import tfxo_streams
from shader_program import (BAHS_VAR, EMPTY_RECORD, STAGE_NAME, Shaders, collect_compute, compute_rank, entry_code, fitting_pairs, last_entries,
                            mesh_facts, package_record, program_keys, resolve_compute, separable_pairs, skey, var_pairs)
from shader_retro import retro_main_forms
from shader_shared import shared_shaders
from shader_unreal import close_paks, ue_shaders
from split_config import GROUPS, NOTE
from split_decoder import DecoderServiceError, UnverifiedCheckpoints, finish_decoder, possible_decoder, verify_decoder
from split_progress import stage


# The sources are what the game files hold, with no profile switch: GLSLC outputs in main (glslc_shaders), the outputs the game compiles at run time when a capture is there (DM_GLSLC_CAPTURE,
# hle_glslc.c), the shader code archives of Unreal paks once decoded (uepak.py, DM_OODLE_JOB, hle_oodle.c); and shaders the
# host saved when the map did not have them (DM_NVN_SHDUMP, read from <version dir>/nvn_shdump or DM_NVN_SHDUMP_DIR: nvn_dumps)


def group(label):
    """source group (second half of the package file name)"""
    if label.startswith('main'): return 'main'
    for k, g in GROUPS:   # the profile's shader_groups, first match wins
        if k in label: return g
    return 'other'


# A list argument (RomFS, main, DLC) whose paths may hold a comma. The lists were parted at every ',', so one game file named with a comma ("Yoru, Tomosu
# [0100C2901153C000].nup", or a folder above it) became two paths that do not exist and the split stopped with FileNotFoundError.
LIST_SEP = '\x1f'   # ASCII unit separator: not a character of a Windows file name, and not one anybody types into a POSIX one

def path_list(arg):
    """The paths of a list argument: parted at LIST_SEP when it has one; else the argument whole when it names something that is there (a file, a folder, a
    node of a .nup: what the phone's split and pack_android.py pass, one path each); else parted at ',' as before (prepare/pack/build_ipa_from_nsp.py's lists)"""
    if LIST_SEP in arg: return arg.split(LIST_SEP)
    try: there = os.path.exists(arg)
    except ValueError: there = False   # a list whose first part names a file that is no .nup
    return [arg] if there else arg.split(',')


def drop_decoder_checkpoints(rd):
    # Remove the markers last. An interrupted cleanup must run again on Retry.
    for name in ('full', 'targeted', 'shared', 'targeted.failed', 'ooz.used', 'decoder.active', 'decoder.pending'):
        path = os.path.join(rd, name)
        if os.path.exists(path): _remove(path)

@unmarked.search()
def main(require_complete=False):
    split_decoder._decoder_restarts = 0
    close_paks()   # cached file descriptors belong to one mount
    kpka_blocks.cache_clear()
    if sys.platform == 'android' or '.zip.001' in sys.argv[1].lower(): refresh_mounts()
    uepak.aes_bytes, uepak.aes_seconds = 0, 0.0
    rd = os.environ.get('DM_SPLIT_RESUME')
    if sys.platform == 'android' and rd and os.path.isfile(os.path.join(rd, 'decoder.pending')):
        drop_decoder_checkpoints(rd)
    if sys.platform == 'android':
        import ooz_split
        split_decoder._OOZ = ooz_split.begin(split_config.GAME, path_list(sys.argv[2]), rd, split_config.PREPARE_SCAN.cache if split_config.PREPARE_SCAN else None)
    try:
        try:
            try:
                return resume_split(require_complete, rd)
            except (Exception, SystemExit) as e:
                if not (split_decoder._OOZ and split_decoder._OOZ.used): raise
                remember = not isinstance(e, UnverifiedCheckpoints)
                print(f"split: retrying with the game's archive decoder ({e})", flush=True)
            finish_decoder(interrupted=True)
            attempt, split_decoder._OOZ = split_decoder._OOZ, None
            close_paks()
            shader_program._BYTES.clear()
            BAHS_VAR.clear()
            if rd: drop_decoder_checkpoints(rd)
            uepak.aes_bytes, uepak.aes_seconds = 0, 0.0
            bad = split(require_complete)
            if remember: attempt.remember()
            return bad
        except DecoderServiceError:
            # A later service's reply count cannot verify checkpoints from this failed session.
            if sys.platform == 'android' and rd and os.path.isfile(active := os.path.join(rd, 'decoder.active')):
                os.replace(active, os.path.join(rd, 'decoder.pending'))
            raise
    finally:
        close_paks()
        split_decoder._OOZ = None
        finish_decoder(interrupted=sys.exc_info()[0] is not None)


def resume_split(require_complete, rd):
    try: return split(require_complete)
    except UnverifiedCheckpoints:
        if split_decoder._OOZ and split_decoder._OOZ.used: raise
    # A retry inside the handler retains the first split's tables and restored
    # libraries through the traceback. Release its interned shader bytes too.
    shader_program._BYTES.clear()
    drop_decoder_checkpoints(rd)
    return split(require_complete)


def program_romfs(roots, mains):
    """A paired program mounts both the original content and its own RomFS beside ExeFS.
    A flattened dump can already name the latter as its only root."""
    dump = os.environ.get('DM_SPLIT_DUMP')
    if not dump or split_config.GAME.get('provisional', '') != '1' or not (index := split_config.GAME.title_id & 0xff): return {}
    import gamedump
    paired = gamedump.program_dir(gamedump.Path(dump), index)
    if not paired: return {}
    package = paired[1]
    # A data-only update can still run the base executable. Only add a mount
    # for the separate program selected by the packer.
    if os.path.abspath(package / 'exefs/main') not in {os.path.abspath(m) for m in mains}: return {}
    own = package / 'romfs'
    if not own.is_dir() or os.path.abspath(own) in {os.path.abspath(r) for r in roots}: return {}
    return {str(own): f'program/{index}'}


def split(require_complete):
    romfs_l, main_l, pkg, mapout, factsout = sys.argv[1:6]
    pairsout = sys.argv[6] if len(sys.argv) > 6 else None
    psopairsout = sys.argv[7] if len(sys.argv) > 7 else None   # pso_pairs.tsv: supplemental BAHS program variations and legacy Unity pass-input covers
    dlc_v = path_list(sys.argv[8]) if len(sys.argv) > 8 and sys.argv[8] else []   # extra content has no ExeFS; each root is the extracted DLC index
    # Several versions (base game + update): the RomFS and main arguments are lists (path_list: LIST_SEP, or ',' when the argument names nothing that is there) paired one to one; the output is their union (keys are content hashes, shaders shared by versions appear once).
    # The first version's source column is unchanged; later versions are prefixed with their workspace directory name (e.g. v327680): /v327680/Shader/…, main@v327680. They sort after the first version, so existing rows keep their package indices.
    romfs_v, main_v = [nup.default_romfs(r) for r in path_list(romfs_l)], path_list(main_l)
    addon_ids = {}
    dump_aoc = [] if dlc_v else dump_addons(os.environ.get('DM_SPLIT_DUMP'), addon_ids)
    dlc_v = [nup.default_romfs(r) for r in dlc_v] + dump_aoc
    programs = program_romfs(romfs_v + dlc_v, main_v)
    dlc_v.extend(programs)
    if len(romfs_v) != len(main_v): red(f'{len(romfs_v)} RomFS and {len(main_v)} main: they must pair one to one')
    files, results, common, dumps, nros = [], [], None, [], []
    for i, (romfs, mainnso) in enumerate(zip(romfs_v, main_v)):
        tag = os.path.basename(os.path.dirname(os.path.abspath(romfs))) if i else ''
        stage('listing the game\'s files')
        root_files = sorted(((os.path.join(dp, f), (tag + '/' if tag else '') + posix_rel(os.path.join(dp, f), romfs)) for dp, _, fs in os.walk(romfs) for f in fs), key=lambda t: t[1])   # by the '/' path: the same order on every system
        stage('reading the game\'s program')
        img = nso_image(mainnso)
        if not i and sys.platform == 'android':
            has_packages = dlc_v or len(romfs_v) > 1 or any(p.endswith(('.pak', '.utoc')) for p, _ in root_files)
            split_decoder._PROBE_DECODER = bool(has_packages) and possible_decoder(img)
        stage('looking for shaders in the game\'s program')
        if not i:
            import unityfs
            try: common = unityfs.common_strings(img)
            except ValueError: common = None   # not a Unity game
        if split_config.GENERIC and not i: os.environ['DM_SPLIT_NVN'] = sdk_nvn(mainnso)   # the game's NVN generation before main's readers: the generic finder keeps only its programs
        with unmarked.for_file(mainnso) as main_budget:
            found = []; scan_blob(img, 'main' + ('@' + tag if tag else ''), found)
            found += glslc_shaders(img, 'main' + ('@' + tag if tag else ''), need=False)
            found += tfxo_streams(img, 'main' + ('@' + tag if tag else ''))   # YEBIS's effect file, a zlib stream in main (Pokémon Sword)
            found += retro_main_forms(img, 'main' + ('@' + tag if tag else ''))   # Retro's startup material archive, LZSS in main (Donkey Kong Country: Tropical Freeze)
            found += raw_shaders(img, 'main' + ('@' + tag if tag else ''), {c if nvn2_ctl(c) else c[:struct.unpack_from('<I', c, 0x20)[0]] for _, _, c, _ in found})   # compared at their own length, as raw_shaders reads them
            if split_config.GENERIC:   # main's streams (generic_programs; raw_shaders paired its loose control sections)
                gen_more(found, img, 'main' + ('@' + tag if tag else ''), loose=False)
        # NROs the game decodes at run time (Mario Tennis Fever: main is a boot stub, and the real code's data holds 11 shaders the game draws its UI and sky with): scanned like main, as no RomFS file holds them
        if not i:
            nros = runtime_nros(romfs, mainnso)
            for n, body in nros: scan_blob(body, f'main/{n}', found)
        # GLSLC outputs the game compiles at run time, captured (hle_glslc.c): <version dir>/glslc_capture, or DM_GLSLC_CAPTURE. A game needs them when main holds GLSL sources and
        # calls glslcCompile in a module it loads (Fire Emblem: Three Houses; profile_guess.py shader_sources). Captain Toad: Treasure Tracker imports it with agl's GLSL sources, but no module defines it
        cap = os.environ.get('DM_GLSLC_CAPTURE') or os.path.join(os.path.dirname(os.path.abspath(romfs)), 'glslc_capture')
        captures = sys.argv[9:]   # profile-driven Prepare supplies the validated files after the DLC argument
        if not captures and os.path.isdir(cap):
            captures = sorted(os.path.join(cap, f) for f in os.listdir(cap) if f.endswith('.glslc') and not f.startswith('._'))
        if not captures and glsl_sources(img) and 'glslcCompile' in main_imports(img) and glslc_module(os.path.dirname(os.path.abspath(mainnso))):
            print(f'[RED] main holds GLSL sources and imports glslcCompile, but there are no captured GLSLC outputs in {cap}: the shaders the game compiles at run time will have no translation', flush=True)
        del img   # the expanded program would otherwise stay in memory through the entire archive and loose file scan
        for path in captures:
            with open(path, 'rb') as f: d = f.read()
            name = f'/glslc_capture/{os.path.basename(path)}'
            if (program := saved_program(d, name)) is not None: dumps += program   # (a saved copy: after every file, below)
            else: found += glslc_shaders(d, name)
        # Shaders the host saved because the map did not have them (DM_NVN_SHDUMP, nvn_dumps): <version dir>/nvn_shdump, or DM_NVN_SHDUMP_DIR. Taken last, after every
        # file (below): a saved copy has only the control bytes the host keeps, so a shader a file also holds takes the file's copy
        dumps += nvn_dumps(os.environ.get('DM_NVN_SHDUMP_DIR') or os.path.join(os.path.dirname(os.path.abspath(romfs)), 'nvn_shdump'))
        # Unreal Engine shader code archives decoded (uepak.py): <version dir>/ue_shaders, or DM_UE_SHADERS; needed when the RomFS has Unreal paks
        ued = os.environ.get('DM_UE_SHADERS') or os.path.join(os.path.dirname(os.path.abspath(romfs)), 'ue_shaders')
        reason = main_budget.short or main_budget.issue
        main_extra = ('unreadable', reason) if reason else {}
        if sys.platform == 'android':
            uniq, pairs = last_entries(found), var_pairs(found)
            del found
            taken = shared_shaders(romfs, mainnso, root_files, ued, '', uniq, results)
            files.extend((p, r) for p, r in root_files if p not in taken)
            if not uniq and main_budget.parts:
                parts = gen_add(Shaders(), main_budget.parts)
                uniq, pairs = parts.uniq, var_pairs(parts)
            results.append(('main', uniq, pairs, main_extra))
        else:
            names = sorted(f for f in os.listdir(ued) if f.endswith('.ushaderbytecode') and not f.startswith('._')) if os.path.isdir(ued) else []
            if names and os.path.isfile(os.path.join(ued, 'sources.json')):
                paths = [p for p, _ in root_files if p.endswith('.pak')]
                if any(uepak.mount_order(p)[0] for p in paths):
                    # A patch may remove the last library, so the build skips predecode
                    # and leaves the previous managed copies on disk.
                    current = uepak.mounted_libraries(romfs, uepak.io_tocs(romfs), paths, uepak.Keys([mainnso]), set(), strict=True)
                    names = [name for name in names if name in current]
            if not names and uepak.unreal_paks(romfs, inline=False, mains=[mainnso]): red(f'the RomFS has Unreal paks, but there are no decoded shader code archives in {ued} (the NSP script writes them)')
            for nm in names: found.extend(ue_shaders(open(os.path.join(ued, nm), 'rb').read(), f'/ue_shaders/{nm}'))
            if not found and main_budget.parts: gen_add(found, main_budget.parts)
            results.append(('main', last_entries(found), var_pairs(found), main_extra))
            files.extend(root_files)
    for romfs in dlc_v:
        name = os.path.basename(os.path.normpath(romfs))
        tag = programs.get(romfs) or 'aoc/' + (name.removesuffix('.img') if is_image(romfs) else name)
        root_files = sorted(((os.path.join(dp, f), tag + '/' + posix_rel(os.path.join(dp, f), romfs)) for dp, _, fs in os.walk(romfs) for f in fs), key=lambda t: t[1])   # by the '/' path: the same order on every system
        taken = set()
        if sys.platform == 'android':
            uniq = {}
            parent = os.path.dirname(os.path.abspath(romfs))
            # A sibling ue_shaders directory belongs to this mount only when it has its own version folder.
            own_folder = all(r == romfs or os.path.dirname(os.path.abspath(r)) != parent for r in romfs_v + dlc_v)
            ued = os.path.join(parent, 'ue_shaders') if own_folder else None
            # Explicit dump-layout roots have the same basename, including patched program subfolders.
            match = re.search(r'(?:(?:^|/)(?:dlc|addons)/|:addon/)([0-9a-fA-F]{16})(?:/|$)', romfs)
            identity = addon_ids.get(romfs) or (match[1].upper() if match and name.lower() in ('romfs', 'romfs.img') else None)
            taken = shared_shaders(romfs, main_v[0], root_files, ued, '/aoc/' + identity if identity else '/' + tag, uniq, results)
            results.append((tag, uniq, set(), {}))
        files.extend((p, r) for p, r in root_files if p not in taken)
    zdicts = {k: v for r in romfs_v + dlc_v for k, v in romfs_dicts(r).items()}   # Tears of the Kingdom's zstd dictionaries (zs_dicts)
    J = int(os.environ.get('J', '8'))
    rd = os.environ.get('DM_SPLIT_RESUME')   # the phone's split (PackService): kept results from a stopped run
    inputs = sys.argv[1:3] + sys.argv[8:] + dump_aoc + list(programs)   # RomFS, main, DLC and explicit captures. The jobs below also include main, which supplies Unity's common strings.
    mains = [(m, 'main') for m in main_v]
    targeted = os.environ.get('DM_SPLIT_TARGETED') == '1'
    archive_sizes = {} if sys.platform == 'android' and J == 1 else None
    out = None
    if targeted:
        want, why = profile_files(files, main_v)
        if rd:   # the targeted and the full scan keep their results apart, so a full scan the targeted one fell back to resumes as the full scan
            os.makedirs(rd, exist_ok=True)
            for f in os.listdir(rd):
                if f not in ('targeted', 'full', 'targeted.failed', 'shared', 'decoder.active', 'decoder.pending', 'ooz.used', 'ooz.refused'): _remove(os.path.join(rd, f))   # an older split's results, kept in the folder itself
        if want is not None:
            big, todo = scan_jobs(files, want, main_v, nros, archive_sizes)
            dg = scan_digest(inputs, big + todo + mains)
            failed = os.path.join(rd, 'targeted.failed') if rd else None
            if failed and os.path.isfile(failed) and open(failed).read().strip() == dg: why = 'an earlier run on these inputs found the targeted scan\'s tables differ from the profile\'s'
            else:
                print(f'targeted split: {len(want):,} of {len(files):,} RomFS files hold the shaders of the profile\'s shader_map.tsv (main build {", ".join(build_id(m) for m in main_v)}); only these are scanned', flush=True)
                stage(f'reading the {len(want):,} files that hold shaders')
                try:
                    out = split_tables(list(results), big, todo, dumps, J, common, zdicts, ScanCache(os.path.join(rd, 'targeted'), dg) if rd else None,
                                       targeted=True, archive_sizes=archive_sizes)
                    stage('comparing the shaders found with the app\'s list')
                    why = profile_differs(out, pairsout, psopairsout)
                except Fallback as e: why = str(e)
                if why:
                    if split_decoder._OOZ and split_decoder._OOZ.used: raise DecoderServiceError('the targeted scan ' + why)
                    out = None; why = 'the targeted scan ' + why
                    if failed:
                        with open(failed, 'w') as f: f.write(dg + '\n')
                else: print('targeted split: its tables are the profile\'s, byte for byte', flush=True)
        if out is None: print(f'targeted split: not taken, {why}: every file is scanned', flush=True)
    if out is None:
        print(f'split: looking for archives among {len(files):,} RomFS files', flush=True)   # archive_candidates reports progress while opening the files
        stage(f'looking for archives among {len(files):,} files')
        if archive_sizes is not None: archive_sizes.clear()
        big, todo = scan_jobs(files, mains=main_v, nros=nros, archive_sizes=archive_sizes)
        if split_config.PREPARE_SCAN and (more := split_config.PREPARE_SCAN.may_hold(todo, common, zdicts)) is not todo:
            print(f'split: {len(todo) - len(more):,} of {len(todo):,} files are known to hold no shader', flush=True)
            todo = more
            stage(f'reading the {len(big) + len(todo):,} files that hold shaders')
        else: stage(f'reading every file of the game ({len(files):,})')
        cd = (os.path.join(rd, 'full') if targeted or sys.platform == 'android' else rd) if rd else None
        ids = {}
        out = split_tables(list(results), big, todo, dumps, J, common, zdicts,
                           ScanCache(cd, scan_digest(inputs, big + todo + mains, identities=ids), jobs=job_names(big + todo, ids)) if cd else None,
                           archive_sizes=archive_sizes)
        if split_decoder._OOZ and split_decoder._OOZ.used:
            why = profile_differs(out, pairsout, psopairsout)
            if why: raise DecoderServiceError('the native split ' + why)
    pending = verify_decoder(rd)
    # A search of last resort that reached its limit without one program is no unreadable file: in Mario Kart World one model of 206,202 files had enough chance matches,
    # and the stop had every file's checksum read and the split run again. It is named and left at that
    limits = [b for b in out['bad'] if f'{UNMARKED_LIMIT} budget exhausted (' in b]
    if limits:
        print(f'split: {len(limits)} file(s) not searched to the end for unmarked shaders, none found in them, first: {limits[0]}', flush=True)
        out['bad'] = [b for b in out['bad'] if b not in limits]
    short = (f'cannot publish a complete shader survey: {len(out["bad"])} unreadable file(s), first: {out["bad"][0]}'
             if require_complete and out['bad'] and os.environ.get('DM_SPLIT_INCOMPLETE') != '1' else '')
    if short and split_decoder._OOZ and split_decoder._OOZ.used: red(short)   # main retries with the game's decoder, which may read them
    if split_decoder._OOZ and split_decoder._OOZ.used: print("split: native decoder's shader tables match the profile", flush=True)
    split_decoder._OOZ = None   # Decoder and tables verified. A publication error belongs to the output.
    if rd and split_decoder._decoder_restarts: drop_decoder_checkpoints(rd)
    elif pending: os.unlink(pending)
    if short: red(short)   # after the decoder verified its checkpoints: Try anyway resumes from them
    stage('writing the shaders found')
    write_outputs(out, pkg, mapout, factsout, pairsout, psopairsout, report_bad=not require_complete)
    return len(out['bad'])

def dump_addons(dump, identities=None):
    """DM_SPLIT_DUMP (the phone's split step, PackService): the dump folder or .nup the RomFS argument is of → the add-on RomFS roots its program's split reads,
    as pack_android.py passes them (prepare/formats/gamedump.py split_addons: a program n > 0, a Switch 2 Edition's program 1, keeps its shaders in its application's
    add-ons; none for program 0). [] when unset"""
    if not dump: return []
    import gamedump
    try: app, _, dlc = gamedump.scan(gamedump.Path(dump))
    except gamedump.Error as e: red(f'DM_SPLIT_DUMP: {e}')
    job = os.environ.get('DM_GAME', '')   # the phone's job (PackService): program n > 0 of this application when it prepares a Switch 2 Edition's program 1, for which scan gives program 0
    if re.fullmatch(r'[0-9A-Fa-f]{16}', job) and int(job, 16) & gamedump.TITLE_NUMBER & ~0xFF == app & gamedump.TITLE_NUMBER & ~0xFF: app = int(job, 16)
    roots = [str(r) for r in gamedump.split_addons(app, dlc)]
    if identities is not None:
        identities.update({str(root): f'{tid:016X}' for tid, root in dlc.items()})
    if roots: print(f'split: program {app:016X} keeps shaders in its application\'s add-ons: {", ".join(roots)}', flush=True)
    return roots

def prefer_existing(results, dumps):
    """An earlier file found only by a new probe cannot replace an established copy, even a saved request,
    or introduce a new layout for an existing compute key. Keep the original order of all other results."""
    # A job gets new records only if no ordinary record in it survived. The tag follows the offset,
    # never part of a filename. It travels with the result through worker pipes and resume checkpoints.
    extra = {i for i, (_, uniq, _, _) in enumerate(results) if uniq and
             re.search(r'#FOUND@0x[0-9a-f]+(?:#var)?(?:#indexed(?:#unmarked)?|#unmarked)$', next(iter(uniq.values()))[0])}
    if not extra: return results
    maybe = {key for i in extra for key in results[i][1]}
    old = {key for i, r in enumerate(results) if i not in extra for key in r[1] if key in maybe}
    old.update(skey(c, code) for _, _, c, code in dumps)
    if not old: return results
    kept = list(results)
    for i in extra:
        rel, uniq, pr, status = results[i]
        keys = {k: v for k, v in uniq.items() if k not in old}
        kept[i] = rel, keys, {p for p in pr if all(k in keys for k in program_keys(p))}, status
    return kept

@unmarked.search()
def split_tables(results, big, files, dumps, J, common, zdicts, cache, targeted=False, archive_sizes=None):
    """Scans the jobs (results: main's, which come first) → the split's outputs, the tables as text: {'keys', 'order', 'rows', 'map', 'facts', 'pairs', 'pso', 'files', 'npairs', 'bad', 'summary'}.
    targeted: Fallback when a Unity serialized file wants a type tree, which a bundle the scan left out may lend"""
    keys = {}
    # First pass: every file; Unity bundles carry type trees, and the Shader trees are collected on the way. Second pass: Unity serialized files without type trees are scanned again with the borrowed trees
    with pool(J, common, {}, zdicts) as ex:
        n = len(big) + len(files)
        has_archives = archive_sizes and any(archive_sizes.get(id(j), 0) for j in big)
        archive_ex = split_config.PREPARE_SCAN.archive_workers(big, common, zdicts, cache) if split_config.PREPARE_SCAN and isinstance(ex, InProcess) and not has_archives else None
        with archive_ex or contextlib.nullcontext(ex) as bx:
            results += pooled(bx, big, n, cache=cache, archive_sizes=archive_sizes)
        close_paks()   # file workers run in other interpreters and cannot release the last archive held here
        # Verify a clean archive session before a stop in the loose files could force a full replay.
        # A later request opens a new session. Native and restarted decoders still need the final checks.
        if files and split_config.PREPARE_SCAN and sys.platform == 'android' and split_decoder._OODLE and not split_decoder._OOZ and not split_decoder._decoder_restarts and (rd := os.environ.get('DM_SPLIT_RESUME')):
            os.unlink(verify_decoder(rd))
        workers = split_config.PREPARE_SCAN.file_workers(files, common, zdicts) if split_config.PREPARE_SCAN and isinstance(ex, InProcess) else None
        with workers or contextlib.nullcontext(ex) as fx:
            loose = pooled(fx, files, n, len(big), chunk=16, cache=cache, after_archives=has_archives)
        if split_config.PREPARE_SCAN: split_config.PREPARE_SCAN.remember(files, loose)
        results += loose
    stage('sorting the shaders found')
    trees, defer = {}, []
    for rel, uniq, pr, extra in results:
        if extra == 'defer': defer.append(rel)
        elif isinstance(extra, dict): trees.update(extra)
    # targeted, the second pass is tried too (Fire Emblem Engage's Unity default resources borrow a tree the targeted bundles or KNOWN_TREES hold: the targeted scan used to be
    # abandoned for all 206,874 files); only a file still without a tree falls back, and the tables are compared with the profile's afterwards as always (profile_differs)
    if defer:
        # a hash no bundle supplied takes the layout unityfs.py has for it (KNOWN_TREES); only here, so files a bundle lends a tree to keep their place in the tables (Ace Attorney's built-ins)
        import unityfs
        for k in unityfs.KNOWN_TREES: trees.setdefault(k, unityfs.known_tree(*k))
        byrel = {r: p for p, r in files}
        jobs = [(byrel[r], r) for r in defer]
        with pool(J, common, trees, zdicts) as ex:
            if isinstance(ex, InProcess): again = [scan_files.scan_file(j) for j in jobs]
            else:
                scan = functools.partial(scan_batch_spilled, defer=split_config.GENERIC)
                again = [x if x is not None else scan_files.scan_file(j) for j, v in zip(jobs, ex.map(scan, [[j] for j in jobs])) for x in unspill(v)]
        for rel, uniq, pr, extra in again:
            if extra == 'defer' and targeted: raise Fallback(f'found Unity serialized files without type trees ({rel}), whose trees may come from files it left out')
            if extra == 'defer': red(f'{rel}: Unity serialized file without type trees, and no bundle has a Shader type tree of the same hash to borrow')
        results = [r for r in results if r[3] != 'defer'] + again
    if split_config.GENERIC: results = prefer_existing(results, dumps)
    if dumps:
        have = {k for _, uniq, _, _ in results for k in uniq}
        # A file beats its saved copy, but a different captured workgroup is another input.
        need = {skey(c, code) for _, st, c, code in dumps if split_config.GENERIC and st == 'cs' and nvn2_ctl(c)}
        layouts = collections.defaultdict(set)
        for _, uniq, _, _ in results:
            for k in need.intersection(uniq):
                v = uniq[k]
                if v[1] == 'cs': layouts[k].update(v[5] if len(v) > 5 else (compute_layout(v[2]),))
        pairs = var_pairs(dumps)   # (also of shaders a file holds: the game made the program)
        dumps = [d for d in dumps if (k := skey(d[2], d[3])) not in have
                 or (k in layouts and d[1] == 'cs' and compute_layout(d[2]) not in layouts[k])]
        results.append(('nvn_shdump', last_entries(dumps), pairs, {}))
    bad = [extra[1] for *_, extra in results if isinstance(extra, tuple) and extra[0] in ('unreadable', 'file-limit') for _ in range(extra[2] if len(extra) > 2 else 1)]
    generic = [extra[1] for *_, extra in results if isinstance(extra, tuple) and extra[0] == 'generic']   # files whose reader stopped, read by the generic finder instead (scan_file)
    scanned = {r for _, r, *_ in big + files}
    holding = list(dict.fromkeys(rel for rel, uniq, pr, _ in results if (uniq or pr) and rel in scanned))   # the files any shader was found in (DM_SPLIT_FILES), in scan order
    conflicts = set(); compute = {}
    zip_sources = {j[1] for j in big if len(j) > 2 and isinstance(j[2], tuple) and j[2][:1] == (ZIP,)}
    for rel, uniq, _, _ in results:
        zip_range = split_config.GENERIC and rel in zip_sources
        for key, v in uniq.items():
            if len(v) > 5:
                layouts = compute.setdefault(key, {})
                for copy in v[5].values(): collect_compute(layouts, copy)
                v = v[:5]
            if key in keys:
                old = keys[key]
                if old[4][0] != v[4][0]:
                    if not split_config.GENERIC or not ('#FOUND@' in old[0] or '#FOUND@' in v[0]): red(f'key {key} is the same but the control section or code area differs ({v[0]} / {old[0]})')
                    print(f'[RED] key {key}: found by its layout with other control or code bytes ({v[0]} / {old[0]}); that copy is left out', flush=True)   # gen_add's rule, across files
                    conflicts.add(key)
                    if '#FOUND@' not in old[0] or '#FOUND@' in v[0]: continue
                elif v[1] == old[1] == 'cs' and split_config.GENERIC and nvn2_ctl(v[2]):
                    if key not in compute and old[2] == v[2]:
                        if compute_rank(v[0]) < compute_rank(old[0]): keys[key] = v
                    else:
                        layouts = compute.setdefault(key, {})
                        collect_compute(layouts, old)
                        collect_compute(layouts, v)
                    continue
                # Match zip_shaders' structured-first rule across ranges of the same ZIP, including matching copies.
                elif not (old[0].startswith('/aoc/') and not v[0].startswith('/aoc/') or
                          zip_range and '#FOUND@' in old[0] and '#FOUND@' not in v[0] and old[0].startswith(f'/{rel}/')): continue
            keys[key] = v
    qualified = set()
    variants = resolve_compute(keys, compute, qualified, bad)
    per_src = collections.Counter(group(v[0]) for v in keys.values())
    # A later job can displace a shader. Only revise pairs in jobs that lost a copy. Another observation of
    # the same pair with matching bytes still counts, once per source file even across multiple ZIP ranges.
    pairs = set(); source_pairs = collections.Counter(); stage_programs = collections.Counter()
    for _, parts in itertools.groupby(sorted(results, key=lambda r: r[0]), key=lambda r: r[0]):
        observed = set(); programs = set()
        for _, uniq, pr, extra in parts:
            if conflicts:
                lost = {k for k in conflicts & uniq.keys() if k not in keys or uniq[k][4][0] != keys[k][4][0]}
                if lost:
                    pr = {p for p in pr if lost.isdisjoint(program_keys(p))}
                    if isinstance(extra, tuple) and extra[0] == 'zip_pairs':
                        for p in extra[1]:
                            if all(k[0] in keys and keys[k[0]][4][0] == k[1] for k in program_keys(p)):
                                pr.add(tuple(k[0] if isinstance(k, tuple) else k for k in p))
            if pr:
                for p in pr:
                    if len(p) == 5: programs.add(p); continue
                    pairs.add(p)
                    if len(p) == 2: observed.add(p)
                    elif p[2:] in (('bahs',), ('mesh',), ('play',)): observed.add(p[:2])   # (a mesh shader stands in the vertex shader's column)
        if observed: source_pairs.update(observed)
        if programs: stage_programs.update(programs)
    del results
    mesh_pairs = {x for x in pairs if x[2:] in (('mesh',), ('task',))}; pairs -= mesh_pairs
    pairs = {x for x in pairs if x[2:] != ('play',)}   # (counted above; the padding tables stay as they were)
    prog = {(a, b) for a, b, *t in pairs if t} - pairs; pairs = {x for x in pairs if len(x) == 2}
    sp, cover = separable_pairs(keys); pairs |= sp
    if cover: print(f'single-stage programs: {len({v for v, _ in sp}):,} vertex shaders are paired with a cover of {len(cover)} pixel shader(s) ({" ".join(cover)})')
    fit = fitting_pairs(keys) - source_pairs.keys()
    if fit: print(f'single-stage programs: {len(fit):,} pairs that fit, for the parts made before play'); source_pairs.update(fit)
    order = sorted(keys, key=lambda k: (group(keys[k][0]), keys[k][0], k))   # the same input gives byte-identical output
    for key in order:
        if keys[key][4][1]: red(f'key {key}: {keys[key][4][1]}')
    recs = collections.Counter(); rows = []; facts = {}; stat = collections.Counter(); rejected = {}
    for key in order:
        where, st, ctl, code, _ = keys[key]
        name = f'{st}_{group(where)}.bin'
        rows.append((name, recs[name], STAGE_NAME[st], key, where)); recs[name] += 1; stat[st] += 1
        if st == 'cs':
            # NVN2: the thread group at +0x58 (32 1 1 in Donkey Kong Bananza's effects); shared memory taken from +0x64, not yet seen nonzero (unverified)
            facts[key] = compute_facts(ctl)
            if not all(facts[key]['local']): red(f'compute shader {key}: control +{0x58 if nvn2_ctl(ctl) else 0x748:#x} thread group is 0 ({where})')
        if st in ('ts', 'ms'): facts[key] = mesh_facts(key, st, ctl, code, keys, mesh_pairs, rejected)
    kinds = ' / '.join(k for k, hit in (('BNSH / BAHS', any('#BNSH@' in r[4] or '#BAHS@' in r[4] for r in rows)), ('Unity Shader', any('#var' in r[4] and '#PMAP@' not in r[4] and '#BNSH@' not in r[4] and '#MSHD#' not in r[4] and '#SDF#' not in r[4] and '#GLSLC@' not in r[4] and '#SNVN@' not in r[4] and '#FOUND@' not in r[4] for r in rows)),
                                        ('Retro Studios SNVN', any('#SNVN@' in r[4] for r in rows)), ('generic program finder', any('#FOUND@' in r[4] for r in rows)),
                                        ('phx PMAP', any('#PMAP@' in r[4] for r in rows)), ('MSHD', any('#MSHD#' in r[4] for r in rows)), ('GLSLC', any('#GLSLC@' in r[4] for r in rows)), ('RE Engine SDF', any('#SDF#' in r[4] for r in rows)),
                                        ('MT Framework SPK', any('#MTSPK@' in r[4] for r in rows)), ('MonoGame MGFX', any('#MGFX@' in r[4] for r in rows)),
                                        ('PlatinumGames shader objects', any('#PGSO' in r[4] for r in rows)),
                                        ('Snowdrop shader objects', any('#SNOWDROP@' in r[4] for r in rows)),
                                        ('Needle', any('#NEEDLE@' in r[4] for r in rows)),
                                        ('Unreal Engine shader code archives', any('#UE' in r[4] for r in rows))) if hit)
    tmap = (f'# kind: evidence  {NOTE} ({kinds} in RomFS + main) → control section + code area keys (prepare/shaders/shader_split.py)\n'
            '# column 5 records where each key first appears; no PC shader pairing supplied\n'
            'package\tindex\tstage\tdm_ctl_sha16\tsource\n' + ''.join('\t'.join(map(str, r)) + '\n' for r in rows))
    # Hand-written facts the machine code cannot give (the profile's shader_facts_manual.tsv, same row format) are merged over the generated ones, so the table stays reproducible
    manual = split_config.GAME.table('shader_facts_manual.tsv')
    if os.path.exists(manual):
        for ln in open(manual):
            if ln.strip() and not ln.startswith('#'): k, v = ln.rstrip('\n').split('\t', 1); facts[k] = {**facts.get(k, {}), **json.loads(v)}
    tfacts = ('# Answer table for translation queries (generated by prepare/shaders/shader_split.py, do not edit): key <TAB> fact JSON. No PC shader pairing supplied: only the thread group / shared memory of compute shaders (taken from the control section); other queries get the translator defaults\n'
              + ''.join(k + '\t' + json.dumps(facts[k], sort_keys=True, separators=(',', ':')) + '\n' for k in sorted(facts)))
    tpairs = ('# kind: evidence  vertex / pixel shader pairs within BNSH variations (generated by prepare/shaders/shader_split.py, do not edit): vertex key <TAB> pixel key\n'
              + ''.join(f'{a}\t{b}\n' for a, b in sorted(pairs)))
    tpso = ('# kind: evidence  supplemental vertex / pixel shader pairs (BAHS program variations and legacy Unity pass-input covers) for vertex output padding and the pipeline prebuild (generated by prepare/shaders/shader_split.py, do not edit): vertex key <TAB> pixel key\n'
            + ''.join(f'{a}\t{b}\n' for a, b in sorted(prog - pairs)))
    summary = (f'shaders: {len(rows)} (' + ', '.join(f'{STAGE_NAME[s]} {n}' for s, n in sorted(stat.items())) + '); sources ' + ', '.join(f'{g} {n}' for g, n in per_src.most_common())
               + f'; compute shader answers {len(facts)} rows')
    # Count only layouts still absent after manual facts. Keep reasons out of shader inputs and cache keys.
    missing = collections.Counter(reason for k, reason in rejected.items() if not facts[k].get('mesh'))
    if missing:
        summary += '; missing layouts ' + ', '.join(f'{STAGE_NAME[st]} {reason} {n}' for (st, reason), n in sorted(missing.items()))
    if variants: summary += f'; structured readers resolved {len(variants)} NVN2 compute layout conflicts'
    if qualified: summary += f' ({len(qualified)} distinct layout keys)'
    tfiles = ('# kind: evidence  the RomFS files the split found shaders in, first appearances or not (generated by prepare/shaders/shader_split.py with DM_SPLIT_FILES, do not edit): '
              'the targeted split reads these and the files shader_map.tsv names\n' + ''.join(r + '\n' for r in holding))
    return {'keys': keys, 'order': order, 'rows': rows, 'map': tmap, 'facts': tfacts, 'pairs': tpairs, 'pso': tpso, 'source_pairs': source_pairs, 'files': tfiles, 'npairs': len(pairs), 'bad': bad, 'generic': generic, 'summary': summary,
            'stage_programs': stage_programs, **({'compute_variants': variants, 'layout_keys': qualified} if variants else {})}

# How source-programs.tsv is made: raise it when a change finds other pairs, and a prepared game's files are searched again for them, its shaders kept (ShaderLibs.PAIRS_RULE, the same number).
# 1 (no file beside the list) the files' own programs, 2 Unity before 2019.3 (unity_play_pairs), 3 every pair that fits where the files name none (fitting_pairs), 4 layout-shaders.tsv
# 5 stage-programs.tsv, only for libraries with geometry or tessellation
SOURCE_PAIRS_RULE = 5

def layout_shader(where):
    """Whether a shader is one of the console's 2D layout library (menus, text, the picture over the scene), by where the split found it: a layout archive, or the library's built-in
    BNSH in main. That library sets NVN's alpha test per material, which other shaders are not drawn with: 0.4 % of the pixel shaders of 149 games, in 39 of them"""
    w = where.lower()
    return w.startswith('main#bnsh') or '.blarc' in w or 'bgsh/' in w or '/layout' in w

def write_outputs(t, pkg, mapout, factsout, pairsout, psopairsout, report_bad=True):
    """The package (each record written as it is made: the package is never in memory whole) and the tables of split_tables"""
    bad = t['bad']
    if bad and report_bad: print(f'[RED] {len(bad)} file(s) could not be read, their shaders are left out (first: {bad[0]})', flush=True)
    for why in bad: print(f'unreadable: {why}', flush=True)
    if t.get('generic'): print(f'[RED] {len(t["generic"])} file(s) whose reader stopped were read by the generic program finder instead (first: {t["generic"][0]})', flush=True)   # each one, also those a resumed split kept: the phone's shaders step says why the map differs (PackService.splitMatchesProfile)
    keys = t['keys']
    qualified = t.get('layout_keys', ())
    os.makedirs(pkg, exist_ok=True)
    for f in os.listdir(pkg):
        if f.endswith('.bin'): os.unlink(os.path.join(pkg, f))
    outs = {}; kept = 0
    try:
        for (name, *_), key in zip(t['rows'], t['order']):
            v = keys[key]
            whole = v[4][2]
            if name not in outs: outs[name] = open(os.path.join(pkg, name), 'wb')
            outs[name].write(package_record(v[2], entry_code(v), key in qualified) if whole else EMPTY_RECORD); kept += whole
    finally:
        for f in outs.values(): f.close()
    # Every pair, the most used first (made before play: DM_VK_PARTS; a start checks the first 128). Ties keep one order across parallel splits.
    programs = sorted(((pair, count) for pair, count in t['source_pairs'].items()
                       if all(keys[key][4][2] for key in pair)), key=lambda item: (-item[1], item[0]))
    with open(os.path.join(pkg, 'source-programs.tsv'), 'w', encoding='ascii', newline='\n') as f:
        for (vs, fs), files in programs: f.write(f'{vs}\t{fs}\t{files}\n')
    with open(os.path.join(pkg, 'stage-programs.tsv'), 'w', encoding='ascii', newline='\n') as f:
        for program, files in sorted(t['stage_programs'].items(), key=lambda item: (-item[1], item[0])):
            if all(k in keys and keys[k][4][2] for k in program_keys(program)):
                f.write('\t'.join((*program, str(files))) + '\n')
    with open(os.path.join(pkg, 'source-programs.rule'), 'w', encoding='ascii', newline='\n') as f: f.write(f'{SOURCE_PAIRS_RULE}\n')
    # The movie library's enhancement network (ndve_shaders): the Vulkan replay leaves these out (vka_is_ndve_key), known by the pack they came from in every game
    with open(os.path.join(pkg, 'film-networks.tsv'), 'w', encoding='ascii', newline='\n') as f: f.write(''.join(f'{k}\n' for k in t['order'] if '#NDVE' in keys[k][0]))
    # The pixel shaders whose parts are made for every comparison of the alpha test before play (vka_psoparts.c): a material's comparison is in no table of the shaders
    with open(os.path.join(pkg, 'layout-shaders.tsv'), 'w', encoding='ascii', newline='\n') as f: f.write(''.join(f'{k}\n' for k in t['order'] if keys[k][1] == 'ps' and layout_shader(keys[k][0])))
    sel = os.path.join(pkg, 'selected.txt')   # the keys whose code the package holds (DM_SPLIT_SELECTED): the phone's shaders step splits again when its selection needs others
    if split_config.KEEP is not None:
        with open(sel, 'w', encoding='utf-8', newline='\n') as f: f.write(''.join(k + '\n' for k in sorted(split_config.KEEP)))
    elif os.path.exists(sel): os.unlink(sel)
    if split_config.KEEP is not None: print(f'package: the code of {kept:,} of {len(t["rows"]):,} shaders (DM_SPLIT_SELECTED: the profile\'s shader_seen.tsv and their pixel shaders); the others are empty records', flush=True)
    for path, text in ((mapout, t['map']), (factsout, t['facts']), (pairsout, t['pairs']), (psopairsout, t['pso']), (os.environ.get('DM_SPLIT_FILES'), t['files'])):
        if path:
            with open(path, 'w', encoding='utf-8', newline='\n') as f: f.write(text)   # the same bytes on every system (Windows: no CR LF, no cp1252)
    print(t['summary'] + (f'; variation pairs {t["npairs"]}' if pairsout else ''))

if __name__ == '__main__':
    import nso
    try: main()
    except nso.Error as e: red(str(e))   # a damaged code module
