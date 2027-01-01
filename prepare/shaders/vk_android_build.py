#!/usr/bin/env python3
# The Android shader library: original Switch shaders → SPIR-V for Vulkan 1.3. The translator (dmsh_xlate_bin, checked against dmsh_chain.lock) gets each shader's job
# (shader_job.py) with the answers of this target (ANSWERS: 64-lane subgroups, aligned storage buffer bindings, geometry passthrough by the shader). Then (platform/android/SHADERS.md)
# the bindings are renumbered (runtime/gpu/dmsh_abi_vk.h), vertex outputs start as (0, 0, 0, 1) plus the outputs the paired pixel shaders read, and come a GL-depth constant for
# the last pre-raster stages, the alpha test constant and the integer-output / dual-source modules of pixel shaders, the viewport mask of emulated passthrough kept in the shader,
# reflection from the SPIR-V, every module checked by spirv-val --target-env vulkan1.3, and one library file the replay (runtime/vulkan) maps.
# A change of what this makes of a shader needs a new DM_SHADERS_VERSION (versions.h; ./check tells).
# Usage: vk_android_build.py --target vulkan <Switch package dir> <output cache dir> [key...]   (no keys = all; output in <output cache dir>/v-<DM_SHADERS_VERSION>/)
#        vk_android_build.py --check <dmsh_vk.lib>   read a library back as the replay does and run spirv-val on every module it holds
# Environment: DM_GAME (required), XLATE (default the in-repo dmsh_xlate_bin), SPIRV_VAL (default spirv-val on PATH), J (concurrency, default 8), WORK (temporary folder),
#   DMSH_VK_LOOSE=1 also writes each module as spv/<key>[_gl].spv beside the library (for spirv-dis)
#   XLATE / SPIRV_VAL naming a shared library (.so / .dylib) call it in this process through ctypes instead of starting a program (the phone): XLATE the
#   translator's libdmsh_xlate (dmsh_xlate_android, export dmsh_xlate_main), SPIRV_VAL SPIRV-Tools' libSPIRV-Tools-shared (spvValidateWithOptions, Vulkan 1.3 environment)
#   DMSH_VK_RESULTS the result folder (default <output>/v-<V>/results), DMSH_VK_BATCH shaders per translator call (default 64), DMSH_VK_PROGRESS a file the progress is also
#   written to (JSON, replaced by rename), DMSH_VK_KEEP=0 deletes the result folder once the library is written, DMSH_VK_XLATE_J translator calls at once (default 1
#   for the library form, J for the program), DMSH_VK_REQUIRE_ALL=1 writes no library unless every shader built (exit 1; a key list's build too). A shader the package does not hold stops
#   the build (another game version's split) unless DMSH_VK_REQUIRE_ALL=0 (the phone's Try anyway): then it is left out and counted in one [RED] line (open_packs)
#   DMSH_VK_PARTIAL=1 with DMSH_VK_REQUIRE_ALL=1: shaders that do not build no longer keep the others from the library. They are listed in <output>/v-<V>/failed.tsv (key,
#   stage, status, error). When none builds, the tools are at fault and no library is written
#   DMSH_VK_LIVE=1 publishes the layer as its requested programs finish, in groups of DMSH_VK_LIVE_GROUP new shaders (default: twice the worker count, at least 2, doubling after each group up to four times that)
# Resumable: each shader's result (its modules, compressed, and its reflection) is one file <results>/<key>.r, written to a temporary name and renamed, stamped with
#   the shaders version, the profile inputs digest, the validator's version and the key; a rerun skips every key with a valid result (a killed build resumes; a later build of the same version is a cache hit)
#   and the library is written from the result files. Pixel shaders go first; the vertex shaders' padding reads their inputs from the pixel shaders' results.
#   Progress lines on stdout: "progress <done> <total> <stage>" (stage translate, library, done); the total is the shader count from the profile's shader_map.tsv, known
#   before any translation
# The package: each shader is read from the record the profile's shader_map.tsv names, once its hash (shader_program.py skey) is checked to be the key; a record that is not
#   (a package of another split: the map's numbering depends on what was scanned, base, update and DLC RomFS) is looked up by its key in the package's files of its stage,
#   and a key the package does not hold stops the build before any translation (locate)
# Output: dmsh_vk.lib (the library), index.json (the same reflection as JSON, for tools), inputs.tsv (game and profile inputs),
#   _vk_build.json (each key's status), and a summary on stdout: counts, failure reasons, what the device must support
import os, shutil, sys, tempfile, time
START = time.monotonic()
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
from spv_module import _words
from vk_batch import bind_batch
from vk_package import _rec, bind_package, close_packs, open_packs
from vk_publish import bind_publish, publish
from vk_results import ResultCut, bind_results, read_result, result_path
from vk_resume import resume
from vk_schedule import bind_schedule, read_results, translate_keys, translate_live
from vk_state import progress, setup
from vk_tools import SpirvValLib, spirv_validator
from vk_workers import bind_workers, close_pool, run_worker, stopped
from vk_writer import bind_writer, check_library


if __name__ != '__main__': raise ImportError('vk_android_build.py is a script')
argv = sys.argv[1:]
if len(argv) == 2 and argv[0] == '--check':
    _bad = check_library(argv[1], spirv_validator(os.environ.get('SPIRV_VAL') or shutil.which('spirv-val') or sys.exit('[RED] no spirv-val')), int(os.environ.get('J', '8')))
    for _b in _bad[:20]: print('[RED] ' + _b)
    sys.exit(1 if _bad else 0)
if len(argv) < 4 or argv[0] != '--target' or argv[1] not in ('vulkan', 'android'): sys.exit(__doc__ or 'usage: vk_android_build.py --target vulkan <package dir> <output cache dir> [key...]')
dm_dir, cache_root, want = argv[2], argv[3], set(argv[4:])

WORKER = globals().get('VK_BUILD_WORKER')
setup(dm_dir, cache_root, want, WORKER, globals().get('_split_scope'))
from vk_state import BATCH, DONE, NJ, ORDER, PS_INPUTS, RAW, RES, TOTAL, VALIDATE, XLATE_GATE, XLATE_LIB, keys, out as out   # prepare_shaders.py also reads out, RAW and keys from this run

bind_results()
if WORKER: run_worker(WORKER)

_expected = globals().get('PREPARE_HASHES') if not RAW else None
checkpoint = globals().get('_split_library') if not (RAW or want) else None
release = globals().get('_release_split_result')
LIVE = os.environ.get('DMSH_VK_LIVE') == '1' and os.environ.get('DMSH_VK_REQUIRE_ALL') != '1'   # a strict build may only publish after its failures are checked
heads, REUSED, written, resuming = resume(_expected, checkpoint, release, LIVE)
if LIVE:
    available = {}
    for k, inputs in list(heads.items()):
        try: available[k] = read_result(k, in_memory=True)
        except ResultCut:   # cut since result_file: schedule it with its program, so a vertex still waits for all its pixels
            print(f'[RED] {result_path(k)} is cut short: translated again', flush=True)
            del heads[k]; REUSED.discard(k); continue
        if inputs is not None: PS_INPUTS[k] = set(inputs)
todo = [] if resuming else [k for k in ORDER if k not in heads]
del heads
TOTAL[0] = len(keys) - len(REUSED); DONE[0] = TOTAL[0] - len(todo)
print(f'translating {len(todo)} shaders of {len(keys)} ({len(keys) - len(todo)} already in {RES}' + (f', {len(REUSED)} of them kept from an older library' if REUSED else '')
      + f'; {NJ} at a time, {BATCH} a translator call)', flush=True)
if _words is None: print('slower: no _dmsh_spv made from this spv_words.c, so Python changes the shaders by itself', flush=True)
progress('translate')
_wk = os.environ.get('WORK')
if _wk: w = tempfile.mkdtemp(prefix='dmshvk_', dir=_wk)
else:   # in the result folder: a killed build's leftovers go with the next run
    w = os.path.join(RES, '.work'); shutil.rmtree(w, ignore_errors=True); os.makedirs(w)
# DMSH_VK_PROCS worker interpreters (default 1: this process's threads only). Workers need the library forms of the translator and the validator: a sub-interpreter
# may not start programs. Each worker runs J / PROCS threads (at least one)
PROCS = max(1, int(os.environ.get('DMSH_VK_PROCS') or '1'))
if PROCS > 1 and not (XLATE_LIB and isinstance(VALIDATE, SpirvValLib)):
    print(f'DMSH_VK_PROCS={PROCS}: the translator or the validator is a program, which a worker interpreter cannot start: threads of this process only', flush=True); PROCS = 1

bind_package()
bind_batch(w, _rec, stopped, XLATE_GATE)
bind_workers(__file__, w, PROCS)
bind_writer()
bind_schedule(START, PROCS, globals().get('VK_BUILD_ORDER'))
bind_publish()

try:   # the package descriptors are closed however the translation ends (the phone runs this in a long-lived interpreter)
    found = open_packs(todo) if todo else []
    if LIVE:
        translate_live(found, available)
    else:
        if found: translate_keys(found)
        available = {k: (k, 'ok', '', None) for k in ORDER} if resuming else read_results(ORDER)
    results = [available[k] for k in ORDER]   # the index, status and summary keep the ordinary build's order
    del available
finally:
    close_pool(); close_packs()
shutil.rmtree(w, ignore_errors=True)
FAILED, _hashes = publish(results, REUSED, checkpoint, resuming, written, LIVE, found, release,
                          layer=globals().get('VK_BUILD_ORDER') is not None)
