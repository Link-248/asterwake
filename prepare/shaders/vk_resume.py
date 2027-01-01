"""Recover split checkpoints and reuse matching entries of older libraries."""
import collections, os, struct, time
import shader_library
from shader_library import VK
from vk_results import _tmp_owner_gone, result_file, result_path, split_files, sync_results, write_result
from vk_state import stage, zstd


# ---- entries of older libraries (platform/android/SHADERS.md#delta-updates). Prepare knows the hash of the entries whose inputs did not change (PREPARE_HASHES, prepare_shaders.py). An
# entry of an older library of this game with that hash is reused as it is (a result file that names its library), and only the other shaders are translated.
def older_libraries(cache_root, out, GAME):
    """The libraries entries may be taken from: DMSH_VK_DELTA_FROM (paths separated by os.pathsep, each a dmsh_vk.lib, a v-<V> folder or a folder of them; the app passes
    the pack's shaders/), else the other v-<V> folders of the output's cache folder; only libraries of this game in a format this tool reads, newest first"""
    roots = [p for p in os.environ.get('DMSH_VK_DELTA_FROM', '').split(os.pathsep) if p] or [cache_root]
    files = []
    for r in roots:
        if os.path.isfile(r): files.append(r); continue
        if os.path.isfile(os.path.join(r, VK['LIB_FILE'])): files.append(os.path.join(r, VK['LIB_FILE'])); continue
        try: subs = os.listdir(r)
        except OSError: continue
        files += [os.path.join(r, n, VK['LIB_FILE']) for n in subs if n.startswith(VK['DIR_PREFIX']) and os.path.isfile(os.path.join(r, n, VK['LIB_FILE']))]
    libs = []
    for f in sorted(set(os.path.realpath(f) for f in files)):
        if os.path.dirname(f) == os.path.realpath(out): continue   # this version's own library (an earlier run's): its entries are results already
        try: L = shader_library.Library(f)
        except (OSError, ValueError, struct.error) as e: print(f'delta: {f} skipped: {e}', flush=True); continue
        if L.game != GAME.id: L.close(); continue
        libs.append(L)
    return sorted(libs, key=lambda L: -os.stat(L.path).st_mtime)


def unplaced_image(entry, binds):
    """A compute shader with an image the translator tied to no slot (vka_shlib.h vka_shlib_unplaced_image): what it writes there is lost. A newer translator may place it, so
    an older library's is never kept"""
    size = VK['BIND_SIZE']
    return entry[16] == VK['STAGE_CS'] and any(binds[i] == VK['KIND_IMG'] and binds[i + 5] & VK['BF_NOSLOT'] for i in range(0, len(binds), size))


def resume(_expected, checkpoint, _release_split_result, live=False):
    from vk_state import GAME, INPUTS, NJ, PAIRS, RES, STAGE_OF, VAL_ID, VKV, _split_scope as _scope, cache_root, keys, out, want
    for _n in os.listdir(RES):   # what a killed or stopped build left: unfinished result files (a stop while a delta keeps shaders leaves one per kept shader).
        # A build of a key list may run beside a full one: then only the files of no running build go
        if _n.endswith('.tmp') and (not want or _tmp_owner_gone(_n)):
            try: os.unlink(os.path.join(RES, _n))
            except OSError: pass
    heads, REUSED, _cut = {}, set(), []
    if checkpoint: checkpoint.start((VKV, INPUTS, VAL_ID))
    if _scope: _saved = split_files(RES, out, checkpoint)
    for k in keys:
        if _scope and k not in _saved: continue
        h, c = result_file(result_path(k), _scope)
        if h:
            # A full build reads inputs only for the vertices still to translate.
            heads[k] = h['ps_inputs'] if live else None
            if h.get('reused'): REUSED.add(k)
        elif c: _cut.append(k)
    if _scope:
        # A vertex translated without a failed pixel lacks its padding. Rebuild both on Retry.
        for k in list(heads):
            if STAGE_OF[k] == 'vs' and any(p in STAGE_OF and p not in heads for p in PAIRS.get(k, ())):
                del heads[k]
                REUSED.discard(k)
        for k in _saved - heads.keys(): _release_split_result(result_path(k))
        del _saved
    if _cut: print(f'[RED] {len(_cut)} result files are cut short (from {_cut[0]}, a stop that storage did not keep whole): translated again', flush=True)
    # A sealed output from this strict job wins over all earlier entry receipts.
    written = os.path.join(out, VK['LIB_FILE'])
    resuming = checkpoint and not heads and (checkpoint.expected is not None or checkpoint.matches(written))
    if resuming: _expected = None
    if _expected:
        _cand = [k for k in keys if k in _expected and k not in heads]
        if _cand: stage('looking for shaders the older library already has')
        _libs = older_libraries(cache_root, out, GAME) if _cand else []
        def _reuse(k):
            L, ent, errs = shader_library.find_entry(k, _expected[k], _libs, zstd)
            if L is None: return k, None, '; '.join(errs) or None, None
            _, e, b, c1, mods = ent
            if unplaced_image(e, b): return k, None, None, None
            refl = {'stage': STAGE_OF[k], 'reused': L.version, 'lib': {'entry': shader_library.zeroed(e).hex(), 'binds': b.hex(), 'c1': c1.hex()}}
            return k, L.version, None, write_result(k, 'ok', '', (refl, [(v, size, bytes(st), codec, None) for v, size, st, codec in mods]), None, sync=False)
        _from, _kc, _tmps = collections.Counter(), [k for k in _cand if any(k in L.index for L in _libs)], []
        # 'progress <n> <of> keep' at most twice a second: the kept shaders are no part of the translation's total, and without these lines the phone's card stood at
        # its first count for as long as the older library's entries took to be written out
        _shown, _n = time.monotonic(), 0
        try:
            for k, v, err, tmp in shader_library.map_entries(_reuse, _kc, NJ):
                _n += 1
                if time.monotonic() - _shown >= 0.5 or _n == len(_kc): print(f'progress {_n} {len(_kc)} keep', flush=True); _shown = time.monotonic()
                if err: print(f'[RED] delta: {k}: the older library\'s entry cannot be read ({err}): translated', flush=True)
                if v:
                    _from[v] += 1; REUSED.add(k); _tmps.append((tmp, k))
                    heads[k] = None
            if _tmps: stage(f'saving the {len(_tmps):,} kept shaders to storage')
            sync_results(_tmps)
        finally:
            for L in _libs: L.close()
        if not _libs and not REUSED: print('delta: no older library of this game: a full build', flush=True)
        else: print(f'delta: {len(REUSED)} of {len(keys)} shaders kept (' + (', '.join(f'from v-{v}: {n}' for v, n in _from.most_common()) or 'by an earlier run of this build')
                    + f'); {len(keys) - len(REUSED)} to translate, {sum(1 for k in keys if k not in heads)} of them left', flush=True)
    return heads, REUSED, written, resuming
