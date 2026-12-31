"""Engine detections, in-place cuts and the addresses needed for gates and loader fixups."""
import os
import struct

from nso_asm import NOP
from nso_code import OBS_SEAD_JOIN, OBS_SEAD_RATE, OBS_SEAD_STEP, sead_check, sead_find, sead_join, sead_param, sead_step_param
OBS_MTF_SKIP = 39   # runtime/base/dm.h


def profile_rows(rw, key):
    if rw.shared_only: return []
    prof = rw.profile
    try:
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../titles', prof, 'game.tsv'), encoding='utf-8') as f:
            return [c[1:] for c in ([x.strip() for x in r.split('\t')] for r in f.read().splitlines()) if c[0] == key] if prof else []
    except OSError: return []


def patch_engines(rw):
    # ---- Unreal console variables in main (prepare/rewrite/ue_cvar.py finds them by their registered names, without a build ID) ----
    # The fixups table names each one's TAutoConsoleVariable (UE_CVAR:<name>); the host writes those the profile decides on (hle_fpslock.c, hle_uecvar.c)
    import ue_cvar
    rw.ue_cvars, ue_cvar_why = ue_cvar.find_all(bytes(rw.img), rw.text_end, rw.ro_off, rw.data_off) if rw.name == 'main' else ({}, [])
    if rw.ue_cvars: print(f'{rw.name}: Unreal console variables (ue_cvar.py): ' + ', '.join(f'{n} at {o:#x}' for n, o in rw.ue_cvars.items()))
    for w in ue_cvar_why:
        if w.startswith('[RED] '): print(f'[RED] {rw.name}: Unreal console variable {w[6:]}: the host cannot write it')

    # ---- A target frame rate the game steps by (main: prepare/rewrite/fps_target.py finds it by the code that reads and sets it, without a build ID) ----
    # The fixups table names the global pointer and the field (FPS_TARGET_PTR, FPS_TARGET_FIELD); the host writes the profile's fps_target there (hle_fpslock.c)
    import fps_target
    rw.fps_target_ptr, rw.fps_target_field, fps_target_why = fps_target.find(bytes(rw.img), rw.text_end, rw.ro_off, rw.data_off) if rw.name == 'main' else (None, None, '')
    if rw.fps_target_ptr is not None: print(f'{rw.name}: {fps_target_why} (fps_target.py)')
    elif fps_target_why.startswith('[RED] '): print(f'[RED] {rw.name}: {fps_target_why[6:]}: the host cannot write it')

    # ---- Monolith's native interval (the wait and simulation step share it; no game/build offsets) ----
    import monolith_fps
    rw.monolith_interval, monolith_why = monolith_fps.find(bytes(rw.img), rw.text_end, rw.ro_off, rw.data_off) if rw.name == 'main' else (None, '')
    if rw.monolith_interval is not None: print(f'{rw.name}: {monolith_why} (monolith_fps.py)')
    elif monolith_why.startswith('[RED] '): print(f'[RED] {rw.name}: {monolith_why[6:]}: the host cannot write it')

    # ---- Unreal's fixed frame rate (main: prepare/rewrite/ue_fixed_rate.py finds UEngine::FixedFrameRate and bUseFixedFrameRate by their reflection entries and GEngine where the engine is made, without a build ID) ----
    # The fixups table names GEngine's offset, the property's and the flag's (UE_FIXED_RATE_PTR, UE_FIXED_RATE_FIELD, UE_FIXED_RATE_FLAG); the host writes the profile's fps_target there while the flag is set (hle_fpslock.c)
    import ue_fixed_rate
    rw.ue_fixed_ptr, rw.ue_fixed_field, rw.ue_fixed_flag, ue_fixed_why = ue_fixed_rate.find(bytes(rw.img), rw.text_end, rw.ro_off, rw.data_off) if rw.name == 'main' and rw.ue_cvars else (None, None, None, '')
    if rw.ue_fixed_ptr is not None: print(f'{rw.name}: {ue_fixed_why} (ue_fixed_rate.py)')
    elif ue_fixed_why.startswith('[RED] '): print(f'[RED] {rw.name}: {ue_fixed_why[6:]}: the host cannot write it')

    # ---- Unity's frame rate (main: prepare/rewrite/unity_fps.py finds Application.targetFrameRate and QualitySettings' vSyncCount through the engine's internal-call table, without a build ID) ----
    # The fixups table names their places (UNITY_TARGET_FPS; UNITY_QS_PTR, _IDX, _ARR, _SIZE, _VSYNC); the host writes the profile's fps_target there (hle_fpslock.c)
    import unity_fps
    rw.unity_fps, unity_why = unity_fps.find(bytes(rw.img), rw.text_end, rw.ro_off, rw.data_off) if rw.name == 'main' else ({}, '')
    if rw.unity_fps: print(f'{rw.name}: {unity_why} (unity_fps.py)')
    if '[RED] ' in unity_why: print(f'[RED] {rw.name}: {unity_why}: the host cannot write what is not read')

    # ---- Unreal's FMallocBinned3 (any module: prepare/rewrite/ue_malloc.py finds it by the engine's own name string, getter and vtable, without a build ID) ----
    # Its constructor reserves 37 GB of address space for its pools. Its calls are cut, and observation gate OBS_UE_MALLOC goes on each (below), where x0 holds the object: the host gives
    # the object its own allocator's vtable there (runtime/extras/hle_uemalloc.c), whose place and slot layout the fixups table names (UE_MALLOC_VT, UE_MALLOC_SLOT)
    import ue_malloc
    rw.ue_calls, rw.ue_vt, rw.ue_slot, rw.ue_ptr, rw.ue_fixed, ue_why = ue_malloc.find(bytes(rw.img), rw.text_end, rw.ro_off, rw.data_off)
    for _c in rw.ue_calls or ():
        rw.cuts.append((_c, bytes(rw.img[_c:_c + 4]).hex(), struct.pack('<I', NOP).hex(), f'{ue_why}: the constructor call → nop, gate OBS_UE_MALLOC on it (ue_malloc.py)'))
        struct.pack_into('<I', rw.img, _c, NOP)
    if rw.ue_calls: print(f'{rw.name}: {ue_why}')
    elif ue_why.startswith('[RED] '): print(f'[RED] {rw.name}: {ue_why[6:]}: Unreal\'s own allocator runs')

    # ---- Unity's ALLOC_BUCKET BucketAllocator (main: prepare/rewrite/unity_bucket.py finds its construction by the allocator's name, without a build ID) ----
    # Unity 2019 reserves (255 + 1) x 4 MB for it at once; its block limit is cut to what 256 MB holds
    import unity_bucket
    UB_CUT, ub_why = unity_bucket.find(bytes(rw.img), rw.text_end, rw.ro_off, rw.data_off) if rw.name == 'main' else (None, '')
    if UB_CUT:
        rw.cuts.append(UB_CUT); rw.img[UB_CUT[0]:UB_CUT[0] + 4] = bytes.fromhex(UB_CUT[2])
        print(f'{rw.name}: {ub_why}')
    elif ub_why.startswith('[RED] '): print(f'[RED] {rw.name}: {ub_why[6:]}: its whole reservation stays')

    # ---- The movie library's enhancement network (main, --target android: prepare/rewrite/movie_network.py finds its list of film sizes by its code, without a build ID) ----
    # The Vulkan replay leaves the network out, so a film it should enhance stayed black: the list is empty, and the game shows the decoded picture
    import movie_network
    mn_cuts, mn_why = movie_network.find(bytes(rw.img), rw.text_end) if rw.name == 'main' and rw.target == 'android' else ([], '')
    for _c in mn_cuts:
        rw.cuts.append(_c); rw.img[_c[0]:_c[0] + 4] = bytes.fromhex(_c[2])
    if mn_cuts: print(f'{rw.name}: {mn_why}')
    elif mn_why.startswith('[RED] '): print(f'[RED] {rw.name}: {mn_why[6:]}: its films stay black')

    # ---- Snowdrop's three-pool page allocator (main: prepare/rewrite/snowdrop_pools.py finds its constructor by its structure, without a build ID) ----
    # Its 12 GB of address ranges become the sizes the profile decides on (snowdrop_pools, measured against the game's regions)
    import snowdrop_pools
    sd_sites, sd_why = snowdrop_pools.find(bytes(rw.img), rw.text_end) if rw.name == 'main' else (None, '')
    if sd_sites is not None:
        sd_sizes, sd_from = snowdrop_pools.profile_sizes()
        for off, ob, nb, why in snowdrop_pools.cuts(rw.img, sd_sites, sd_sizes) if sd_sizes else ():
            rw.cuts.append((off, ob, nb, why))
            rw.img[off:off + 4] = bytes.fromhex(nb)
        print(f'{rw.name}: {sd_why}: ' + (f'large {sd_sizes[0]} MB, 512 KB pages {sd_sizes[1]} MB, 64 KB pages {sd_sizes[2]} MB ({sd_from})' if sd_sizes else f'not cut, {sd_from}'))
    elif sd_why.startswith('[RED] '): print(f'[RED] {rw.name}: {sd_why[6:]}: its 12 GB reservation stays and fails on an iPhone')

    # ---- Unreal's engine address region (main: prepare/rewrite/ue_region.py finds the store of its size right before nninitStartup reserves it, without a build ID) ----
    # Observation gate OBS_UE_REGION goes on that store (below), the size register in the gate number's upper bits: the host gives the region what the alias region has room for there
    # (runtime/guest/hle_svc.c "Unreal's engine region"), where the engine would ask for 62 GB (16 GB in Unreal Engine 4.18)
    import ue_region
    rw.ue_region, rw.ue_region_reg, rw.ue_region_x1, ue_region_why = ue_region.find(bytes(rw.img), rw.text_end, rw.ro_off, rw.data_off) if rw.name == 'main' else (None, None, None, '')
    if rw.ue_region is not None: print(f'{rw.name}: {ue_region_why}')
    elif ue_region_why.startswith('[RED] '): print(f'[RED] {rw.name}: {ue_region_why[6:]}: the engine asks for its whole default region')

    # ---- sead's frame-rate controller (main: nso_code.sead_find finds its sdiv of 60 by the interval by the controller's own code, without a build ID) ----
    # For a profile that opts in (game.tsv fps_decouple sead, read with the build rows: pack_android.py build_rows keys them), observation gate OBS_SEAD_RATE goes on that sdiv
    # (below), its registers in the gate number's upper bits: the host makes the rate the measured one there (hle_fpslock.c sead_rate), so the game keeps its speed at any frame
    # rate. Another game's main is searched too: without a frame step of its own (PATCHES['FRAME_STEP']) it gets OBS_SEAD_STEP or OBS_SEAD_JOIN there, which do nothing with DM_SEAD_STEP=0. A build's own OBS
    # row for the gate (its patches.py) is taken instead of the search, after the same checks of the place
    rw.sead_rate = rw.sead_regs = rw.sead_step = None   # SEAD_STEP: (gate, its parameter)
    if rw.name == 'main':
        sead_on = ['sead'] in profile_rows(rw, 'fps_decouple')
        own = [(o, oid) for o, oid, _, _ in rw.patches['OBS'].get(rw.build_id, []) if oid & 0xff == OBS_SEAD_RATE]
        for o, oid in own:
            regs, why = sead_check(bytes(rw.img), rw.text_end, o)
            assert sead_on, f'{rw.name} {rw.build_id}: an OBS row for sead\'s frame-rate controller at {o:#x}, but the profile has no fps_decouple sead'
            reason = why or "its registers are not the site's"
            assert regs and sead_param(regs) == oid >> 8, f"{rw.name} {rw.build_id}: the OBS row for sead's frame-rate controller at {o:#x}: {reason}"
            print(f'{rw.name}: sead\'s frame-rate controller: 60 / interval at {o:#x} (the build\'s OBS row)')
        if not own:
            off, regs, sead_why = sead_find(bytes(rw.img), rw.text_end)
            if sead_why.startswith('[RED] '): print(f'[RED] {rw.name}: {sead_why[6:]}: the game\'s speed keeps following its present interval' if sead_on else f'{rw.name}: {sead_why[6:]}')
            elif off is not None and sead_on: rw.sead_rate, rw.sead_regs = off, regs; print(f'{rw.name}: {sead_why}')
            elif off is not None and not rw.fs_match and rw.build_id not in rw.patches['FRAME_STEP'] and (step := sead_step_param(bytes(rw.img), off, regs)) is not None:
                rw.sead_rate, rw.sead_regs, rw.sead_step = off, regs, (OBS_SEAD_STEP, step)
                if (join := sead_join(bytes(rw.img), rw.text_end, off, regs)) is not None: rw.sead_rate, rw.sead_step = join[0], (OBS_SEAD_JOIN, join[1])
                print(f'{rw.name}: {sead_why}; the interval is the host\'s' + (f', where the controller\'s paths meet ({join[0]:#x})' if join else ''))
            elif off is not None: print(f'{rw.name}: sead rate site found at main+{off:#x}; not used: the profile has no fps_decouple sead')

    # ---- A frame-counting game's own draw flag (a build's OBS rows of kind OBS_MTF_SKIP in its profile's patches.py) ----
    # For a profile that opts in (game.tsv fps_decouple skip, keyed with the build rows as above): the host skips the submit and present of frames behind real time there
    # (runtime/extras/mtf_speed.c, Mario Tennis Fever's nro0). Like sead's rows, a row without the key is refused: it would change the speed of a game nobody checked
    if any(oid & 0xff == OBS_MTF_SKIP for _, oid, _, _ in rw.patches['OBS'].get(rw.build_id, [])):
        assert ['skip'] in profile_rows(rw, 'fps_decouple'), f'{rw.name} {rw.build_id}: OBS rows for the draw flag (OBS_MTF_SKIP), but the profile has no fps_decouple skip'
        print(f'{rw.name}: frame skip through the game\'s draw flag (the build\'s OBS rows, fps_decouple skip)')

    # ---- Unreal's NVN dynamic buffers (main: prepare/rewrite/ue_ring.py finds the load of their copy count, without a build ID) ----
    # Each write lock moves to the next copy with no fence, and a ring of 3 can come round to a copy that queued draws still read: one more copy widens the margin (a workaround: GitHub issue #1040)
    import ue_ring
    UE_RING, UE_RING_OLD, UE_RING_NEW, ue_ring_why = ue_ring.find(bytes(rw.img), rw.text_end, rw.ro_off, rw.data_off) if rw.name == 'main' else (None, None, None, '')
    if UE_RING is not None:
        rw.cuts.append((UE_RING, struct.pack('<I', UE_RING_OLD).hex(), struct.pack('<I', UE_RING_NEW).hex(), f'{ue_ring_why} (ue_ring.py)'))
        struct.pack_into('<I', rw.img, UE_RING, UE_RING_NEW)
        print(f'{rw.name}: {ue_ring_why}')
    elif ue_ring_why.startswith('[RED] '): print(f'[RED] {rw.name}: {ue_ring_why[6:]}: its dynamic buffers keep 3 copies')
