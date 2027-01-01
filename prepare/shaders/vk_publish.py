"""Publish the library, index, status, stamp and build summary."""
import collections, json, os, re, shutil, sys
import dmsh_chain, dmsh_abi as abi, shader_library
from shader_library import VK
from vk_layout import KIND, KIND_NUM
from vk_results import refl_of, report_failures
from vk_schedule import live_published
from vk_state import ANSWERS, progress, stage, zstd
from vk_writer import write_library


def bind_publish():
    global GAME, INPUTS, NJ, RES, STAGE_OF, VKV, keys, out, want
    from vk_state import GAME, INPUTS, NJ, RES, STAGE_OF, VKV, keys, out, want


# The translator's own messages (dmsh_xlate Log) that mean an instruction or a read was left out: the shader is made all the same and may draw wrongly. Its other messages say how it
# solved something, and attribute 0x5C is the shading rate a vertex shader may name (Mesa: NAK_ATTR_VPRS_TABLE_INDEX): without it every pixel is shaded
GAP = re.compile(r'translator: (?!Attribute offset 0x5C )(.*(?:not implemented|[Uu]nimplemented|not valid|not supported|[Uu]nsupported|Invalid|Unknown|Failed to|No enough|dropped|will be removed).*)')
def gaps_of(notes): return {re.sub(r' at 0x[0-9A-F]+| \(0x([0-9A-F]{4})[0-9A-F]{12}\)', lambda a: f' ({a[1]}...)' if a[1] else '', m[1]) for m in map(GAP.match, notes) if m}   # one a shader and kind


def failure_reason(text):
    """Keep the instruction in the build summary just as in the startup summary."""
    return re.sub(r'(\bAmpere (?:instruction )?[0-9a-f]{3} at )?0x[0-9a-fA-F]+|\b(?:[0-9a-f]{16}){1,2}\b|%?\b\d+\b', r'\1#', text)


def reflection_counts(results):
    # The reflections made here (a kept entry's is in the older library), counted one at a time: as a list, a large game's (StoredRefl) would all be in memory again
    S, fl, var, caps, exts, kinds, dr, hm, bad_nr, bad_uk = collections.Counter(), *(collections.Counter() for _ in range(9))
    mx = collections.defaultdict(int); gaps = {}   # message: the shaders
    for r in results:
        if r[1] != 'ok': continue
        x = refl_of(r[3][0])
        if x.get('reused'): continue
        bs, c0 = x['bindings'], x['drv_reads'].get('0', {})
        for g in gaps_of(x.get('notes', ())): gaps.setdefault(g, []).append(r[0])
        S['ok'] += 1; S['gl_depth'] += bool(x['flags'] & VK['F_GL_DEPTH']); S['soft64'] += bool(x['flags'] & VK['F_SOFTFLOAT64'])
        fl.update(n for n, v in VK.items() if n.startswith('F_') and x['flags'] & v)
        var.update(x['variants']); caps.update(x['caps']); exts.update(x['exts']); hm.update(x['hmma_fns']); dr.update(x['drv_reads'].keys())
        kinds.update(KIND[b['kind']] + (('+' + KIND[b['skind']]) if b.get('skind') else '') for b in bs)
        mx[x['stage']] = max(mx[x['stage']], sum(1 for b in bs if b['set'] == VK['SET_DRAW']))
        _bad = [f"{KIND[b['kind']]} {b['name'][:28]}" for b in bs if b['flags'] & VK['BF_NOSLOT'] or b['kind'] == abi.KIND_UNKNOWN or b.get('skind') == abi.KIND_UNKNOWN]
        if any(b['flags'] & VK['BF_NOSLOT'] for b in bs): S['noreg'] += 1; bad_nr.update(_bad)
        if any(b['kind'] == abi.KIND_UNKNOWN or b.get('skind') == abi.KIND_UNKNOWN for b in bs): S['unk'] += 1; bad_uk.update(_bad)
        S['precise'] += x['precise']; S['precise_n'] += bool(x['precise'])
        S['c0_base'] += x['stage'] == 'vs' and abi.C0_BASE_INSTANCE in c0.get('offsets', ()); S['c0_dyn'] += bool(c0.get('dynamic'))
        S['f64'] += 'Float64' in x['caps']; S['vs_pad'] += bool(x['vs_pad']); S['vin'] += sum(1 for t in x['vin'].values() if t)
        S['hmma_lds'] += x.get('hmma_lds') or 0; S['hmma_lds_n'] += bool(x.get('hmma_lds')); S['lds'] += VK['MOD_SHUFFLE_LDS'] in x['variants']; S['lds_rows'] += VK['MOD_SHUFFLE_ROWS'] in x['variants']
    return S, fl, var, caps, exts, kinds, dr, hm, bad_nr, bad_uk, mx, gaps


# Take the summary before releasing results. A retry after the write needs only the library.


def write_status(results):
    try:
        with open(os.path.join(out, '_vk_build.json'), 'w') as f: f.write(json.dumps([{'key': k, 'st': st, 'err': e} for k, st, e, _ in results]))
    except PermissionError as e:
        if not os.environ.get('DMSH_VK_REQUIRE_ALL'): raise   # shader_layer.py reads it: without it every shader made during play would count as failed
        print(f'the list of results was not written: {e}', flush=True)


def publish(results, REUSED, checkpoint, resuming, written, LIVE, found, release, *, layer=False):
    progress('library')
    _bad = [r for r in results if r[1] != 'ok']
    FAILED = set()   # the shaders left out of a strict build's library (DMSH_VK_PARTIAL)
    _record = os.path.join(out, 'failed.tsv')   # beside the library it is of: ShaderLibs.failed counts its rows, pack_android.py copies it
    if not layer and os.path.exists(_record): os.unlink(_record)   # shader_layer.write_failed merges this batch with earlier failures
    if _bad and os.environ.get('DMSH_VK_REQUIRE_ALL') == '1':   # the phone's job: a library without every shader must not pass as finished
        # a key list (a profile's selected set, shader_seen.tsv) too: the card said Ready with 3,384 of Pokopia's 8,157 failed (docs/reference/shaders.md, A library with failed
        # shaders passed as finished)
        for lvl, n in collections.Counter(r[1] for r in _bad).items():
            # Two failures in one stage are common. Keep both keys in the phone's Details.
            examples = []
            for key, status, error, _ in _bad:
                if status == lvl:
                    examples.append(f"{key}: {' '.join(error.split())[:180]}")
                    if len(examples) == 2: break
            print(f'[RED] {lvl}: {n} shaders, e.g. ' + ', '.join(examples), flush=True)
        if _bad: report_failures(_bad)
        if _bad and (os.environ.get('DMSH_VK_PARTIAL') != '1' or len(_bad) == len(results)): sys.exit(f'[RED] {len(_bad)} of {len(results)} shaders did not build: no library written (DMSH_VK_REQUIRE_ALL)')
        if _bad:   # a game that can still ask for them in play: the others need not wait. The app counts these rows and tells the player
            with open(_record, 'w', encoding='utf-8') as f:
                for key, status, error, _ in _bad: f.write('\t'.join((key, STAGE_OF[key], status, ' '.join((error or '').split())[:400])) + '\n')
            FAILED.update(r[0] for r in _bad)
            print(f'[RED] {len(_bad)} of {len(results)} shaders did not build: the library is written without them (listed in failed.tsv)', flush=True)
    if not want:
        for n in os.listdir(out):
            if n == 'spv': shutil.rmtree(os.path.join(out, n))


    release = release if not want and not LIVE and os.environ.get('DMSH_VK_LOOSE') != '1' else None
    if resuming:
        lib, size = written, os.path.getsize(written)
    else:
        counts = reflection_counts(results) if release else None
        lib, size = write_library(results, release, checkpoint if release and all(row[1] == 'ok' for row in results) else None)
    if LIVE: live_published(results, len(found), len(found))
    if os.environ.get('DMSH_VK_LOOSE') == '1':
        os.makedirs(os.path.join(out, 'spv'), exist_ok=True)
        for key, st, _, r in results:
            if st == 'ok':
                for variant, _, _, _, data in r[1]: open(os.path.join(out, 'spv', key + (f'_{variant}' if variant else '') + '.spv'), 'wb').write(data)
    # index.json is for a computer's tools: a phone has none, and one with its games on a memory card could not write it (EPERM)
    if not release and sys.platform != 'android':   # the temporary split is packed from the binary and its stamp, never the tools' reflection index
        stage('writing the shader library\'s index')
        def index_item(k, v):
            """'"<key>":<reflection>' as json.dumps of the whole index writes it; a shader kept from an older library has its stage and that library's version, not its whole reflection"""
            for b in v.get('bindings', ()): b['kind_num'] = KIND_NUM[b['kind']]
            return json.dumps(k) + ':' + json.dumps(v, separators=(',', ':'))


        # One shader at a time (json.dumps of each, not json.dump: that runs the pure-Python encoder, seconds on the Thor's small cores), the same bytes as one json.dumps of the
        # whole index: Metroid Prime 4's is 796 MB, which the phone would have held twice more as one string and its encoding
        with open(os.path.join(out, 'index.json'), 'w', buffering=1 << 20) as f:
            f.write(json.dumps({'version': VKV, 'game': GAME.id, 'inputs': INPUTS}, separators=(',', ':'))[:-1] + ',"shaders":{')
            _sep = ''
            for k, st, _, r in results:
                if st == 'ok': f.write(_sep + index_item(k, refl_of(r[0]))); _sep = ','
            f.write('}}')
    write_status(results)
    # The new library read back and every entry hashed (prepare_shaders.py keeps the hashes)
    progress('check')
    stage(f'checking the shader library ({len(results):,} shaders)')
    _lib, _hashes = shader_library.library_hashes(lib, zstd, NJ); _lib.close()
    if resuming and _hashes.keys() != set(keys): sys.exit('[RED] incomplete split library')
    if not want:
        dmsh_chain.write_stamp(out, GAME.id, INPUTS)
    if os.environ.get('DMSH_VK_KEEP') == '0': shutil.rmtree(RES, ignore_errors=True)
    progress('done')

    if resuming:
        print(f'shaders {len(results)}: ok {len(results)}, resumed the written library and checked every entry')
    else:
        # ---- summary
        st = collections.Counter(r[1] for r in results)
        S, fl, var, caps, exts, kinds, dr, hm, bad_nr, bad_uk, mx, gaps = counts if counts is not None else reflection_counts(results)
        if REUSED: print(f'kept from older libraries: {len(REUSED)} shaders (the counts below are of the {S["ok"]} translated here)')
        print(f'shaders {len(results)}: ok {st["ok"]}, ' + ', '.join(f'{k} {v}' for k, v in st.items() if k != 'ok'))
        print('  by stage: ' + ', '.join(f'{s} {n}/{m}' for s, m in sorted(collections.Counter(STAGE_OF[r[0]] for r in results).items())
                                          for n in [sum(1 for r in results if r[1] == 'ok' and STAGE_OF[r[0]] == s)]))
        for lvl in [k for k in st if k != 'ok']:
            for e, n in collections.Counter(failure_reason(r[2]) for r in results if r[1] == lvl).most_common(10): print(f'  [{lvl}] {n:5d}  {e}')
        mods = sum(len(r[3][1]) for r in results if r[1] == 'ok'); raw = sum(m[1] for r in results if r[1] == 'ok' for m in r[3][1])
        print(f'modules {mods}, every one valid for spirv-val --target-env vulkan1.3 ({S["gl_depth"]} with the GL depth constant); library {lib}: {size / 1e6:.1f} MB ({raw / 1e6:.1f} MB of SPIR-V before compression)')
        print('flags: ' + ', '.join(f'{n[2:].lower()} {fl[n]}' for n in sorted(fl)))
        _vn = {v: n[4:].lower() for n, v in VK.items() if n.startswith('MOD_')}
        print('modules by variant: ' + ', '.join(f'{_vn.get(v, v)} {n}' for v, n in sorted(var.items())) +
              f'; translator answers: subgroup size {ANSWERS["subgroup_size"]}, storage buffer alignment {ANSWERS["ssbo_align"]}, geometry passthrough by the shader, '
              f'gather bias {ANSWERS["gather_bias"]} bits')
        print('capabilities: ' + ', '.join(f'{c} {n}' for c, n in caps.most_common()))
        print('extensions: ' + (', '.join(f'{c} {n}' for c, n in exts.most_common()) or 'none'))
        print('binding kinds: ' + ', '.join(f'{k.lower()} {n}' for k, n in kinds.most_common()))
        print('most set-0 bindings in one shader: ' + ', '.join(f'{s} {n}' for s, n in sorted(mx.items())) + f' (first {VK["STAGE_BINDINGS"]} in the stage range)')
        print(f'shaders with a binding whose slot was not decoded {S["noreg"]}, with an unrecognized binding kind {S["unk"]}')
        for e, n in (bad_nr + bad_uk).most_common(8): print(f'  {n:5d}  {e}')
        if gaps: print(f'shaders the translator left something out of, they may draw wrongly: {len(set().union(*gaps.values()))}')   # (no [RED]: the app shows the last such line as why a step stopped)
        for g, ks in sorted(gaps.items(), key=lambda i: -len(i[1]))[:12]: print(f'  {len(ks):5d}  {g} ({", ".join(ks[:3])})')
        print(f'min / max / clamp made NaN-exact (NMin / NMax / NClamp): {S["precise"]} in {S["precise_n"]} shaders')
        print('driver segment reads: ' + (', '.join(f'c{b} in {n} shaders' for b, n in sorted(dr.items())) or 'none') +
              f'; vertex shaders reading the base instance word c0 + {abi.C0_BASE_INSTANCE:#x}: {S["c0_base"]}' +
              f'; c0 read at a computed index: {S["c0_dyn"]}')
        print(f'64-bit float types left: {S["f64"]} shaders; FP64 lowered to FP32 by the translator: {S["soft64"]}')
        print(f'vertex shaders padded for their pixel shaders: {S["vs_pad"]}; integer-only inputs retyped: {S["vin"]} inputs')
        if hm: print('matrix helpers (cooperative matrix candidates): ' + ', '.join(f'{n} in {c} shaders' for n, c in hm.items()))
        if hm: print(f"HMMA helper calls lowered at their sites (hmma_lds): {S['hmma_lds']} in {S['hmma_lds_n']} shaders")
        print(f"compute modules with their shuffles through workgroup memory (MOD_SHUFFLE_LDS): {S['lds']}, with rows kept (MOD_SHUFFLE_ROWS): {S['lds_rows']}")
    print(f'library: game {GAME.id}, inputs {INPUTS}, version {VKV}')
    return FAILED, _hashes
