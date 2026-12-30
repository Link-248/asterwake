"""Finish the image, request a larger front area if necessary, and write the loader tables."""
import os
import re
import struct
import sys
from rewrite_image import KEY_INDEX


# The text words whose instructions no longer run as the file has them: every word this rewriter changed (sites, cuts,
# jump tables; not an exclusive access that only gained ordering), the windows whose copies in the patch area run instead, and the spin waits' instructions, which run
# from their copies after the first pass. Runs of offset and length; the host's cheat engine refuses a write into any of them
# (hle_cheats.c main_write_pages: a cheat's instruction there would undo a site or never run)


def changed_runs(rw):
    IMG, ORIG_TEXT, TEXT_END = rw.img, rw.orig_text, rw.text_end
    ORDERED, windows, spin_regions = rw.ordered, rw.windows, rw.spin_regions
    words = set()
    for o in range(0, TEXT_END, 0x1000):   # whole blocks first: almost all of the text is unchanged
        if IMG[o:o + 0x1000] != ORIG_TEXT[o:o + 0x1000]:
            words.update(w for w in range(o, min(o + 0x1000, TEXT_END), 4) if IMG[w:w + 4] != ORIG_TEXT[w:w + 4]
                         and not (w in ORDERED and struct.unpack_from('<I', IMG, w)[0] == struct.unpack_from('<I', ORIG_TEXT, w)[0] | 0x8000))   # ordering alone
    for wseg in windows: words.update(range(wseg[0].address, wseg[-1].address + 4, 4))
    for g in spin_regions:
        for a in g['R']:
            n = g['nodes'][a]; pre = n.get('pre', 0)
            words.update(a + 4 * (i - pre) for i in range(len(n['ins'])))
    runs = []
    for w in sorted(words):
        if runs and runs[-1][0] + runs[-1][1] == w: runs[-1][1] += 4
        else: runs.append([w, 4])
    return runs


def write_files(rw):
    rw.progress('write')
    os.makedirs(rw.outdir, exist_ok=True)
    P = lambda ext: os.path.join(rw.outdir, f'{rw.name}.{ext}')
    patch = rw.patch_front
    BACK_LEN = (len(rw.patch_back) + 0x3FFF) & ~0x3FFF
    if rw.far:   # patch area before the base: file = text + ro + data (padded to 16K) + patch area (TWO: the front area padded to 16K, then the back area, padded to 16K)
        if rw.big_text and len(patch) > rw.front - 0x4000 and 'DM_PATCH_FRONT' not in os.environ:
            need = (len(patch) + 0x4000 + 0xFFFF) & ~0xFFFF
            print(f'{rw.name}: patch area of {len(patch):#x} bytes does not fit in {rw.front:#x} before the base; rewriting again with {need:#x}', flush=True)
            if os.environ.get('DM_REWRITE_EMBEDDED') == '1':
                # pack_android.rewrite_module_in_process receives SystemExit's full Python integer.
                # A negative size requests the same second pass after this module's image has been released.
                sys.exit(-need)
            if os.name == 'nt':   # Windows has no exec: os.execve starts a new process and ends this one, and the caller would take this one's exit as the rewrite's
                import subprocess; sys.exit(subprocess.call([sys.executable, rw.script, *rw.args], env=dict(os.environ, DM_PATCH_FRONT=hex(need))))
            os.execve(sys.executable, [sys.executable, rw.script, *rw.args], dict(os.environ, DM_PATCH_FRONT=hex(need)))
        assert len(patch) <= rw.front - 0x4000, f'patch area of {len(patch):#x} bytes does not fit in the {rw.front:#x} before the base'
        if rw.two:
            assert rw.image_size <= rw.back_off, 'back patch area overlaps the key page or the frame step page'
            rw.image_size = rw.back_off + BACK_LEN
            patch = patch + bytearray(-len(patch) & 0x3FFF) + rw.patch_back + bytearray(BACK_LEN - len(rw.patch_back))
        with open(P('patched.bin'), 'wb') as f: f.write(rw.img + bytearray(rw.file_image_len - len(rw.img)) + patch)
    else:
        with open(P('patched.bin'), 'wb') as f: f.write(rw.img + bytearray(rw.patch_off - len(rw.img)) + patch)
    with open(P('fixups.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(f'# PATCH_OFF\t{rw.patch_off:#x}\n# KEY_PAGE_OFF\t{rw.key_page_off:#x}\n# KEY_PAGE_SIZE\t0x4000\n# TEXT_END\t{rw.text_end:#x}\n# RO_OFF\t{rw.ro_off:#x}\n# DATA_OFF\t{rw.data_off:#x}\n')
        if rw.far: f.write(f'# IMAGE_SIZE\t{rw.image_size:#x}\n# FILE_IMAGE_LEN\t{rw.file_image_len:#x}\n')   # patch area before the base (negative PATCH_OFF): whole image size, length of the image part of the file
        if rw.two: f.write(f'# BACK_OFF\t{rw.back_off:#x}\n# BACK_LEN\t{BACK_LEN:#x}\n')   # the back patch area (TWO): its offset in the image, and its length, the last bytes of the file
        for k in KEY_INDEX: f.write(f'# KEY_{k}_IDX\t{KEY_INDEX[k]}\n')
        if rw.target == 'android': f.write('# TARGET_ANDROID\t1\n')   # the slot base of Targets in patch_nso.py: the Android host refuses other targets
        if rw.fs_state_off: f.write(f'# FPS_STATE_OFF\t{rw.fs_state_off:#x}\n')   # frame step state page (FRAME_STEP): the loader writes the target fps there
        if rw.oot_patches: f.write('# OOT_PATCHES\t1\n')
        if rw.options_only: f.write('# OPTIONS_ONLY\t1\n')   # the state page holds the options' switches and no frame step
        if rw.ue_calls:
            f.write(f'# UE_MALLOC_VT\t{rw.ue_vt:#x}\n# UE_MALLOC_SLOT\t{rw.ue_slot:#x}\n')   # Unreal's FMallocBinned3 (ue_malloc.py): its vtable and the slot of its name getter, which names the slot layout
            if rw.ue_ptr is not None: f.write(f'# UE_MALLOC_PTR\t{rw.ue_ptr:#x}\n')   # static FMallocBinned3* pointer stored by the cut constructor
            if rw.ue_fixed is not None: f.write(f'# UE_MALLOC_FIXED\t{rw.ue_fixed:#x}\n')   # GFixedMallocLocationPtr stored with &UE_MALLOC_PTR by the cut constructor
        if rw.fps_target_ptr is not None: f.write(f'# FPS_TARGET_PTR\t{rw.fps_target_ptr:#x}\n# FPS_TARGET_FIELD\t{rw.fps_target_field:#x}\n')   # a target frame rate the game steps by (fps_target.py)
        if rw.monolith_interval is not None: f.write(f'# MONOLITH_INTERVAL\t{rw.monolith_interval:#x}\n')   # native wait and simulation interval (monolith_fps.py)
        if rw.native_fps_blocked: f.write('# NATIVE_FPS_BLOCKED\t0x1\n')   # a required matched timing correction was not installed
        if rw.ue_fixed_ptr is not None: f.write(f'# UE_FIXED_RATE_PTR\t{rw.ue_fixed_ptr:#x}\n# UE_FIXED_RATE_FIELD\t{rw.ue_fixed_field:#x}\n# UE_FIXED_RATE_FLAG\t{rw.ue_fixed_flag:#x}\n')   # Unreal's GEngine, UEngine::FixedFrameRate and bUseFixedFrameRate (ue_fixed_rate.py)
        if 'target' in rw.unity_fps: f.write(f"# UNITY_TARGET_FPS\t{rw.unity_fps['target']:#x}\n")   # Unity's Application.targetFrameRate (unity_fps.py)
        if 'qs' in rw.unity_fps: f.write(''.join(f'# UNITY_QS_{k}\t{v:#x}\n' for k, v in zip(('PTR', 'IDX', 'ARR', 'SIZE', 'VSYNC'), rw.unity_fps['qs'])))   # its QualitySettings' vSyncCount (unity_fps.py)
        for n, o in rw.ue_cvars.items(): f.write(f'# UE_CVAR:{n}\t{o:#x}\n')   # Unreal console variables (ue_cvar.py): the TAutoConsoleVariable registered under each name
        if rw.render_scale:   # a render-scale stub reads state +0x10, up to this scale (the loader holds DM_RENDER_SCALE to it)
            assert isinstance(rw.render_scale, int) and 1 <= rw.render_scale <= 9, f'render scale stub: ctx.render_scale is a whole largest scale, 1 to 9: {rw.render_scale!r}'
            f.write(f'# RENDER_SCALE\t{rw.render_scale}\n')
        if rw.sead_lens: f.write('# SEAD_LENS\t1\n')       # the launcher offers the picture's shape (GameSettings.aspects)
        if rw.version_gates: f.write('# VERSION_GATES\t1\n')   # and what only this build has (VersionExtras.java)
        if rw.steps_frame: f.write('# STEPS_FRAME\t1\n')   # and Hold 60 fps (Prefs.steps)
        if rw.step_max:   # the largest step the frame step stubs give the game (the host holds frames and pays back within it)
            assert isinstance(rw.step_max, int) and 1 <= rw.step_max <= 3, f'frame step stub: ctx.step_max is a whole step, 1 to 3: {rw.step_max!r}'
            f.write(f'# STEP_MAX\t{rw.step_max}\n')
        if rw.name == 'main':
            for capability in sorted(set(rw.patches['CAPABILITIES'].get(rw.build_id, ())) | rw.fs_capabilities):
                assert re.fullmatch(r'[A-Z][A-Z0-9_]*', capability), f'invalid capability {capability}'
                f.write(f'# {capability}\t1\n')
        f.write(f'# BUILD_ID\t{rw.build_id}\n')   # the host identifies the build by it: features with hard-coded addresses only run on the build they belong to
    with open(P('gates.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        for ret, k, arg, orig in rw.gates: f.write(f'{ret:#x}\t{k}\t{arg}\t{orig:#x}\n')
    with open(P('sites.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        kinds, done = rw.kinds, rw.done
        for a in sorted(kinds):
            if a not in done: f.write(f'{a:#x}\t{kinds[a][0]}\n')
        for wseg in rw.windows: f.write(f'{wseg[0].address:#x}\tW\t{wseg[-1].address + 4:#x}\n')
        for a, (b, c) in rw.jumps.items(): f.write(f'{a:#x}\tJ\t{b:#x}\t{c}\n')
        for a, tgt in rw.tabjumps.items(): f.write(f'{a:#x}\tT\t' + ' '.join(f'{t:#x}' for t in tgt) + '\n')   # offset-table jump and all its targets
        for t, bes, n in rw.spin_sites: f.write(f'{t:#x}\tS\t' + ' '.join(f'{b:#x}' for b in bes) + '\n')   # spin wait: its head and the back-edges that enter its copy
    with open(P('cuts.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(f'# BUILD_ID\t{rw.build_id}\n')
        for off, ob, nb, why in rw.cuts: f.write(f'{off:#x}\t{ob}\t{nb}\t{why}\n')   # Columns: offset, original bytes, new bytes, reason
    with open(P('changed.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(f'# BUILD_ID\t{rw.build_id}\n')
        for off, n in changed_runs(rw): f.write(f'{off:#x}\t{n:#x}\n')   # Columns: offset, length in bytes
    with open(P('obs.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(f'# BUILD_ID\t{rw.build_id}\n')
        for off, oid, ow, why in rw.obs: f.write(f'{off:#x}\t{oid}\t{ow}\t{why}\n')
    print(rw.name, rw.stats, 'cuts', len(rw.cuts), 'obs', len(rw.obs), 'patch', len(rw.patch_front) + len(rw.patch_back), 'PATCH_OFF', hex(rw.patch_off), *(('BACK_OFF', hex(rw.back_off), 'back', len(rw.patch_back)) if rw.two else ()), 'slot_refs', len(rw.fix), 'gates', len(rw.gates))
    if rw.data_blocks: print(rw.name, 'data blocks left alone:', ', '.join(f'{s:#x}..{e:#x}' for s, e in rw.data_blocks))
